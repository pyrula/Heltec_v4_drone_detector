#include "LinkFrame.h"

#include <string.h>

namespace unitlink {

static uint16_t checksumStep(uint16_t crc, uint8_t byte) {
  crc = (uint16_t)(crc ^ ((uint16_t)byte << 8));
  for (int bit = 0; bit < 8; bit++) {
    crc = (crc & 0x8000) != 0 ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
  }
  return crc;
}

uint16_t frameChecksum(const uint8_t* data, size_t len) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < len; i++) {
    crc = checksumStep(crc, data[i]);
  }
  return crc;
}

// Consistent Overhead Byte Stuffing, fed byte by byte: the result holds no zero byte.
// (No copy of the frame is made on the way: the callers run on small stacks.)
struct Stuffer {
  uint8_t* dest;
  size_t write;
  size_t code_at;
  uint8_t code;

  explicit Stuffer(uint8_t* destination) : dest(destination), write(1), code_at(0), code(1) { }

  void put(uint8_t byte) {
    if (byte == 0) {
      dest[code_at] = code;
      code = 1;
      code_at = write++;
    } else {
      dest[write++] = byte;
      code++;
      if (code == 0xFF) {
        dest[code_at] = code;
        code = 1;
        code_at = write++;
      }
    }
  }

  size_t finish() {
    dest[code_at] = code;
    return write;
  }
};

// The reverse, done in place (the result is never longer than what was read so far).
// False when the bytes are not a stuffed block.
static bool unstuffInPlace(uint8_t* data, size_t len, size_t& result_len) {
  size_t read = 0;
  size_t write = 0;
  while (read < len) {
    uint8_t code = data[read++];
    if (code == 0) {
      return false;
    }
    for (uint8_t i = 1; i < code; i++) {
      if (read >= len) {
        return false;
      }
      data[write++] = data[read++];
    }
    if (code != 0xFF && read < len) {
      data[write++] = 0;
    }
  }
  result_len = write;
  return true;
}

size_t encodeFrame(uint8_t type, uint8_t sequence, uint8_t session, const uint8_t* payload, size_t len,
                   uint8_t* dest, size_t dest_size) {
  if (len > MAX_PAYLOAD || dest_size < MAX_ENCODED_FRAME) {
    return 0;
  }
  dest[0] = 0;   // ends whatever was on the line before
  Stuffer stuffer(&dest[1]);
  uint16_t checksum = 0xFFFF;
  stuffer.put(type);
  checksum = checksumStep(checksum, type);
  stuffer.put(sequence);
  checksum = checksumStep(checksum, sequence);
  stuffer.put(session);
  checksum = checksumStep(checksum, session);
  for (size_t i = 0; i < len; i++) {
    stuffer.put(payload[i]);
    checksum = checksumStep(checksum, payload[i]);
  }
  stuffer.put((uint8_t)(checksum & 0xFF));
  stuffer.put((uint8_t)(checksum >> 8));
  size_t stuffed = stuffer.finish();
  dest[1 + stuffed] = 0;
  return stuffed + 2;
}

FrameDecoder::FrameDecoder() : _len(0), _too_long(false), _damaged(0) {
  memset(&_frame, 0, sizeof(_frame));
}

void FrameDecoder::reset() {
  _len = 0;
  _too_long = false;
}

bool FrameDecoder::feed(uint8_t byte) {
  if (byte != 0) {
    if (_len < sizeof(_buffer)) {
      _buffer[_len++] = byte;
    } else {
      _too_long = true;   // not a frame of ours: wait for the next zero byte
    }
    return false;
  }
  bool whole = finish();
  _len = 0;
  _too_long = false;
  return whole;
}

// A zero byte arrived: is what was collected before it an intact frame?
bool FrameDecoder::finish() {
  if (_len == 0) {
    return false;   // two zero bytes in a row: the gap between frames
  }
  if (_too_long) {
    _damaged++;
    return false;
  }
  size_t raw_len = 0;
  if (!unstuffInPlace(_buffer, _len, raw_len) || raw_len < FRAME_HEADER_SIZE + FRAME_CHECKSUM_SIZE ||
      raw_len > MAX_RAW_FRAME) {
    _damaged++;
    return false;
  }
  const uint8_t* raw = _buffer;
  size_t checked = raw_len - FRAME_CHECKSUM_SIZE;
  uint16_t stated = (uint16_t)(raw[checked] | ((uint16_t)raw[checked + 1] << 8));
  if (stated != frameChecksum(raw, checked)) {
    _damaged++;
    return false;
  }
  _frame.type = raw[0];
  _frame.sequence = raw[1];
  _frame.session = raw[2];
  _frame.len = (uint16_t)(checked - FRAME_HEADER_SIZE);
  if (_frame.len > 0) {
    memcpy(_frame.payload, &raw[FRAME_HEADER_SIZE], _frame.len);
  }
  return true;
}

}  // namespace unitlink
