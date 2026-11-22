#include "upload_client.h"

#include <Arduino.h>
#include <SD.h>
#include <WiFi.h>
#include <mbedtls/sha256.h>

namespace {

bool volatile *recordingActive = nullptr;
String *receiverHost = nullptr;
uint16_t receiverPort = 0;
String *deviceId = nullptr;
String *deviceToken = nullptr;
bool uploadEnabled = false;
uint32_t nextAttemptAt = 0;

bool sendFile(const String &path) {
  File file = SD.open(path, FILE_READ);
  if (!file) {
    Serial.printf("Upload: cannot open %s\n", path.c_str());
    return false;
  }

  NetworkClient client;
  if (!client.connect(receiverHost->c_str(), receiverPort)) {
    file.close();
    return false;
  }
  client.setTimeout(5000);

  mbedtls_sha256_context sha256;
  mbedtls_sha256_init(&sha256);
  mbedtls_sha256_starts(&sha256, 0);
  uint8_t hashBuffer[4096];
  while (file.available()) {
    const size_t bytes = file.read(hashBuffer, sizeof(hashBuffer));
    if (bytes == 0 ||
        mbedtls_sha256_update(&sha256, hashBuffer, bytes) != 0) {
      mbedtls_sha256_free(&sha256);
      file.close();
      client.stop();
      return false;
    }
  }
  uint8_t digest[32];
  mbedtls_sha256_finish(&sha256, digest);
  mbedtls_sha256_free(&sha256);
  char digestHex[65];
  for (size_t i = 0; i < sizeof(digest); ++i) {
    snprintf(digestHex + i * 2, 3, "%02x", digest[i]);
  }

  file.seek(0);
  client.printf("DOORCAM2 %s %s %s %llu %s\n", deviceToken->c_str(),
                deviceId->c_str(), path.substring(path.lastIndexOf('/') + 1).c_str(),
                static_cast<unsigned long long>(file.size()), digestHex);

  uint8_t buffer[4096];
  while (file.available()) {
    const size_t bytes = file.read(buffer, sizeof(buffer));
    if (bytes == 0 || client.write(buffer, bytes) != bytes) {
      client.stop();
      file.close();
      return false;
    }
  }
  file.close();

  const String acknowledgement = client.readStringUntil('\n');
  client.stop();
  if (acknowledgement != "OK") {
    Serial.printf("Upload rejected: %s\n", acknowledgement.c_str());
    return false;
  }

  const String sent = path + ".uploaded";
  SD.rename(path, sent);
  Serial.printf("Upload confirmed: %s\n", path.c_str());
  return true;
}

bool uploadEventMarker(const String &markerPath) {
  File marker = SD.open(markerPath, FILE_READ);
  if (!marker) {
    return false;
  }

  String aviName;
  String wavName;
  while (marker.available()) {
    String line = marker.readStringUntil('\n');
    line.trim();
    if (line.startsWith("avi=")) {
      aviName = line.substring(4);
    } else if (line.startsWith("wav=")) {
      wavName = line.substring(4);
    }
  }
  marker.close();

  if (aviName.isEmpty()) {
    Serial.printf("Upload: invalid marker %s\n", markerPath.c_str());
    return false;
  }

  const String aviPath = String("/doorcam/") + aviName;
  if (SD.exists(aviPath) && !sendFile(aviPath)) {
    return false;
  }
  if (!SD.exists(aviPath) && !SD.exists(aviPath + ".uploaded")) {
    Serial.printf("Upload: missing event video %s\n", aviPath.c_str());
    return false;
  }

  if (!wavName.isEmpty()) {
    const String wavPath = String("/doorcam/") + wavName;
    if (SD.exists(wavPath) && !sendFile(wavPath)) {
      return false;
    }
    if (!SD.exists(wavPath) && !SD.exists(wavPath + ".uploaded")) {
      Serial.printf("Upload: missing event audio %s\n", wavPath.c_str());
      return false;
    }
  }

  return sendFile(markerPath);
}

void uploadTask(void *) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
    if (!uploadEnabled || recordingActive == nullptr || *recordingActive ||
        millis() < nextAttemptAt) {
      continue;
    }

    if (WiFi.status() != WL_CONNECTED) {
      WiFi.begin();
      nextAttemptAt = millis() + 15000;
      continue;
    }

    File root = SD.open("/doorcam");
    if (!root) {
      nextAttemptAt = millis() + 30000;
      continue;
    }
    for (File entry = root.openNextFile(); entry; entry = root.openNextFile()) {
      String path = entry.path();
      if (entry.isDirectory() ||
          !path.endsWith(".done")) {
        entry.close();
        continue;
      }
      entry.close();
      if (!uploadEventMarker(path)) {
        nextAttemptAt = millis() + 30000;
        break;
      }
      vTaskDelay(pdMS_TO_TICKS(100));
    }
    root.close();
    nextAttemptAt = millis() + 10000;
  }
}

}  // namespace

void startUploadClient(bool *isRecording, bool enabled, const char *ssid,
                       const char *password, const char *host, uint16_t port,
                       const char *id, const char *token) {
  recordingActive = reinterpret_cast<bool volatile *>(isRecording);
  uploadEnabled = enabled && host[0] != '\0' && token[0] != '\0';
  if (!uploadEnabled) {
    Serial.println("Upload client disabled");
    return;
  }

  static String hostStorage;
  static String idStorage;
  static String tokenStorage;
  hostStorage = host;
  idStorage = id;
  tokenStorage = token;
  receiverHost = &hostStorage;
  receiverPort = port;
  deviceId = &idStorage;
  deviceToken = &tokenStorage;

  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
  xTaskCreatePinnedToCore(uploadTask, "upload", 8192, nullptr, 1, nullptr, 0);
  Serial.printf("Upload client enabled for %s:%u\n", host, port);
}
