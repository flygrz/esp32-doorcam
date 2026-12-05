#include <Arduino.h>
#include <ESP_I2S.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <Wire.h>
#include <esp_camera.h>
#include <img_converters.h>

#include "board_display.h"
#include "elecrow_aw9523.h"
#include "mjpeg_avi_writer.h"
#include "ota_updater.h"
#include "remote_diagnostics.h"
#include "upload_client.h"

#if __has_include("app_config.h")
#include "app_config.h"
#endif

#ifndef DOORCAM_MOTION_TIMEOUT_MS
#define DOORCAM_MOTION_TIMEOUT_MS (30UL * 1000UL)
#endif
#ifndef DOORCAM_MOTION_SENSITIVITY
#define DOORCAM_MOTION_SENSITIVITY 70
#endif
#ifndef DOORCAM_GLOBAL_LIGHT_REJECTION_PERCENT
#define DOORCAM_GLOBAL_LIGHT_REJECTION_PERCENT 70
#endif
#ifndef DOORCAM_CAMERA_MODEL
#define DOORCAM_CAMERA_MODEL "auto"
#endif
#ifndef DOORCAM_AUDIO_ENABLED
#define DOORCAM_AUDIO_ENABLED 0
#endif
#ifndef DOORCAM_FRAME_INTERVAL_MS
#define DOORCAM_FRAME_INTERVAL_MS 100
#endif
#ifndef DOORCAM_UPLOAD_ENABLED
#define DOORCAM_UPLOAD_ENABLED 0
#endif
#ifndef DOORCAM_WIFI_SSID
#define DOORCAM_WIFI_SSID ""
#endif
#ifndef DOORCAM_WIFI_PASSWORD
#define DOORCAM_WIFI_PASSWORD ""
#endif
#ifndef DOORCAM_RECEIVER_HOST
#define DOORCAM_RECEIVER_HOST ""
#endif
#ifndef DOORCAM_RECEIVER_PORT
#define DOORCAM_RECEIVER_PORT 23456
#endif
#ifndef DOORCAM_OTA_PORT
#define DOORCAM_OTA_PORT 23500
#endif
#ifndef DOORCAM_DEVICE_ID
#define DOORCAM_DEVICE_ID "doorcam-01"
#endif
#ifndef DOORCAM_DEVICE_TOKEN
#define DOORCAM_DEVICE_TOKEN ""
#endif

