#include "upload_client.h"

#include <Arduino.h>
#include <SD.h>
#include <WiFi.h>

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

  client.printf("DOORCAM1 %s %s %s %llu\n", deviceToken->c_str(),
                deviceId->c_str(), path.substring(path.lastIndexOf('/') + 1).c_str(),
                static_cast<unsigned long long>(file.size()));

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
          !(path.endsWith(".avi") || path.endsWith(".wav"))) {
        entry.close();
        continue;
      }
      entry.close();
      if (!sendFile(path)) {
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
