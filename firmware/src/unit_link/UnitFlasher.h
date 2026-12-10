#pragma once

#include <stddef.h>
#include <stdint.h>

#include "LinkNodes.h"

// Writing the detector unit's program into the unit, from the Heltec.
//
// The unit's chip (ESP32-C5) has a bootloader in its ROM that takes a program over its first
// serial port. It runs when the chip is restarted with its BOOT pin held low, also in a chip
// that holds no program at all. The Heltec has three more wires for this (to the unit's
// serial port and to its BOOT pin) and carries the unit's program as an "image": the pieces
// to write, each compressed, with a digest of each (scripts/unit_image.py makes it).
//
// UnitFlasher speaks the bootloader's protocol: restart into the bootloader, synchronise,
// raise the speed, and for every piece: erase and announce, the compressed data in blocks of
// 1 kB, then the digest the chip computes of what it holds, compared with the image's. It
// does a little on every pass of the main loop and never waits.
// No hardware dependencies.

namespace unitlink {

/* --------------------------------------- the image --------------------------------------- */

// header (16 bytes):  "DUI1", number of pieces (1), reserved (3), build of the program (8)
// per piece (28):     address in the unit's flash, size, compressed size (4 bytes each, low
//                     byte first), MD5 digest of the piece (16)
// then the compressed data (zlib) of all pieces, one after the other.
const size_t IMAGE_HEADER_SIZE = 16;
const size_t IMAGE_PIECE_SIZE = 28;
const int IMAGE_MAX_PIECES = 8;
const size_t IMAGE_DIGEST_SIZE = 16;

struct ImagePiece {
  uint32_t address;
  uint32_t size;
  uint32_t packed_size;
  const uint8_t* digest;   // IMAGE_DIGEST_SIZE bytes
  const uint8_t* packed;
};

class UnitImage {
public:
  // 'data' must stay where it is. Wrong or cut data gives an image that is not valid().
  UnitImage(const uint8_t* data, size_t size);

  bool valid() const { return _valid; }
  const uint8_t* build() const { return _build; }   // BUILD_ID_SIZE bytes
  int pieces() const { return _pieces; }
  ImagePiece piece(int index) const;
  uint32_t packedTotal() const { return _packed_total; }

private:
  const uint8_t* _data;
  bool _valid;
  int _pieces;
  uint8_t _build[BUILD_ID_SIZE];
  uint32_t _data_offsets[IMAGE_MAX_PIECES];
  uint32_t _packed_total;
};

/* ------------------------------------ the wires to use ------------------------------------ */

// The serial line to the unit's bootloader and the two pins. Implemented by the firmware glue.
class BootPort {
public:
  virtual ~BootPort() { }
  virtual void open(uint32_t speed) = 0;       // the line is taken for the bootloader
  virtual void setSpeed(uint32_t speed) = 0;
  virtual void close() = 0;                    // ... and given back
  // All of it or nothing: false when the driver has no room for it right now.
  virtual bool write(const uint8_t* data, size_t len) = 0;
  virtual int read() = 0;                      // -1: nothing there
  virtual void holdBoot(bool low) = 0;         // the unit's BOOT pin: pulled low, or let go of
  virtual void holdReset(bool low) = 0;        // the unit's enable pin: pulled low, or let go of
};

const uint32_t BOOT_SPEED = 115200;        // what the bootloader starts with
const uint32_t BOOT_FAST_SPEED = 921600;   // tried on the wired boards (1 kOhm in each line) up to 2000000
const size_t BOOT_BLOCK_SIZE = 1024;       // what the bootloader in ROM takes at a time
// One block with its headers, every byte doubled by the framing, two frame marks.
const size_t BOOT_FRAME_SIZE = 2 * (8 + 16 + BOOT_BLOCK_SIZE) + 2;

class UnitFlasher : public UnitProgrammer {
public:
  // 'frame': room for one frame, at least BOOT_FRAME_SIZE bytes.
  UnitFlasher(BootPort& port, const UnitImage& image, uint8_t* frame, size_t frame_size);

  const uint8_t* build() const override { return _image.build(); }
  bool start(uint32_t now_millis, int attempt) override;
  ProgramStep loop(uint32_t now_millis) override;
  uint8_t percent() const override;
  const char* failure() const override { return _failure; }

private:
  enum Stage : uint8_t {
    STAGE_IDLE = 0,
    STAGE_RESET_LOW,      // BOOT and the enable pin held low
    STAGE_BOOT_WAIT,      // the bootloader starts and says its greeting
    STAGE_SYNC,
    STAGE_SYNC_REST,      // the bootloader answers a sync several times: let them pass
    STAGE_SPEED,
    STAGE_SPEED_REST,
    STAGE_ATTACH,         // the bootloader takes hold of the flash chip
    STAGE_PARAMETERS,
    STAGE_BEGIN,          // a piece is announced; the bootloader erases its place
    STAGE_DATA,
    STAGE_DIGEST,
    STAGE_RESTART_LOW,    // the unit is restarted into whatever it now holds
  };

  void beginFrame(uint8_t operation, uint16_t data_len, uint32_t checksum);
  void put(uint8_t value);
  void put32(uint32_t value);
  void endFrame(uint32_t now_millis, uint32_t timeout_millis);
  bool sendPending();
  bool takeAnswer();
  void enter(Stage stage, uint32_t now_millis);
  void command(uint32_t now_millis);
  void answered(uint32_t now_millis);
  void fail(uint32_t now_millis, ProgramStep result, const char* what, int code = -1);
  void leave(uint32_t now_millis, ProgramStep result);

  BootPort& _port;
  const UnitImage& _image;
  uint8_t* _frame;
  size_t _frame_size;

  Stage _stage;
  ProgramStep _step;       // what loop() says while at work
  ProgramStep _result;     // what it says once the unit has been restarted
  uint32_t _stage_at;
  bool _fast;
  uint32_t _speed;

  size_t _frame_len;       // the frame being built, or waiting to be written
  bool _frame_waiting;     // built, not written yet
  bool _awaiting;          // written; its answer is waited for
  uint8_t _operation;
  uint32_t _deadline_millis;
  uint32_t _sent_at;
  int _tries;

  uint8_t _answer[64];
  size_t _answer_len;
  bool _answer_inside;
  bool _answer_escaped;

  int _piece;
  uint32_t _piece_sent;    // of the compressed data of the piece
  uint32_t _block_len;     // of the block that is on its way
  uint32_t _sequence;
  uint32_t _sent_total;
  char _failure[56];
};

}  // namespace unitlink
