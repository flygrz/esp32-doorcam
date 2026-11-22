#include "board_display.h"

BoardDisplay display;

BoardDisplay::BoardDisplay() {
  {
    auto cfg = bus_.config();
    cfg.spi_host = SPI3_HOST;
    cfg.spi_mode = 0;
    cfg.freq_write = 60000000;
    cfg.freq_read = 16000000;
    cfg.spi_3wire = true;
    cfg.use_lock = true;
    cfg.dma_channel = SPI_DMA_CH_AUTO;
    cfg.pin_sclk = 14;
    cfg.pin_mosi = 13;
    cfg.pin_miso = -1;
    cfg.pin_dc = 9;
    bus_.config(cfg);
    panel_.setBus(&bus_);
  }

  {
    auto cfg = panel_.config();
    cfg.pin_cs = 10;
    cfg.pin_rst = -1;
    cfg.pin_busy = -1;
    cfg.memory_width = 240;
    cfg.memory_height = 284;
    cfg.panel_width = 240;
    cfg.panel_height = 284;
    cfg.offset_x = 0;
    cfg.offset_y = 0;
    cfg.offset_rotation = 0;
    cfg.dummy_read_pixel = 16;
    cfg.dummy_read_bits = 1;
    cfg.readable = true;
    cfg.invert = true;
    cfg.rgb_order = false;
    cfg.dlen_16bit = false;
    cfg.bus_shared = true;
    panel_.config(cfg);
  }

  {
    auto cfg = touch_.config();
    cfg.x_min = 0;
    cfg.x_max = 239;
    cfg.y_min = 0;
    cfg.y_max = 283;
    cfg.pin_int = 11;
    cfg.bus_shared = false;
    cfg.offset_rotation = 2;
    cfg.i2c_port = 0;
    cfg.i2c_addr = 0x15;
    cfg.pin_sda = 16;
    cfg.pin_scl = 15;
    cfg.freq = 400000;
    touch_.config(cfg);
    panel_.setTouch(&touch_);
  }

  setPanel(&panel_);
}
