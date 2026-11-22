#include "mjpeg_avi_writer.h"

#include <SD.h>
#include <esp_heap_caps.h>

namespace {

constexpr uint32_t kRiffSizeOffset = 4;
constexpr uint32_t kAvihLengthOffset = 48;
constexpr uint32_t kStrhLengthOffset = 140;
constexpr uint32_t kStrfImageSizeOffset = 192;

}  // namespace

void MjpegAviWriter::writeFourCC(File &file, const char *fourcc) {
  file.write(reinterpret_cast<const uint8_t *>(fourcc), 4);
}

void MjpegAviWriter::writeU16(File &file, uint16_t value) {
  file.write(reinterpret_cast<const uint8_t *>(&value), sizeof(value));
}

void MjpegAviWriter::writeU32(File &file, uint32_t value) {
  file.write(reinterpret_cast<const uint8_t *>(&value), sizeof(value));
}

void MjpegAviWriter::writeZeros(File &file, size_t count) {
  uint8_t zero = 0;
  for (size_t i = 0; i < count; ++i) {
    file.write(&zero, 1);
  }
}

bool MjpegAviWriter::begin(const char *path, uint16_t width, uint16_t height,
                           uint16_t framesPerSecond) {
  if (isOpen()) {
    finish();
  }

  strncpy(path_, path, sizeof(path_) - 1);
  width_ = width;
  height_ = height;
  framesPerSecond_ = framesPerSecond;
  frameCount_ = 0;
  file_ = SD.open(path_, FILE_WRITE);
  if (!file_) {
    return false;
  }
  open_ = true;

  index_ = static_cast<IndexEntry *>(
      heap_caps_malloc(kMaxFrames * sizeof(IndexEntry), MALLOC_CAP_SPIRAM));
  if (index_ == nullptr) {
    file_.close();
    return false;
  }

  return writeHeader();
}

bool MjpegAviWriter::writeHeader() {
  writeFourCC(file_, "RIFF");
  writeU32(file_, 0);
  writeFourCC(file_, "AVI ");

  writeFourCC(file_, "LIST");
  writeU32(file_, 192);
  writeFourCC(file_, "hdrl");
  writeFourCC(file_, "avih");
  writeU32(file_, 56);
  writeU32(file_, 1000000UL / framesPerSecond_);
  writeU32(file_, 0);
  writeU32(file_, 0);
  writeU32(file_, 0x110);
  writeU32(file_, 0);
  writeU32(file_, 0);
  writeU32(file_, 1);
  writeU32(file_, 0);
  writeU32(file_, width_);
  writeU32(file_, height_);
  writeZeros(file_, 16);

  writeFourCC(file_, "LIST");
  writeU32(file_, 116);
  writeFourCC(file_, "strl");
  writeFourCC(file_, "strh");
  writeU32(file_, 56);
  writeFourCC(file_, "vids");
  writeFourCC(file_, "MJPG");
  writeU32(file_, 0);
  writeU16(file_, 0);
  writeU16(file_, 0);
  writeU32(file_, 0);
  writeU32(file_, 1000000);
  writeU32(file_, framesPerSecond_);
  writeU32(file_, 0);
  writeU32(file_, 0);
  writeU32(file_, 0);
  writeU32(file_, 0);
  writeU32(file_, 0);
  writeU16(file_, 0);
  writeU16(file_, 0);
  writeU16(file_, 0);
  writeU16(file_, 0);

  writeFourCC(file_, "strf");
  writeU32(file_, 40);
  writeU32(file_, 40);
  writeU32(file_, width_);
  writeU32(file_, height_);
  writeU16(file_, 1);
  writeU16(file_, 24);
  writeFourCC(file_, "MJPG");
  writeU32(file_, width_ * height_ * 3);
  writeU32(file_, 0);
  writeU32(file_, 0);
  writeU32(file_, 0);
  writeU32(file_, 0);

  moviStart_ = file_.position();
  writeFourCC(file_, "LIST");
  moviSizeOffset_ = file_.position();
  writeU32(file_, 0);
  writeFourCC(file_, "movi");
  moviDataStart_ = file_.position();
  return file_;
}

bool MjpegAviWriter::writeFrame(const uint8_t *data, size_t size) {
  if (!isOpen() || data == nullptr || size == 0 || frameCount_ >= kMaxFrames) {
    return false;
  }

  const uint32_t offset = file_.position() - moviDataStart_;
  writeFourCC(file_, "00dc");
  writeU32(file_, size);
  if (file_.write(data, size) != size) {
    return false;
  }
  if (size & 1U) {
    const uint8_t zero = 0;
    file_.write(&zero, 1);
  }
  index_[frameCount_] = {offset, static_cast<uint32_t>(size)};
  ++frameCount_;
  return true;
}

void MjpegAviWriter::patchU32(size_t position, uint32_t value) {
  const size_t original = file_.position();
  file_.seek(position);
  writeU32(file_, value);
  file_.seek(original);
}

bool MjpegAviWriter::finish() {
  if (!isOpen()) {
    return false;
  }

  const uint32_t moviEnd = file_.position();
  writeFourCC(file_, "idx1");
  writeU32(file_, frameCount_ * 16);
  for (uint32_t i = 0; i < frameCount_; ++i) {
    writeFourCC(file_, "00dc");
    writeU32(file_, 0x10);
    writeU32(file_, index_[i].offset);
    writeU32(file_, index_[i].size);
  }

  const uint32_t riffEnd = file_.position();
  patchU32(kRiffSizeOffset, riffEnd - 8);
  patchU32(moviSizeOffset_, moviEnd - moviStart_ - 8);
  patchU32(kAvihLengthOffset, frameCount_);
  patchU32(kStrhLengthOffset, frameCount_);
  patchU32(kStrfImageSizeOffset, 0);
  file_.flush();
  file_.close();
  open_ = false;

  heap_caps_free(index_);
  index_ = nullptr;
  return frameCount_ > 0;
}

bool MjpegAviWriter::isOpen() const {
  return open_;
}

const char *MjpegAviWriter::path() const {
  return path_;
}

uint32_t MjpegAviWriter::frameCount() const {
  return frameCount_;
}