namespace {

constexpr int kI2cSda = 16;
constexpr int kI2cScl = 15;
constexpr int kSdSck = 7;
constexpr int kSdMiso = 6;
constexpr int kSdMosi = 8;
constexpr int kSdCs = -1;

constexpr int kFrameWidth = 1600;
constexpr int kFrameHeight = 1200;
constexpr int kDisplayWidth = 240;
constexpr int kDisplayHeight = 284;
constexpr int kMotionWidth = (kFrameWidth + 9) / 10;
constexpr int kMotionHeight = (kFrameHeight + 9) / 10;
constexpr int kMotionPixels = kMotionWidth * kMotionHeight;
constexpr int kWarmupFrames = 15;
constexpr int kMotionDebounceFrames = 3;
constexpr int kMinChangedPixels = kMotionPixels / 33;
constexpr uint8_t kDisplayBrightness = 100;

MjpegAviWriter recorder;
File audioFile;
I2SClass microphone;

bool displayOn = false;
bool manualDisplayOverride = false;
bool motionActive = false;
bool cameraReady = false;
bool frameSizeLogged = false;
bool sdReady = false;
bool motionBaselineReady = false;
bool audioFileOpen = false;
bool audioReady = false;
uint8_t motionBackground[kMotionPixels];
uint8_t motionLuminance[kMotionPixels];
uint16_t *displayBuffer = nullptr;
uint8_t *jpegBuffer = nullptr;
uint8_t changedRun = 0;
uint16_t lastChangedPixels = 0;
uint16_t manualOffScore = 0;
int motionSensitivity = DOORCAM_MOTION_SENSITIVITY;
uint32_t motionTimeoutMs = DOORCAM_MOTION_TIMEOUT_MS;
int globalLightRejectionPercent = DOORCAM_GLOBAL_LIGHT_REJECTION_PERCENT;
bool displayFitMode = false;
bool displayRotation180 = true;
bool cameraRotation180 = false;
bool remoteLogging = false;
bool sdLogging = true;
char cameraModel[8] = {};
uint16_t warmupFrames = 0;
uint32_t lastMotionAt = 0;
uint32_t lastDisplayActivityAt = 0;
uint32_t lastFrameAt = 0;
uint32_t lastCameraRetryAt = 0;
uint32_t eventNumber = 0;
bool touching = false;
char audioPath[64] = {};

camera_config_t cameraConfig = {
    .pin_pwdn = -1,
    .pin_reset = -1,
    .pin_xclk = 39,
    .pin_sccb_sda = 41,
    .pin_sscb_scl = 40,
    .pin_d7 = 46,
    .pin_d6 = 38,
    .pin_d5 = 47,
    .pin_d4 = 21,
    .pin_d3 = 19,
    .pin_d2 = 17,
    .pin_d1 = 18,
    .pin_d0 = 20,
    .pin_vsync = 42,
    .pin_href = 45,
    .pin_pclk = 48,
    .xclk_freq_hz = 10000000,
    .ledc_timer = LEDC_TIMER_0,
    .ledc_channel = LEDC_CHANNEL_0,
    .pixel_format = PIXFORMAT_RGB565,
    .frame_size = FRAMESIZE_UXGA,
    .jpeg_quality = 12,
    .fb_count = 1,
    .fb_location = CAMERA_FB_IN_PSRAM,
    .grab_mode = CAMERA_GRAB_LATEST,
};

bool cameraModelIs(const char *name) {
  return strcmp(cameraModel, name) == 0;
}

bool setCameraModel(const char *name) {
  if (strcmp(name, "auto") != 0 &&
      strcmp(name, "gc2145") != 0 &&
      strcmp(name, "ov2640") != 0) {
    return false;
  }
  strncpy(cameraModel, name, sizeof(cameraModel) - 1);
  cameraModel[sizeof(cameraModel) - 1] = '\0';
  return true;
}

bool initializeCamera() {
  esp_err_t result = esp_camera_init(&cameraConfig);
  if (result != ESP_OK) {
    Serial.printf("ERROR: camera init failed: 0x%x\n", result);
    esp_camera_deinit();
    char message[64];
    snprintf(message, sizeof(message), "camera init failed 0x%x", result);
    remoteDiagnostic("ERROR", message);
    return false;
  }

  sensor_t *sensor = esp_camera_sensor_get();
  if (sensor == nullptr) {
    Serial.println("ERROR: camera sensor unavailable");
    return false;
  }

  const bool isGc2145 = sensor->id.PID == 0x2145;
  const bool isOv2640 = sensor->id.PID == 0x26;
  if ((cameraModelIs("gc2145") && !isGc2145) ||
      (cameraModelIs("ov2640") && !isOv2640) ||
      (cameraModelIs("auto") && !isGc2145 && !isOv2640)) {
    Serial.printf("ERROR: camera_model=%s does not match detected PID 0x%04x\n",
                  cameraModel, sensor->id.PID);
    esp_camera_deinit();
    return false;
  }

  sensor->set_brightness(sensor, isGc2145 ? -2 : 0);
  sensor->set_contrast(sensor, isGc2145 ? -1 : 0);
  sensor->set_saturation(sensor, isGc2145 ? -2 : 0);
  sensor->set_special_effect(sensor, 0);
  sensor->set_whitebal(sensor, 1);
  sensor->set_awb_gain(sensor, 0);
  sensor->set_wb_mode(sensor, 0);
  sensor->set_exposure_ctrl(sensor, 1);
  sensor->set_aec2(sensor, 1);
  sensor->set_ae_level(sensor, 0);
  sensor->set_gain_ctrl(sensor, 1);
  sensor->set_bpc(sensor, 0);
  sensor->set_wpc(sensor, 1);
  sensor->set_raw_gma(sensor, 1);
  sensor->set_lenc(sensor, 1);
  sensor->set_hmirror(sensor, cameraRotation180 ? 1 : 0);
  sensor->set_vflip(sensor, cameraRotation180 ? 1 : 0);
  sensor->set_dcw(sensor, 1);

  Serial.printf("Camera initialized: %s (PID 0x%04x, requested %s)\n",
                isGc2145 ? "GC2145" : "OV2640", sensor->id.PID, cameraModel);
  return true;
}

bool initializeSd() {
  SPI.begin(kSdSck, kSdMiso, kSdMosi, kSdCs);
  if (!SD.begin()) {
    Serial.println("SD card unavailable; recording and upload queue disabled");
    return false;
  }

  if (!SD.exists("/doorcam")) {
    SD.mkdir("/doorcam");
  }
  Serial.printf("SD card ready: %llu MiB\n", SD.totalBytes() / (1024ULL * 1024ULL));
  return true;
}

void loadSdConfiguration() {
  constexpr char configPath[] = "/doorcam/config.txt";
  bool createDefault = !SD.exists(configPath);
  if (!createDefault) {
    File existing = SD.open(configPath, FILE_READ);
    createDefault = !existing || existing.size() == 0;
    existing.close();
  }
  if (createDefault) {
    SD.remove(configPath);
    File config = SD.open(configPath, FILE_WRITE);
    if (!config) {
      Serial.println("WARN: could not create /doorcam/config.txt");
      return;
    }
    config.printf("# Higher values require stronger motion.\n");
    config.printf("motion_sensitivity=%d\n", motionSensitivity);
    config.printf("# Time after the last motion before recording and display stop.\n");
    config.printf("motion_timeout_ms=%lu\n",
                 static_cast<unsigned long>(motionTimeoutMs));
    config.printf(
        "# Reject same-direction brightness changes covering this percentage of frame.\n");
    config.printf("global_light_rejection_percent=%d\n",
                 globalLightRejectionPercent);
    config.printf("# Preview framing: crop preserves aspect ratio; fit letterboxes.\n");
    config.printf("display_mode=%s\n", displayFitMode ? "fit" : "crop");
    config.printf("# Display-only orientation: 0 or 180 degrees.\n");
    config.printf("display_rotation=%d\n", displayRotation180 ? 180 : 0);
    config.printf("# Camera orientation: 0 or 180 degrees.\n");
    config.printf("camera_rotation=%d\n", cameraRotation180 ? 180 : 0);
    config.printf("# Camera module: auto, gc2145, or ov2640.\n");
    config.printf("camera_model=%s\n", cameraModel);
    config.printf("# Upload periodic remote diagnostics to the Pi.\n");
    config.printf("remote_logging=%d\n", remoteLogging ? 1 : 0);
    config.printf("# Keep local diagnostics on the SD card.\n");
    config.printf("sd_logging=%d\n", sdLogging ? 1 : 0);
    config.flush();
    config.close();
    Serial.println("Created /doorcam/config.txt with default motion sensitivity");
  }

  File config = SD.open(configPath, FILE_READ);
  if (!config) {
    Serial.println("WARN: could not read /doorcam/config.txt; using compiled default");
    return;
  }

  char contents[1024];
  const size_t bytes = config.readBytes(
      contents, min(sizeof(contents) - 1, static_cast<size_t>(config.size())));
  contents[bytes] = '\0';
  config.close();
  Serial.printf("Read /doorcam/config.txt (%u bytes)\n",
                static_cast<unsigned int>(bytes));

  bool found = false;
  bool timeoutFound = false;
  bool lightRejectionFound = false;
  bool displayModeFound = false;
  bool displayRotationFound = false;
  bool cameraRotationFound = false;
  bool cameraModelFound = false;
  bool remoteLoggingFound = false;
  bool sdLoggingFound = false;
  char *line = contents;
  while (line < contents + bytes) {
    char *end = strpbrk(line, "\r\n");
    if (end != nullptr) {
      *end = '\0';
    }
    while (*line == ' ' || *line == '\t') {
      ++line;
    }
    if (*line != '\0' && *line != '#') {
      char *separator = strchr(line, '=');
      if (separator != nullptr) {
        *separator = '\0';
        char *keyEnd = separator;
        while (keyEnd > line &&
               (keyEnd[-1] == ' ' || keyEnd[-1] == '\t')) {
          *--keyEnd = '\0';
        }
        char *value = separator + 1;
        while (*value == ' ' || *value == '\t') {
          ++value;
        }
        char *valueEnd = value + strlen(value);
        while (valueEnd > value &&
               (valueEnd[-1] == ' ' || valueEnd[-1] == '\t')) {
          *--valueEnd = '\0';
        }

        if (strcmp(line, "motion_sensitivity") == 0) {
          char *parseEnd = nullptr;
          const long parsed = strtol(value, &parseEnd, 10);
          if (parseEnd == value || *parseEnd != '\0' ||
              parsed < 1 || parsed > 255) {
            Serial.printf("WARN: invalid motion_sensitivity '%s'; using %d\n",
                          value, motionSensitivity);
          } else {
            motionSensitivity = static_cast<int>(parsed);
            found = true;
          }
        } else if (strcmp(line, "motion_timeout_ms") == 0) {
          char *parseEnd = nullptr;
          const unsigned long parsed = strtoul(value, &parseEnd, 10);
          if (parseEnd == value || *parseEnd != '\0' ||
              parsed < 1000UL || parsed > 300000UL) {
            Serial.printf("WARN: invalid motion_timeout_ms '%s'; using %lu\n",
                          value, static_cast<unsigned long>(motionTimeoutMs));
          } else {
            motionTimeoutMs = static_cast<uint32_t>(parsed);
            timeoutFound = true;
          }
        } else if (strcmp(line, "global_light_rejection_percent") == 0) {
          char *parseEnd = nullptr;
          const long parsed = strtol(value, &parseEnd, 10);
          if (parseEnd == value || *parseEnd != '\0' ||
              parsed < 50 || parsed > 100) {
            Serial.printf(
                "WARN: invalid global_light_rejection_percent '%s'; using %d\n",
                value, globalLightRejectionPercent);
          } else {
            globalLightRejectionPercent = static_cast<int>(parsed);
            lightRejectionFound = true;
          }
        } else if (strcmp(line, "display_mode") == 0) {
          if (strcmp(value, "crop") == 0) {
            displayFitMode = false;
            displayModeFound = true;
          } else if (strcmp(value, "fit") == 0) {
            displayFitMode = true;
            displayModeFound = true;
          } else {
            Serial.printf("WARN: invalid display_mode '%s'; using %s\n",
                          value, displayFitMode ? "fit" : "crop");
          }
        } else if (strcmp(line, "camera_model") == 0) {
          if (setCameraModel(value)) {
            cameraModelFound = true;
          } else {
            Serial.printf("WARN: invalid camera_model '%s'; using %s\n",
                          value, cameraModel);
          }
        } else if (strcmp(line, "camera_rotation") == 0) {
          const long rotation = strtol(value, nullptr, 10);
          if (rotation == 0 || rotation == 180) {
            cameraRotation180 = rotation == 180;
            cameraRotationFound = true;
          } else {
            Serial.printf("WARN: invalid camera_rotation '%s'; using %d\n",
                          value, cameraRotation180 ? 180 : 0);
          }
        } else if (strcmp(line, "display_rotation") == 0) {
          const long rotation = strtol(value, nullptr, 10);
          if (rotation == 0 || rotation == 180) {
            displayRotation180 = rotation == 180;
            displayRotationFound = true;
          } else {
            Serial.printf("WARN: invalid display_rotation '%s'; using %d\n",
                          value, displayRotation180 ? 180 : 0);
          }
        } else if (strcmp(line, "remote_logging") == 0) {
          remoteLogging = strtol(value, nullptr, 10) != 0;
          remoteLoggingFound = true;
        } else if (strcmp(line, "sd_logging") == 0) {
          sdLogging = strtol(value, nullptr, 10) != 0;
          sdLoggingFound = true;
        }
      }
    }

    if (end == nullptr) {
      break;
    }
    line = end + 1;
    while (line < contents + bytes &&
           (*line == '\r' || *line == '\n')) {
      ++line;
    }
  }

  if (!timeoutFound) {
    File configUpdate = SD.open(configPath, FILE_APPEND);
    if (configUpdate) {
      configUpdate.printf(
          "# Time after the last motion before recording and display stop.\n");
      configUpdate.printf("motion_timeout_ms=%lu\n",
                          static_cast<unsigned long>(motionTimeoutMs));
      configUpdate.close();
      Serial.println("Added motion_timeout_ms to /doorcam/config.txt");
    } else {
      Serial.println("WARN: could not add motion_timeout_ms to config file");
    }
  }
  if (!lightRejectionFound) {
    File configUpdate = SD.open(configPath, FILE_APPEND);
    if (configUpdate) {
      configUpdate.printf(
          "# Reject same-direction brightness changes covering this percentage of frame.\n");
      configUpdate.printf("global_light_rejection_percent=%d\n",
                          globalLightRejectionPercent);
      configUpdate.close();
      Serial.println(
          "Added global_light_rejection_percent to /doorcam/config.txt");
    } else {
      Serial.println(
          "WARN: could not add global_light_rejection_percent to config file");
    }
  }
  if (!displayModeFound) {
    File configUpdate = SD.open(configPath, FILE_APPEND);
    if (configUpdate) {
      configUpdate.printf(
          "# Preview framing: crop preserves aspect ratio; fit letterboxes.\n");
      configUpdate.printf("display_mode=%s\n",
                          displayFitMode ? "fit" : "crop");
      configUpdate.close();
      Serial.println("Added display_mode to /doorcam/config.txt");
    } else {
      Serial.println("WARN: could not add display_mode to config file");
    }
    if (!displayRotationFound) {
      File configUpdate = SD.open(configPath, FILE_APPEND);
      if (configUpdate) {
        configUpdate.printf("# Display-only orientation: 0 or 180 degrees.\n");
        configUpdate.printf("display_rotation=%d\n",
                            displayRotation180 ? 180 : 0);
        configUpdate.close();
        Serial.println("Added display_rotation to /doorcam/config.txt");
      }
    }
    if (!cameraRotationFound) {
      File configUpdate = SD.open(configPath, FILE_APPEND);
      if (configUpdate) {
        configUpdate.printf("# Camera orientation: 0 or 180 degrees.\n");
        configUpdate.printf("camera_rotation=%d\n",
                            cameraRotation180 ? 180 : 0);
        configUpdate.close();
        Serial.println("Added camera_rotation to /doorcam/config.txt");
      }
      if (cameraRotation180 && displayRotation180) {
        displayRotation180 = false;
        File configUpdate = SD.open(configPath, FILE_APPEND);
        if (configUpdate) {
          configUpdate.printf("# Avoid double 180 rotation during migration.\n");
          configUpdate.printf("display_rotation=0\n");
          configUpdate.close();
        }
        Serial.println(
            "Migrated rotation defaults to camera=180, display=0");
      }
    }
  }
  if (!cameraModelFound) {
    File configUpdate = SD.open(configPath, FILE_APPEND);
    if (configUpdate) {
      configUpdate.printf("# Camera module: auto, gc2145, or ov2640.\n");
      configUpdate.printf("camera_model=%s\n", cameraModel);
      configUpdate.close();
      Serial.println("Added camera_model to /doorcam/config.txt");
    } else {
      Serial.println("WARN: could not add camera_model to config file");
    }
    if (!remoteLoggingFound) {
      File configUpdate = SD.open(configPath, FILE_APPEND);
      if (configUpdate) {
        configUpdate.printf(
            "# Upload periodic remote diagnostics to the Pi.\n");
        configUpdate.printf("remote_logging=%d\n", remoteLogging ? 1 : 0);
        configUpdate.close();
        Serial.println("Added remote_logging to /doorcam/config.txt");
      }
    }
    if (!sdLoggingFound) {
      File configUpdate = SD.open(configPath, FILE_APPEND);
      if (configUpdate) {
        configUpdate.printf("# Keep local diagnostics on the SD card.\n");
        configUpdate.printf("sd_logging=%d\n", sdLogging ? 1 : 0);
        configUpdate.close();
        Serial.println("Added sd_logging to /doorcam/config.txt");
      }
    }
  }

  Serial.printf("Motion sensitivity%s: %d (higher is less sensitive)\n",
                found ? "" : " default", motionSensitivity);
  Serial.printf("Motion timeout: %lu ms\n",
                static_cast<unsigned long>(motionTimeoutMs));
  Serial.printf("Global light rejection: %d%%\n",
                globalLightRejectionPercent);
  Serial.printf("Display mode: %s\n", displayFitMode ? "fit" : "crop");
  Serial.printf("Display rotation: %d\n", displayRotation180 ? 180 : 0);
  Serial.printf("Camera rotation: %d\n", cameraRotation180 ? 180 : 0);
  Serial.printf("Camera model request: %s\n", cameraModel);
  Serial.printf("Remote logging: %s\n", remoteLogging ? "enabled" : "disabled");
  Serial.printf("SD logging: %s\n", sdLogging ? "enabled" : "disabled");
}

void ensureNextEventNumber() {
  do {
    char path[64];
    snprintf(path, sizeof(path), "/doorcam/event-%lu.avi",
             static_cast<unsigned long>(++eventNumber));
    if (!SD.exists(path)) {
      --eventNumber;
      return;
    }
  } while (eventNumber < 1000000);
}

bool initializeAudio() {
  if (!DOORCAM_AUDIO_ENABLED || !sdReady) {
    return false;
  }
  microphone.setPinsPdmRx(1, 2);
  if (!microphone.begin(I2S_MODE_PDM_RX, 16000, I2S_DATA_BIT_WIDTH_16BIT,
                        I2S_SLOT_MODE_MONO)) {
    Serial.println("ERROR: I2S microphone initialization failed");
    return false;
  }
  return true;
}

void patchWavU32(size_t position, uint32_t value) {
  const size_t original = audioFile.position();
  audioFile.seek(position);
  audioFile.write(reinterpret_cast<const uint8_t *>(&value), sizeof(value));
  audioFile.seek(original);
}

bool startAudioRecording(const char *stem) {
  if (!audioReady) {
    return false;
  }
  snprintf(audioPath, sizeof(audioPath), "%s.wav", stem);
  audioFile = SD.open(audioPath, FILE_WRITE);
  if (!audioFile) {
    Serial.println("ERROR: could not create audio sidecar");
    return false;
  }
  audioFileOpen = true;
  audioFile.write(reinterpret_cast<const uint8_t *>("RIFF"), 4);
  const uint32_t zero = 0;
  audioFile.write(reinterpret_cast<const uint8_t *>(&zero), 4);
  audioFile.write(reinterpret_cast<const uint8_t *>("WAVEfmt "), 8);
  const uint32_t formatSize = 16;
  const uint16_t pcm = 1;
  const uint16_t channels = 1;
  const uint32_t sampleRate = 16000;
  const uint32_t byteRate = sampleRate * 2;
  const uint16_t blockAlign = 2;
  const uint16_t bitsPerSample = 16;
  audioFile.write(reinterpret_cast<const uint8_t *>(&formatSize), 4);
  audioFile.write(reinterpret_cast<const uint8_t *>(&pcm), 2);
  audioFile.write(reinterpret_cast<const uint8_t *>(&channels), 2);
  audioFile.write(reinterpret_cast<const uint8_t *>(&sampleRate), 4);
  audioFile.write(reinterpret_cast<const uint8_t *>(&byteRate), 4);
  audioFile.write(reinterpret_cast<const uint8_t *>(&blockAlign), 2);
  audioFile.write(reinterpret_cast<const uint8_t *>(&bitsPerSample), 2);
  audioFile.write(reinterpret_cast<const uint8_t *>("data"), 4);
  audioFile.write(reinterpret_cast<const uint8_t *>(&zero), 4);
  return true;
}

void writeAudioChunk() {
  if (!audioFileOpen) {
    return;
  }
  uint8_t buffer[3200];
  const size_t bytes = microphone.readBytes(
      reinterpret_cast<char *>(buffer), sizeof(buffer));
  if (bytes > 0 && audioFile.write(buffer, bytes) != bytes) {
    Serial.println("ERROR: failed to write audio sample");
  }
}

void finishAudioRecording() {
  if (!audioFileOpen) {
    return;
  }
  const uint32_t end = audioFile.position();
  patchWavU32(4, end - 8);
  patchWavU32(40, end - 44);
  audioFile.flush();
  audioFile.close();
  audioFileOpen = false;
  Serial.printf("Audio finalized: %s\n", audioPath);
}

void setDisplay(bool enabled, const char *reason) {
  if (displayOn == enabled) {
    return;
  }

  displayOn = enabled;
  boardIo.setBacklight(enabled ? kDisplayBrightness : 0);
  if (enabled) {
    lastDisplayActivityAt = millis();
    Serial.printf("Display on: %s\n", reason);
  } else {
    display.fillScreen(TFT_BLACK);
    Serial.printf("Display off: %s\n", reason);
  }
  const String displayMessage =
      String("display ") + (enabled ? "on: " : "off: ") + reason;
  remoteDiagnostic(enabled ? "INFO" : "WARN", displayMessage.c_str());
}

bool decodeMotionFrame(const camera_fb_t *frame) {
  if (frame->format != PIXFORMAT_RGB565 ||
      frame->width != kFrameWidth || frame->height != kFrameHeight) {
    return false;
  }

  const auto *pixels = reinterpret_cast<const uint16_t *>(frame->buf);
  int output = 0;
  for (int y = 4; y < kFrameHeight; y += 10) {
    for (int x = 4; x < kFrameWidth; x += 10) {
      const uint16_t pixel = pixels[y * kFrameWidth + x];
      ++output;
    const uint8_t red = ((pixel >> 11) & 0x1F) * 255 / 31;
    const uint8_t green = ((pixel >> 5) & 0x3F) * 255 / 63;
    const uint8_t blue = (pixel & 0x1F) * 255 / 31;
    const uint8_t luminance = (red * 30 + green * 59 + blue * 11) / 100;

      if (!motionBaselineReady) {
        motionBackground[output - 1] = luminance;
      } else {
        motionLuminance[output - 1] = luminance;
      }
    }
  }
  return true;
}

bool detectMotion(const camera_fb_t *frame) {
  if (!decodeMotionFrame(frame)) {
    return false;
  }

  if (!motionBaselineReady) {
    if (++warmupFrames >= kWarmupFrames) {
      motionBaselineReady = true;
      Serial.println("Motion detector baseline ready");
      remoteDiagnostic("INFO", "motion detector baseline ready");
    }
    return false;
  }

  int changedPixels = 0;
  int brighterPixels = 0;
  int darkerPixels = 0;
  for (int i = 0; i < kMotionPixels; ++i) {
    const int signedDifference =
        static_cast<int>(motionLuminance[i]) -
        static_cast<int>(motionBackground[i]);
    const int difference = abs(signedDifference);
    if (difference >= motionSensitivity) {
      ++changedPixels;
      if (signedDifference > 0) {
        ++brighterPixels;
      } else {
        ++darkerPixels;
      }
    }
    motionBackground[i] =
        (motionBackground[i] * 31 + motionLuminance[i]) / 32;
  }

  lastChangedPixels = changedPixels;
  const int globalChangeLimit =
      (kMotionPixels * globalLightRejectionPercent + 99) / 100;
  if (brighterPixels >= globalChangeLimit ||
      darkerPixels >= globalChangeLimit) {
    Serial.printf("Ignored global light change: brighter=%d darker=%d\n",
                  brighterPixels, darkerPixels);
    return false;
  }
  return changedPixels >= kMinChangedPixels;
}

void startMotionEvent() {
  const uint32_t now = millis();
  motionActive = true;
  lastMotionAt = now;
  manualDisplayOverride = false;
  setDisplay(true, "motion");

  if (!sdReady) {
    return;
  }

  ensureNextEventNumber();
  char path[64];
  snprintf(path, sizeof(path), "/doorcam/event-%lu.avi",
           static_cast<unsigned long>(++eventNumber));
  if (recorder.begin(path, kFrameWidth, kFrameHeight,
                     1000 / DOORCAM_FRAME_INTERVAL_MS)) {
    Serial.printf("Recording %s\n", path);
    char stem[60];
    strncpy(stem, path, sizeof(stem) - 1);
    char *extension = strrchr(stem, '.');
    if (extension != nullptr) {
      *extension = '\0';
    }
    startAudioRecording(stem);
  } else {
    Serial.println("ERROR: could not start recording");
  }
}

void stopMotionEvent() {
  if (!motionActive) {
    return;
  }
  motionActive = false;
  remoteDiagnostic("INFO", "motion event finalized");
  if (recorder.isOpen()) {
    if (recorder.finish()) {
      Serial.printf("Recording finalized: %s (%lu frames)\n",
                    recorder.path(), static_cast<unsigned long>(recorder.frameCount()));
    } else {
      Serial.println("ERROR: recording finalization failed");
    }
  }
  finishAudioRecording();

  if (sdReady) {
    const String aviPath = recorder.path();
    const String donePath =
        aviPath.substring(0, aviPath.lastIndexOf('.')) + ".done";
    File marker = SD.open(donePath, FILE_WRITE);
    if (marker) {
      marker.printf("avi=%s\n",
                    aviPath.substring(aviPath.lastIndexOf('/') + 1).c_str());
      if (audioReady && SD.exists(audioPath)) {
        marker.printf("wav=%s\n",
                      String(audioPath).substring(
                          String(audioPath).lastIndexOf('/') + 1).c_str());
      }
      marker.close();
      Serial.printf("Upload marker created: %s\n", donePath.c_str());
    } else {
      Serial.printf("ERROR: could not create upload marker %s\n",
                    donePath.c_str());
    }
  }
}

void processTouch() {
  uint16_t rawX;
  uint16_t y;
  const bool nowTouching = display.getTouch(&rawX, &y);

  if (nowTouching && !touching) {
    const uint16_t x = 239 - rawX;
    Serial.printf("Touch: x=%u y=%u\n", x, y);
    if (displayOn) {
      manualDisplayOverride = true;
      manualOffScore = lastChangedPixels;
      setDisplay(false, "manual touch");
    } else {
      manualDisplayOverride = false;
      setDisplay(true, "manual touch");
    }
  }
  touching = nowTouching;
}

void drawCameraFrame(const camera_fb_t *frame) {
  if (!displayOn || displayBuffer == nullptr ||
      frame->format != PIXFORMAT_RGB565) {
    return;
  }

  const auto *source = reinterpret_cast<const uint16_t *>(frame->buf);
  if (displayFitMode) {
    constexpr int fittedHeight =
        kDisplayWidth * kFrameHeight / kFrameWidth;
    constexpr int top = (kDisplayHeight - fittedHeight) / 2;
    constexpr int bottom = top + fittedHeight;
    for (int y = 0; y < kDisplayHeight; ++y) {
      if (y < top || y >= bottom) {
        for (int x = 0; x < kDisplayWidth; ++x) {
          displayBuffer[y * kDisplayWidth + x] = 0;
        }
        continue;
      }
      const int sourceY = (y - top) * kFrameHeight / fittedHeight;
      for (int x = 0; x < kDisplayWidth; ++x) {
        const int sourceX = x * kFrameWidth / kDisplayWidth;
        displayBuffer[y * kDisplayWidth + x] =
            source[sourceY * kFrameWidth + sourceX];
      }
    }
  } else {
    constexpr int cropWidth =
        kDisplayWidth * kFrameHeight / kDisplayHeight;
    constexpr int xOffset = (kFrameWidth - cropWidth) / 2;
    for (int y = 0; y < kDisplayHeight; ++y) {
      const int sourceY = y * kFrameHeight / kDisplayHeight;
      for (int x = 0; x < kDisplayWidth; ++x) {
        const int sourceX = xOffset + x * cropWidth / kDisplayWidth;
        displayBuffer[y * kDisplayWidth + x] =
            source[sourceY * kFrameWidth + sourceX];
      }
    }
  }

  if (displayRotation180) {
    for (int i = 0; i < (kDisplayWidth * kDisplayHeight) / 2; ++i) {
      const int opposite = kDisplayWidth * kDisplayHeight - 1 - i;
      const uint16_t pixel = displayBuffer[i];
      displayBuffer[i] = displayBuffer[opposite];
      displayBuffer[opposite] = pixel;
    }
  }

  display.startWrite();
  display.pushImage(0, 0, kDisplayWidth, kDisplayHeight, displayBuffer);
  display.setTextDatum(TL_DATUM);
  display.setTextColor(TFT_WHITE, TFT_BLACK);
  display.setTextSize(1);
  display.drawString(recorder.isOpen() ? "REC" : "LIVE", 6, 6);
  display.endWrite();
}

void processFrame() {
  if (!cameraReady) {
    return;
  }

  camera_fb_t *frame = esp_camera_fb_get();
  if (frame == nullptr) {
    Serial.println("WARN: camera frame unavailable");
    return;
  }
  if (!frameSizeLogged) {
    frameSizeLogged = true;
    Serial.printf("Camera frame: %ux%u, %u bytes, format %u\n",
                  frame->width, frame->height,
                  static_cast<unsigned int>(frame->len), frame->format);
  }

  const bool rawMotion = detectMotion(frame);
  if (rawMotion) {
    changedRun = min<uint8_t>(changedRun + 1, kMotionDebounceFrames);
  } else {
    changedRun = 0;
    manualDisplayOverride = false;
  }

  const uint32_t now = millis();
  if (changedRun >= kMotionDebounceFrames) {
    if (!motionActive) {
      startMotionEvent();
      remoteDiagnostic("INFO", "motion event started");
    }
    lastMotionAt = now;
    if (!displayOn) {
      const uint16_t wakeIncrease =
          static_cast<uint16_t>(max<int>(24, manualOffScore / 4));
      if (!manualDisplayOverride ||
          lastChangedPixels >= manualOffScore + wakeIncrease) {
        setDisplay(true, manualDisplayOverride ? "new motion after manual off"
                                                : "continued motion");
        manualDisplayOverride = false;
      }
    }
  }

  if (rawMotion && (now % 5000UL < DOORCAM_FRAME_INTERVAL_MS)) {
    Serial.printf("Motion score: %u/%u\n", lastChangedPixels, kMotionPixels);
  }

  if (motionActive && recorder.isOpen()) {
    size_t jpegLength = 0;
    if (fmt2jpg(frame->buf, frame->len, frame->width, frame->height,
                PIXFORMAT_RGB565, 12, &jpegBuffer, &jpegLength)) {
      if (!recorder.writeFrame(jpegBuffer, jpegLength)) {
        Serial.println("ERROR: failed to write video frame");
      }
      writeAudioChunk();
      free(jpegBuffer);
      jpegBuffer = nullptr;
    } else {
      Serial.println("ERROR: JPEG conversion failed");
    }
  }

  drawCameraFrame(frame);
  esp_camera_fb_return(frame);

  if (motionActive && now - lastMotionAt >= motionTimeoutMs) {
    stopMotionEvent();
  }
  if (displayOn && !motionActive &&
      now - lastDisplayActivityAt >= motionTimeoutMs) {
    setDisplay(false, "inactivity timeout");
  }
}

}  // namespace

