#include "remote_diagnostics.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <SD.h>
#include <WiFi.h>
#include "ota_updater.h"

#if __has_include("app_config.h")
#include "app_config.h"
#endif

#ifndef DOORCAM_REMOTE_LOG_INTERVAL_MS
#define DOORCAM_REMOTE_LOG_INTERVAL_MS 30000UL
#endif

#ifndef DOORCAM_REMOTE_CONTROL_INTERVAL_MS
#define DOORCAM_REMOTE_CONTROL_INTERVAL_MS 30000UL
#endif

#ifndef DOORCAM_SD_LOG_INTERVAL_MS
#define DOORCAM_SD_LOG_INTERVAL_MS 30000UL
#endif

#ifndef DOORCAM_FIRMWARE_VERSION
#define DOORCAM_FIRMWARE_VERSION "0.2.0"
#endif

namespace {

constexpr size_t kRingLimit = 8192;
constexpr size_t kSdLogLimit = 256 * 1024;
constexpr char kConfigPath[] = "/doorcam/config.txt";
constexpr char kSdLogPath[] = "/doorcam/diagnostics.log";
constexpr char kOldSdLogPath[] = "/doorcam/diagnostics.log.old";

bool volatile *recordingActive = nullptr;
bool *displayActive = nullptr;
bool *cameraActive = nullptr;
bool *sdActive = nullptr;
bool *motionReady = nullptr;
uint16_t *motionScore = nullptr;
uint32_t *lastCameraFrame = nullptr;
bool *remoteLoggingEnabled = nullptr;
bool *sdLoggingEnabled = nullptr;
String serverHost;
String serverDevice;
String serverToken;
uint16_t serverPort = 0;
SemaphoreHandle_t logMutex = nullptr;
String pendingLogs;
String pendingSdLogs;
uint32_t lastPostAt = 0;
uint32_t lastControlAt = 0;
uint32_t lastSdWriteAt = 0;

bool persistRemoteLogging(bool enabled) {
  File config = SD.open(kConfigPath, FILE_READ);
  if (!config) {
    return false;
  }
  String body = config.readString();
  config.close();

  const String line = String("remote_logging=") + (enabled ? "1" : "0");
  const int key = body.indexOf("remote_logging=");
  if (key >= 0) {
    const int end = body.indexOf('\n', key);
    if (end >= 0) {
      body = body.substring(0, key) + line +
             body.substring(end);
    } else {
      body = body.substring(0, key) + line + "\n";
    }
  } else {
    if (!body.endsWith("\n")) {
      body += "\n";
    }
    body += "# Upload periodic diagnostic snapshots to the Pi.\n" + line +
            "\n";
  }

  File target = SD.open(kConfigPath, FILE_WRITE);
  if (!target || target.print(body) != body.length()) {
    target.close();
    return false;
  }
  target.close();
  return true;
}

bool fetchRemoteSetting(bool &enabled) {
  HTTPClient http;
  const String url = "http://" + serverHost + ":" + String(serverPort) +
                     "/diagnostics/config?device=" + serverDevice;
  if (!http.begin(url)) {
    return false;
  }
  http.addHeader("Authorization", "Bearer " + serverToken);
  const int status = http.GET();
  if (status != HTTP_CODE_OK) {
    http.end();
    return false;
  }
  const String body = http.getString();
  http.end();
  const int start = body.indexOf("remote_logging=");
  if (start < 0) {
    return false;
  }
  const int valueStart = start + strlen("remote_logging=");
  enabled = body.substring(valueStart).toInt() != 0;
  return true;
}

String snapshotLine() {
  return String("INFO boot=") + millis() +
           " uptime_ms version=" + DOORCAM_FIRMWARE_VERSION +
           " heap=" + ESP.getFreeHeap() +
           " psram=" + ESP.getFreePsram() +
           " wifi=" + WiFi.status() +
           " ip=" + WiFi.localIP().toString() +
           " display=" + (displayActive != nullptr && *displayActive ? 1 : 0) +
           " camera=" + (cameraActive != nullptr && *cameraActive ? 1 : 0) +
           " sd=" + (sdActive != nullptr && *sdActive ? 1 : 0) +
           " motion_ready=" +
           (motionReady != nullptr && *motionReady ? 1 : 0) +
           " motion_score=" +
           (motionScore != nullptr ? *motionScore : 0) +
           " recording=" +
           (recordingActive != nullptr && *recordingActive ? 1 : 0) +
           " frame_age_ms=" +
           (lastCameraFrame != nullptr ? millis() - *lastCameraFrame : 0) +
           "\n";
}

bool postLogs() {
  String body;
  xSemaphoreTake(logMutex, portMAX_DELAY);
  body = pendingLogs;
  pendingLogs.clear();
  xSemaphoreGive(logMutex);
  if (body.isEmpty()) {
    body = snapshotLine();
  }

  HTTPClient http;
  const String url = "http://" + serverHost + ":" + String(serverPort) +
                     "/diagnostics/log?device=" + serverDevice;
  if (!http.begin(url)) {
    remoteDiagnostic("ERROR", "diagnostics HTTP begin failed");
    return false;
  }
  http.addHeader("Authorization", "Bearer " + serverToken);
  http.addHeader("Content-Type", "text/plain");
  const int status = http.POST(body);
  http.end();
  return status == HTTP_CODE_OK;
}

bool rotateSdLogIfNeeded() {
  File current = SD.open(kSdLogPath, FILE_READ);
  if (!current) {
    return true;
  }
  const bool mustRotate = current.size() >= kSdLogLimit;
  current.close();
  if (!mustRotate) {
    return true;
  }
  if (SD.exists(kOldSdLogPath)) {
    SD.remove(kOldSdLogPath);
  }
  return SD.rename(kSdLogPath, kOldSdLogPath);
}

void flushSdLogs() {
  if (sdLoggingEnabled == nullptr || !*sdLoggingEnabled) {
    return;
  }

  String body;
  xSemaphoreTake(logMutex, portMAX_DELAY);
  body = pendingSdLogs;
  pendingSdLogs.clear();
  xSemaphoreGive(logMutex);
  if (body.isEmpty()) {
    body = snapshotLine();
  }
  if (!rotateSdLogIfNeeded()) {
    Serial.println("WARN: could not rotate SD diagnostics log");
    return;
  }
  File log = SD.open(
      kSdLogPath, SD.exists(kSdLogPath) ? FILE_APPEND : FILE_WRITE);
  if (!log) {
    Serial.println("WARN: could not open SD diagnostics log");
    return;
  }
  if (log.print(body) != body.length()) {
    Serial.println("WARN: SD diagnostics log write failed");
  }
  log.close();
}

void diagnosticsTask(void *) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    if (isOtaInProgress()) {
      continue;
    }
    if (WiFi.status() != WL_CONNECTED || recordingActive == nullptr) {
      if (recordingActive != nullptr && !*recordingActive &&
          millis() - lastSdWriteAt >= DOORCAM_SD_LOG_INTERVAL_MS) {
        lastSdWriteAt = millis();
        flushSdLogs();
      }
      continue;
    }

