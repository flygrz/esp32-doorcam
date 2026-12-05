#include "upload_client.h"

#include <Arduino.h>
#include <SD.h>
#include <WiFi.h>
#include <mbedtls/sha256.h>
#include "ota_updater.h"

namespace {

bool volatile *recordingActive = nullptr;
String *receiverHost = nullptr;
uint16_t receiverPort = 0;
String *deviceId = nullptr;
String *deviceToken = nullptr;
bool uploadEnabled = false;
uint32_t nextAttemptAt = 0;
wl_status_t lastWifiStatus = WL_IDLE_STATUS;
uint32_t lastUploadStatusAt = 0;
uint8_t transferBuffer[2048];

bool sendFile(const String &path) {
  File file = SD.open(path, FILE_READ);
  if (!file) {
    Serial.printf("Upload: cannot open %s\n", path.c_str());
    return false;
  }

  NetworkClient client;
  IPAddress receiverIp;
  if (!receiverIp.fromString(*receiverHost)) {
    Serial.printf("Upload: invalid receiver address %s\n",
                  receiverHost->c_str());
    file.close();
    return false;
  }
  if (!client.connect(receiverIp, receiverPort)) {
    file.close();
    return false;
  }
  client.setTimeout(5000);

  mbedtls_sha256_context sha256;
  mbedtls_sha256_init(&sha256);
  mbedtls_sha256_starts(&sha256, 0);
  while (file.available()) {
    const size_t bytes = file.read(transferBuffer, sizeof(transferBuffer));
    if (bytes == 0 ||
        mbedtls_sha256_update(&sha256, transferBuffer, bytes) != 0) {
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

  while (file.available()) {
    const size_t bytes = file.read(transferBuffer, sizeof(transferBuffer));
    if (bytes == 0 ||
        client.write(transferBuffer, bytes) != bytes) {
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
  if (SD.exists(sent)) {
    SD.remove(sent);
  }
  if (!SD.rename(path, sent)) {
    Serial.printf("Upload: could not retire %s after acknowledgement\n",
                  path.c_str());
    return false;
  }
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
    if (!uploadEnabled || isOtaInProgress() ||
        recordingActive == nullptr || *recordingActive ||
        millis() < nextAttemptAt) {
      continue;
    }

    if (millis() - lastUploadStatusAt >= 15000) {
      lastUploadStatusAt = millis();
      const wl_status_t status = WiFi.status();
      if (status != lastWifiStatus) {
        Serial.printf("Wi-Fi status: %d\n", status);
        lastWifiStatus = status;
      }
      if (status == WL_CONNECTED) {
        Serial.printf("Wi-Fi connected: %s -> %s:%u\n",
                      WiFi.localIP().toString().c_str(),
                      receiverHost->c_str(), receiverPort);
      }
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
      Serial.printf("Uploading completed event: %s\n", path.c_str());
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
  xTaskCreatePinnedToCore(uploadTask, "upload", 16384, nullptr, 1, nullptr, 1);
  Serial.printf("Upload client enabled for %s:%u\n", host, port);
}