void cameraIndicatorTask(void *parameter);

void setup() {
  Serial.begin(115200);
  Serial.println();
  Serial.println("ESP32-S3 Elecrow doorcam");
  if (!setCameraModel(DOORCAM_CAMERA_MODEL)) {
    Serial.printf("WARN: invalid compiled camera model '%s'; using auto\n",
                  DOORCAM_CAMERA_MODEL);
    setCameraModel("auto");
  }

  if (!psramInit() || psramFound() == 0) {
    Serial.println("ERROR: PSRAM unavailable");
  }

  Wire.begin(kI2cSda, kI2cScl, 100000U);
  delay(200);
  if (!boardIo.begin()) {
    Serial.println("ERROR: AW9523 I/O expander unavailable");
  } else {
    boardIo.setPower(true);
    delay(100);
    boardIo.setBacklight(0);
  }

  display.init();
  display.initDMA();
  display.setColorDepth(16);
  display.fillScreen(TFT_BLACK);
  boardIo.setBacklight(0);

  sdReady = initializeSd();
  if (sdReady) {
    loadSdConfiguration();
  }
  audioReady = initializeAudio();
  displayBuffer = static_cast<uint16_t *>(
      heap_caps_malloc(kDisplayWidth * kDisplayHeight * sizeof(uint16_t),
                       MALLOC_CAP_SPIRAM));
  cameraReady = initializeCamera();
  if (!cameraReady) {
    Serial.println("Camera startup failed; display remains touch-enabled");
  }

  lastDisplayActivityAt = millis();
  Serial.printf("Audio capture: %s\n",
                audioReady ? "enabled" : "disabled");
  startUploadClient(&motionActive, DOORCAM_UPLOAD_ENABLED, DOORCAM_WIFI_SSID,
                    DOORCAM_WIFI_PASSWORD, DOORCAM_RECEIVER_HOST,
                    DOORCAM_RECEIVER_PORT, DOORCAM_DEVICE_ID,
                    DOORCAM_DEVICE_TOKEN);
  startOtaUpdater(&motionActive, DOORCAM_UPLOAD_ENABLED, DOORCAM_WIFI_SSID,
                  DOORCAM_WIFI_PASSWORD, DOORCAM_RECEIVER_HOST,
                  DOORCAM_OTA_PORT, DOORCAM_DEVICE_TOKEN);
  startRemoteDiagnostics(&motionActive, &remoteLogging, DOORCAM_UPLOAD_ENABLED,
                         &sdLogging,
                         DOORCAM_RECEIVER_HOST, DOORCAM_OTA_PORT,
                         DOORCAM_DEVICE_ID, DOORCAM_DEVICE_TOKEN,
                         &displayOn, &cameraReady, &sdReady,
                         &motionBaselineReady, &lastChangedPixels,
                         &lastFrameAt);
  xTaskCreatePinnedToCore(cameraIndicatorTask, "camera_led", 4096,
                          nullptr, 1, nullptr, 1);
  remoteDiagnostic("INFO", "doorcam boot complete");
  Serial.println("Display starts off; touch or motion will enable it");
}

