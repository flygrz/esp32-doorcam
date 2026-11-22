#include <Arduino.h>
#include <Wire.h>

#include "board_display.h"
#include "elecrow_aw9523.h"

#if __has_include("app_config.h")
#include "app_config.h"
#endif

void setup() {
  Serial.begin(115200);
  Serial.println();
  Serial.println("ESP32-S3 Elecrow doorcam hardware smoke test");

  Wire.begin(16, 15, 100000U);
  delay(200);

  if (!boardIo.begin()) {
    Serial.println("ERROR: AW9523 I/O expander not found at 0x5A");
  } else {
    Serial.println("AW9523 initialized");
    boardIo.setPower(true);
    delay(100);
    boardIo.setBacklight(100);
  }

  display.init();
  display.initDMA();
  display.startWrite();
  display.setColorDepth(16);
  display.fillScreen(TFT_NAVY);
  display.setTextDatum(MC_DATUM);
  display.setTextColor(TFT_WHITE, TFT_NAVY);
  display.setTextSize(2);
  display.drawString("DOORCAM", 120, 95);
  display.setTextSize(1);
  display.drawString("Elecrow ESP32-S3R8", 120, 130);
  display.drawString("Touch to test", 120, 155);
  Serial.println("Display initialized");
}

void loop() {
  uint16_t x;
  uint16_t y;
  if (display.getTouch(&x, &y)) {
    Serial.printf("Touch: x=%u y=%u\n", x, y);
    display.fillCircle(x, y, 8, TFT_GREEN);
    delay(150);
  }
  delay(10);
}

