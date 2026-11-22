#pragma once

#include <Arduino.h>
#include <FS.h>

class MjpegAviWriter {
 public:
  static constexpr size_t kMaxFrames = 36000;

  bool begin(const char *path, uint16_t width, uint16_t height,
             uint16_t framesPerSecond);
  bool writeFrame(const uint8_t *data, size_t size);
  bool finish();
  bool isOpen() const;
  const char *path() const;
  uint32_t frameCount() const;

 private:
  struct IndexEntry {
    uint32_t offset;
    uint32_t size;
  };

  bool writeHeader();
  void patchU32(size_t position, uint32_t value);
  static void writeFourCC(File &file, const char *fourcc);
  static void writeU16(File &file, uint16_t value);
  static void writeU32(File &file, uint32_t value);
  static void writeZeros(File &file, size_t count);

  File file_;
  bool open_ = false;
  char path_[64] = {};
  uint16_t width_ = 0;
  uint16_t height_ = 0;
  uint16_t framesPerSecond_ = 0;
  uint32_t frameCount_ = 0;
  uint32_t moviStart_ = 0;
  uint32_t moviDataStart_ = 0;
  uint32_t moviSizeOffset_ = 0;
  IndexEntry *index_ = nullptr;
};
