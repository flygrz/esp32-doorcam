#pragma once

#define LGFX_USE_V1
#include <LovyanGFX.hpp>

class BoardDisplay : public lgfx::LGFX_Device {
 public:
  BoardDisplay();

 private:
  lgfx::Panel_ST7789 panel_;
  lgfx::Bus_SPI bus_;
  lgfx::Touch_CST816S touch_;
};

extern BoardDisplay display;