void loop() {
  processTouch();

  const uint32_t now = millis();
  if (!cameraReady && now - lastCameraRetryAt >= 5000) {
    lastCameraRetryAt = now;
    cameraReady = initializeCamera();
    if (cameraReady) {
      remoteDiagnostic("INFO", "camera recovered by retry");
    }
  }
  if (now - lastFrameAt >= DOORCAM_FRAME_INTERVAL_MS) {
    lastFrameAt = now;
    processFrame();
  }

  delay(5);
}

void cameraIndicatorTask(void *) {
  bool orangeOn = false;
  bool hadCameraError = false;
  for (;;) {
    if (!cameraReady && !isOtaInProgress()) {
      if (!hadCameraError) {
        Serial.println("LED: camera error orange blink started");
        remoteDiagnostic("WARN", "camera error LED orange blink started");
        hadCameraError = true;
      }
      orangeOn = !orangeOn;
      boardIo.setRgb(orangeOn ? 0xFF8000 : 0x000000);
    } else if (hadCameraError && !isOtaInProgress()) {
      boardIo.setRgb(0x000000);
      orangeOn = false;
      hadCameraError = false;
      Serial.println("LED: camera error orange blink stopped");
      remoteDiagnostic("INFO", "camera recovered; error LED stopped");
    }
    vTaskDelay(pdMS_TO_TICKS(500));
  }
}
