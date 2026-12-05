#include "ota_updater.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <Update.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>
#include "elecrow_aw9523.h"

#if __has_include("app_config.h")
#include "app_config.h"
#endif

#ifndef DOORCAM_FIRMWARE_VERSION
#define DOORCAM_FIRMWARE_VERSION "0.1.0"
#endif

#ifndef DOORCAM_OTA_CHECK_INTERVAL_MS
#define DOORCAM_OTA_CHECK_INTERVAL_MS (6UL * 60UL * 60UL * 1000UL)
#endif

namespace {

constexpr size_t kManifestLimit = 2048;
bool volatile *recordingActive = nullptr;
String serverHost;
String serverToken;
uint16_t serverPort = 0;
bool otaEnabled = false;
bool otaInProgress = false;
uint32_t lastCheckAt = 0;
bool otaLedState = false;

void setOtaLed(bool on) {
  boardIo.setRgb(on ? 0x00C000 : 0x000000);
}

void blinkOtaLed(uint32_t periodMs) {
  otaLedState = !otaLedState;
  setOtaLed(otaLedState);
  vTaskDelay(pdMS_TO_TICKS(periodMs));
}

struct OtaManifest {
  String version;
  String sha256;
  String path;
  size_t size = 0;
};

bool valueFor(const String &manifest, const char *key, String &value) {
  int start = 0;
  while (start < manifest.length()) {
    const int end = manifest.indexOf('\n', start);
    const int lineEnd = end < 0 ? manifest.length() : end;
    const int separator = manifest.indexOf('=', start);
    if (separator >= 0 && separator < lineEnd) {
      String candidateKey = manifest.substring(start, separator);
      candidateKey.trim();
      if (candidateKey == key) {
        value = manifest.substring(separator + 1, lineEnd);
        value.trim();
        return true;
      }
    }
    if (end < 0) {
      break;
    }
    start = end + 1;
  }
  return false;
}

bool parseManifest(const String &body, OtaManifest &manifest) {
  String sizeText;
  if (!valueFor(body, "version", manifest.version) ||
      !valueFor(body, "sha256", manifest.sha256) ||
      !valueFor(body, "path", manifest.path) ||
      !valueFor(body, "size", sizeText)) {
    return false;
  }
  manifest.sha256.toLowerCase();
  manifest.size = static_cast<size_t>(strtoul(sizeText.c_str(), nullptr, 10));
  return !manifest.version.isEmpty() && manifest.sha256.length() == 64 &&
         manifest.path.startsWith("/") && manifest.size > 0;
}

bool performUpdate(const OtaManifest &manifest) {
  otaInProgress = true;
  setOtaLed(true);
  HTTPClient http;
  const String url = "http://" + serverHost + ":" + String(serverPort) +
                     manifest.path;
  if (!http.begin(url)) {
    otaInProgress = false;
    return false;
  }
  http.addHeader("Authorization", "Bearer " + serverToken);
  const int status = http.GET();
  const int length = http.getSize();
  if (status != HTTP_CODE_OK || length <= 0 ||
      static_cast<size_t>(length) != manifest.size ||
      !Update.begin(manifest.size)) {
    Serial.printf("OTA: binary request failed/status %d/size %d\n", status,
                  length);
    http.end();
    Update.abort();
    otaInProgress = false;
    return false;
  }

  WiFiClient *stream = http.getStreamPtr();
  mbedtls_sha256_context sha256;
  mbedtls_sha256_init(&sha256);
  mbedtls_sha256_starts(&sha256, 0);
  uint8_t buffer[2048];
  size_t remaining = manifest.size;
  while (remaining > 0) {
    blinkOtaLed(25);
    const size_t wanted = min(remaining, sizeof(buffer));
    const size_t received = stream->readBytes(buffer, wanted);
    if (received == 0) {
      mbedtls_sha256_free(&sha256);
      Update.abort();
      http.end();
      otaInProgress = false;
      return false;
    }
    if (Update.write(buffer, received) != received ||
        mbedtls_sha256_update(&sha256, buffer, received) != 0) {
      mbedtls_sha256_free(&sha256);
      Update.abort();
      http.end();
      otaInProgress = false;
      return false;
    }
    remaining -= received;
  }

  uint8_t digest[32];
  mbedtls_sha256_finish(&sha256, digest);
  mbedtls_sha256_free(&sha256);
  char digestHex[65];
  for (size_t i = 0; i < sizeof(digest); ++i) {
    snprintf(digestHex + i * 2, 3, "%02x", digest[i]);
  }
  if (manifest.sha256 != digestHex) {
    Serial.println("OTA: SHA-256 mismatch");
    Update.abort();
    http.end();
    otaInProgress = false;
    return false;
  }
  blinkOtaLed(60);
  if (!Update.end(true)) {
    Serial.printf("OTA: finalization failed: %s\n",
                  Update.errorString());
    http.end();
    setOtaLed(false);
    otaInProgress = false;
    return false;
  }

  http.end();
  Serial.printf("OTA: version %s installed; restarting\n",
                manifest.version.c_str());
  delay(1000);
  ESP.restart();
  return true;
}

void otaTask(void *) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    if (!otaEnabled || recordingActive == nullptr || *recordingActive ||
        WiFi.status() != WL_CONNECTED ||
        (lastCheckAt != 0 &&
         millis() - lastCheckAt < DOORCAM_OTA_CHECK_INTERVAL_MS)) {
      continue;
    }
    lastCheckAt = millis();

