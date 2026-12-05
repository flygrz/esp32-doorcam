#include "remote_diagnostics.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <SD.h>
#include <WiFi.h>

#ifndef DOORCAM_REMOTE_LOG_INTERVAL_MS
#define DOORCAM_REMOTE_LOG_INTERVAL_MS 30000UL
#endif

#ifndef DOORCAM_REMOTE_CONTROL_INTERVAL_MS
#define DOORCAM_REMOTE_CONTROL_INTERVAL_MS 30000UL
#endif

#ifndef DOORCAM_FIRMWARE_VERSION
#define DOORCAM_FIRMWARE_VERSION "0.1.0"
#endif

namespace {

constexpr size_t kRingLimit = 8192;
constexpr char kConfigPath[] = "/doorcam/config.txt";

bool volatile *recordingActive = nullptr;
bool *displayActive = nullptr;
bool *cameraActive = nullptr;
bool *sdActive = nullptr;
bool *motionReady = nullptr;
uint16_t *motionScore = nullptr;
uint32_t *lastCameraFrame = nullptr;
bool *remoteLoggingEnabled = nullptr;
String serverHost;
String serverDevice;
String serverToken;
uint16_t serverPort = 0;
SemaphoreHandle_t logMutex = nullptr;
String pendingLogs;
uint32_t lastPostAt = 0;
uint32_t lastControlAt = 0;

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

bool postLogs() {
  String body;
  xSemaphoreTake(logMutex, portMAX_DELAY);
  body = pendingLogs;
  pendingLogs.clear();
  xSemaphoreGive(logMutex);
  if (body.isEmpty()) {
    body = String("INFO boot=") + millis() +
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

void diagnosticsTask(void *) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    if (WiFi.status() != WL_CONNECTED || recordingActive == nullptr) {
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
  }
}

}  // namespace

void remoteDiagnostic(const char *level, const char *message) {
  if (remoteLoggingEnabled == nullptr || !*remoteLoggingEnabled ||
      logMutex == nullptr) {
    return;
  }
  xSemaphoreTake(logMutex, portMAX_DELAY);
  pendingLogs += String(level) + " " + String(millis()) + " " + message + "\n";
  if (pendingLogs.length() > kRingLimit) {
    pendingLogs = pendingLogs.substring(pendingLogs.length() - kRingLimit);
  }
  xSemaphoreGive(logMutex);
}

void startRemoteDiagnostics(bool *isRecording, bool *enabled, bool available,
                            const char *host, uint16_t port,
                            const char *device, const char *token,
                            bool *displayState, bool *cameraState,
                            bool *sdState, bool *motionState,
                            uint16_t *currentMotionScore,
                            uint32_t *lastFrame) {
  if (!available || host[0] == '\0' || token[0] == '\0') {
    Serial.println("Remote diagnostics unavailable");
    return;
  }
  recordingActive = reinterpret_cast<bool volatile *>(isRecording);
  remoteLoggingEnabled = enabled;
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
  Serial.printf("Remote diagnostics: %s\n",
                enabled && *enabled ? "enabled" : "disabled (remote-controlled)");
}
