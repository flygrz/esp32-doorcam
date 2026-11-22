#include "elecrow_aw9523.h"

ElecrowAw9523 boardIo;

bool ElecrowAw9523::begin() {
  if (!Adafruit_AW9523::begin(0x5A)) {
    return false;
  }

  pinMode(11, AW9523_LED_MODE);
  return true;
}

void ElecrowAw9523::setPower(bool enabled) {
  pinMode(8, OUTPUT);
  digitalWrite(8, enabled);
}

void ElecrowAw9523::setBacklight(uint8_t brightness) {
  analogWrite(11, brightness == 0 ? 0 : static_cast<uint16_t>(brightness * 2) + 55);
}
