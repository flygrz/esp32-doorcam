#pragma once

#include <Adafruit_AW9523.h>

class ElecrowAw9523 : public Adafruit_AW9523 {
 public:
  bool begin();
  void setPower(bool enabled);
  void setBacklight(uint8_t brightness);
  void setRgb(uint32_t rgb);
};

extern ElecrowAw9523 boardIo;