    const uint32_t now = millis();
    if (now - lastControlAt >= DOORCAM_REMOTE_CONTROL_INTERVAL_MS) {
      lastControlAt = now;
      bool requested = *remoteLoggingEnabled;
      if (fetchRemoteSetting(requested) &&
          requested != *remoteLoggingEnabled && !*recordingActive) {
        if (persistRemoteLogging(requested)) {
          *remoteLoggingEnabled = requested;
          remoteDiagnostic("INFO", requested ?
                           "remote logging enabled by control file" :
                           "remote logging disabled by control file");
        }
      }
    }

    if (*remoteLoggingEnabled && !*recordingActive &&
        now - lastPostAt >= DOORCAM_REMOTE_LOG_INTERVAL_MS) {
      lastPostAt = now;
      postLogs();
    }
    if (*recordingActive == false &&
        now - lastSdWriteAt >= DOORCAM_SD_LOG_INTERVAL_MS) {
      lastSdWriteAt = now;
      flushSdLogs();
    }
  }
}

}  // namespace

void remoteDiagnostic(const char *level, const char *message) {
  if (logMutex == nullptr) {
    return;
  }
  xSemaphoreTake(logMutex, portMAX_DELAY);
  const String entry =
      String(level) + " " + String(millis()) + " " + message + "\n";
  if (remoteLoggingEnabled != nullptr && *remoteLoggingEnabled) {
    pendingLogs += entry;
    if (pendingLogs.length() > kRingLimit) {
      pendingLogs = pendingLogs.substring(pendingLogs.length() - kRingLimit);
    }
  }
  if (sdLoggingEnabled != nullptr && *sdLoggingEnabled) {
    pendingSdLogs += entry;
    if (pendingSdLogs.length() > kRingLimit) {
      pendingSdLogs =
          pendingSdLogs.substring(pendingSdLogs.length() - kRingLimit);
    }
  }
  xSemaphoreGive(logMutex);
}

void startRemoteDiagnostics(bool *isRecording, bool *enabled, bool available,
                            bool *sdEnabled,
                            const char *host, uint16_t port,
                            const char *device, const char *token,
                            bool *displayState, bool *cameraState,
                            bool *sdState, bool *motionState,
                            uint16_t *currentMotionScore,
                            uint32_t *lastFrame) {
  recordingActive = reinterpret_cast<bool volatile *>(isRecording);
  remoteLoggingEnabled = enabled;
  sdLoggingEnabled = sdEnabled;
  displayActive = displayState;
  cameraActive = cameraState;
  sdActive = sdState;
  motionReady = motionState;
  motionScore = currentMotionScore;
  lastCameraFrame = lastFrame;
  serverHost = host;
  serverPort = port;
  serverDevice = device;
  serverToken = token;
  logMutex = xSemaphoreCreateMutex();
  remoteDiagnostic("INFO", "remote diagnostics task started");
  xTaskCreatePinnedToCore(diagnosticsTask, "diagnostics", 12288,
                          nullptr, 1, nullptr, 1);
  Serial.printf("Remote diagnostics: %s; SD logging: %s\n",
                available && enabled && *enabled ? "enabled" :
                "disabled (remote-controlled)",
                sdEnabled && *sdEnabled ? "enabled" : "disabled");
}