    HTTPClient http;
    const String url = "http://" + serverHost + ":" + String(serverPort) +
                       "/firmware/manifest.txt";
    http.addHeader("Authorization", "Bearer " + serverToken);
    if (!http.begin(url)) {
      continue;
    }
    const int status = http.GET();
    if (status != HTTP_CODE_OK) {
      http.end();
      continue;
    }
    const String body = http.getString();
    http.end();
    if (body.length() > kManifestLimit) {
      Serial.println("OTA: manifest too large");
      continue;
    }

    OtaManifest manifest;
    if (!parseManifest(body, manifest)) {
      Serial.println("OTA: invalid manifest");
      continue;
    }
    if (manifest.version == DOORCAM_FIRMWARE_VERSION) {
      Serial.printf("OTA: firmware %s is current\n",
                    DOORCAM_FIRMWARE_VERSION);
      continue;
    }
    Serial.printf("OTA: updating %s -> %s\n",
                  DOORCAM_FIRMWARE_VERSION, manifest.version.c_str());
    if (!performUpdate(manifest)) {
      setOtaLed(false);
    }
  }
}

}  // namespace

bool isOtaInProgress() {
  return otaInProgress;
}

void startOtaUpdater(bool *isRecording, bool enabled, const char *ssid,
                     const char *password, const char *host, uint16_t port,
                     const char *token) {
  recordingActive = reinterpret_cast<bool volatile *>(isRecording);
  otaEnabled = enabled && host[0] != '\0' && token[0] != '\0';
  if (!otaEnabled) {
    Serial.println("OTA updater disabled");
    return;
  }
  serverHost = host;
  serverPort = port;
  serverToken = token;
  const esp_partition_t *running = esp_ota_get_running_partition();
  esp_ota_img_states_t state;
  if (running != nullptr &&
      esp_ota_get_state_partition(running, &state) == ESP_OK &&
      state == ESP_OTA_IMG_PENDING_VERIFY) {
    if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
      Serial.println("OTA: boot validated; rollback cancelled");
    } else {
      Serial.println("WARN: OTA: failed to mark boot valid");
    }
  }
  xTaskCreatePinnedToCore(otaTask, "ota", 16384, nullptr, 1, nullptr, 1);
  Serial.printf("OTA updater enabled on %s:%u; current version %s\n",
                host, port, DOORCAM_FIRMWARE_VERSION);
}
