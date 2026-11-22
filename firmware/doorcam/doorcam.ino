#include <Arduino.h>

#if __has_include("app_config.h")
#include "app_config.h"
#endif

void setup() {
  Serial.begin(115200);
  Serial.println("ESP32 doorcam scaffold");
  Serial.println("See docs/PLAN.md for the staged implementation plan.");
}

void loop() {
  delay(1000);
}

