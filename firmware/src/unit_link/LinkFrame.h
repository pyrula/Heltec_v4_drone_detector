#pragma once

#include <stddef.h>
#include <stdint.h>

// Frames on the serial line between the Heltec and the detector unit (ESP32-C5).
//
// A frame is: type, sequence number, session, content, checksum - stuffed so that it holds
// no zero byte (COBS), with a zero byte before and after it. Whatever happens on the line (noise,
// the boot messages of a chip, a frame cut short by a restart), the next zero byte starts
// anew: a damaged frame takes only itself along. Damage is found by the checksum.
// No hardware dependencies.

namespace unitlink {

const size_t MAX_PAYLOAD = 512;                          // content of one frame, bytes
const size_t FRAME_HEADER_SIZE = 3;                      // type, sequence number, session
const size_t FRAME_CHECKSUM_SIZE = 2;
const size_t MAX_RAW_FRAME = FRAME_HEADER_SIZE + MAX_PAYLOAD + FRAME_CHECKSUM_SIZE;
// stuffing adds one byte per 254, plus one; then the two zero bytes around the frame
const size_t MAX_ENCODED_FRAME = MAX_RAW_FRAME + MAX_RAW_FRAME / 254 + 1 + 2;

// CRC-16/CCITT-FALSE.
uint16_t frameChecksum(const uint8_t* data, size_t len);

// Builds the bytes to put on the line. Returns their number, 0 when the content is longer
// than MAX_PAYLOAD or 'dest' is too small (MAX_ENCODED_FRAME always suffices).
size_t encodeFrame(uint8_t type, uint8_t sequence, uint8_t session, const uint8_t* payload, size_t len,
                   uint8_t* dest, size_t dest_size);

struct Frame {
  uint8_t type;
  uint8_t sequence;
  uint8_t session;   // which session the sender is in: frames of an earlier one are told apart
  uint16_t len;
  uint8_t payload[MAX_PAYLOAD];
};

// Takes the bytes of the line one by one and hands out the frames that arrived whole.
class FrameDecoder {
public:
  FrameDecoder();

  // True when this byte completed an intact frame: it is in frame() until the next call
  // that returns true.
  bool feed(uint8_t byte);
  const Frame& frame() const { return _frame; }

  void reset();   // drops a frame that is under way

  uint32_t framesDamaged() const { return _damaged; }   // dropped: checksum, stuffing, length

private:
  bool finish();

  uint8_t _buffer[MAX_ENCODED_FRAME];
  size_t _len;
  bool _too_long;
  Frame _frame;
  uint32_t _damaged;
};

}  // namespace unitlink
