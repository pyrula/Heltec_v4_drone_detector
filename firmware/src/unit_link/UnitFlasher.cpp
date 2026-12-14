#include "UnitFlasher.h"

#include <stdio.h>
#include <string.h>

namespace unitlink {

static uint32_t read32(const uint8_t* bytes) {
  return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

/* --------------------------------------- the image --------------------------------------- */

UnitImage::UnitImage(const uint8_t* data, size_t size) : _data(data), _valid(false), _pieces(0), _packed_total(0) {
  memset(_build, 0, sizeof(_build));
  memset(_data_offsets, 0, sizeof(_data_offsets));
  if (data == NULL || size < IMAGE_HEADER_SIZE || memcmp(data, "DUI1", 4) != 0) {
    return;
  }
  int count = data[4];
  if (count < 1 || count > IMAGE_MAX_PIECES) {
    return;
  }
  uint64_t offset = IMAGE_HEADER_SIZE + (uint64_t)count * IMAGE_PIECE_SIZE;
  if (size < offset) {
    return;
  }
  uint32_t total = 0;
  for (int i = 0; i < count; i++) {
    const uint8_t* entry = data + IMAGE_HEADER_SIZE + (size_t)i * IMAGE_PIECE_SIZE;
    uint32_t piece_size = read32(entry + 4);
    uint32_t packed_size = read32(entry + 8);
    if (piece_size == 0 || packed_size == 0 || offset + packed_size > size) {
      return;
    }
    _data_offsets[i] = (uint32_t)offset;
    offset += packed_size;
    total += packed_size;
  }
  memcpy(_build, data + 8, BUILD_ID_SIZE);
  _pieces = count;
  _packed_total = total;
  _valid = true;
}

ImagePiece UnitImage::piece(int index) const {
  ImagePiece piece = { 0, 0, 0, NULL, NULL };
  if (!_valid || index < 0 || index >= _pieces) {
    return piece;
  }
  const uint8_t* entry = _data + IMAGE_HEADER_SIZE + (size_t)index * IMAGE_PIECE_SIZE;
  piece.address = read32(entry);
  piece.size = read32(entry + 4);
  piece.packed_size = read32(entry + 8);
  piece.digest = entry + 12;
  piece.packed = _data + _data_offsets[index];
  return piece;
}

/* ------------------------------- the bootloader's protocol ------------------------------- */

// A frame begins and ends with FRAME_MARK; inside, that byte and FRAME_ESCAPE are written as
// two bytes. A command: 0, operation, length of its data (2 bytes), checksum (4), data. The
// answer: 1, operation, length (2), a value (4), data; the data ends with four bytes of which
// the first is 0 for success and the second says what went wrong otherwise.
static const uint8_t FRAME_MARK = 0xC0;
static const uint8_t FRAME_ESCAPE = 0xDB;
static const uint8_t ESCAPED_MARK = 0xDC;
static const uint8_t ESCAPED_ESCAPE = 0xDD;

static const uint8_t OP_SYNC = 0x08;
static const uint8_t OP_FLASH_PARAMETERS = 0x0B;
static const uint8_t OP_FLASH_ATTACH = 0x0D;
static const uint8_t OP_SPEED = 0x0F;
static const uint8_t OP_PACKED_BEGIN = 0x10;
static const uint8_t OP_PACKED_DATA = 0x11;
static const uint8_t OP_DIGEST = 0x13;

static const size_t ANSWER_HEAD_SIZE = 8;
static const size_t ANSWER_STATUS_SIZE = 4;
static const uint8_t CHECKSUM_SEED = 0xEF;

static const uint32_t RESET_LOW_MILLIS = 100;
static const uint32_t BOOT_WAIT_MILLIS = 200;    // the bootloader's greeting is 122 bytes at 115200 b/s
static const uint32_t REST_MILLIS = 100;
static const uint32_t SYNC_MILLIS = 150;
static const int SYNC_TRIES = 8;
static const uint32_t SHORT_ANSWER_MILLIS = 3000;
static const uint32_t BLOCK_MILLIS = 15000;      // one block can unpack into many kilobytes to write
// Erasing is done before the first block is taken, computing the digest reads everything back.
static const uint32_t ERASE_MILLIS_PER_MB = 30000;
static const uint32_t DIGEST_MILLIS_PER_MB = 8000;
static const uint32_t LONG_ANSWER_MILLIS = 15000;

// What the bootloader is told of the flash chip: enough to reach every piece of the image.
static const uint32_t FLASH_SIZE_TOLD = 4 * 1024 * 1024;

UnitFlasher::UnitFlasher(BootPort& port, const UnitImage& image, uint8_t* frame, size_t frame_size)
    : _port(port), _image(image), _frame(frame), _frame_size(frame_size), _stage(STAGE_IDLE), _step(PROGRAM_IDLE),
      _result(PROGRAM_IDLE), _stage_at(0), _fast(false), _speed(BOOT_SPEED), _frame_len(0), _frame_waiting(false),
      _awaiting(false), _operation(0), _deadline_millis(0), _sent_at(0), _tries(0), _answer_len(0),
      _answer_inside(false), _answer_escaped(false), _piece(0), _piece_sent(0), _block_len(0), _sequence(0),
      _sent_total(0) {
  _failure[0] = 0;
  memset(_answer, 0, sizeof(_answer));
}

bool UnitFlasher::start(uint32_t now_millis, int attempt) {
  if (_stage != STAGE_IDLE) {
    return false;
  }
  _failure[0] = 0;
  if (!_image.valid()) {
    snprintf(_failure, sizeof(_failure), "no program to write");
    return false;
  }
  if (_frame == NULL || _frame_size < BOOT_FRAME_SIZE) {
    snprintf(_failure, sizeof(_failure), "no memory");
    return false;
  }
  _fast = attempt < 3;   // the last try stays at the speed the bootloader starts with
  _speed = BOOT_SPEED;
  _piece = 0;
  _piece_sent = 0;
  _sequence = 0;
  _sent_total = 0;
  _tries = 0;
  _answer_len = 0;
  _answer_inside = false;
  _answer_escaped = false;
  _step = PROGRAM_CALLING;
  _result = PROGRAM_IDLE;
  _port.open(BOOT_SPEED);
  _port.holdBoot(true);
  _port.holdReset(true);
  enter(STAGE_RESET_LOW, now_millis);
  return true;
}

uint8_t UnitFlasher::percent() const {
  uint32_t total = _image.packedTotal();
  return total == 0 ? 0 : (uint8_t)((uint64_t)_sent_total * 100 / total);
}

void UnitFlasher::enter(Stage stage, uint32_t now_millis) {
  _stage = stage;
  _stage_at = now_millis;
  _frame_waiting = false;
  _awaiting = false;
}

// The unit is restarted, with its BOOT pin let go of: into the program it now holds.
void UnitFlasher::leave(uint32_t now_millis, ProgramStep result) {
  _result = result;
  _port.holdBoot(false);
  _port.holdReset(true);
  enter(STAGE_RESTART_LOW, now_millis);
}

void UnitFlasher::fail(uint32_t now_millis, ProgramStep result, const char* what, int code) {
  if (code >= 0) {
    snprintf(_failure, sizeof(_failure), "%s (%d)", what, code);
  } else {
    snprintf(_failure, sizeof(_failure), "%s", what);
  }
  leave(now_millis, result);
}

/* ----------------------------------------- frames ----------------------------------------- */

void UnitFlasher::put(uint8_t value) {
  if (_frame_len + 2 > _frame_size) {
    return;   // cannot happen with a buffer of BOOT_FRAME_SIZE
  }
  if (value == FRAME_MARK) {
    _frame[_frame_len++] = FRAME_ESCAPE;
    _frame[_frame_len++] = ESCAPED_MARK;
  } else if (value == FRAME_ESCAPE) {
    _frame[_frame_len++] = FRAME_ESCAPE;
    _frame[_frame_len++] = ESCAPED_ESCAPE;
  } else {
    _frame[_frame_len++] = value;
  }
}

void UnitFlasher::put32(uint32_t value) {
  put((uint8_t)value);
  put((uint8_t)(value >> 8));
  put((uint8_t)(value >> 16));
  put((uint8_t)(value >> 24));
}

void UnitFlasher::beginFrame(uint8_t operation, uint16_t data_len, uint32_t checksum) {
  _operation = operation;
  _frame_len = 0;
  _frame[_frame_len++] = FRAME_MARK;
  put(0x00);
  put(operation);
  put((uint8_t)data_len);
  put((uint8_t)(data_len >> 8));
  put32(checksum);
}

void UnitFlasher::endFrame(uint32_t now_millis, uint32_t timeout_millis) {
  if (_frame_len < _frame_size) {
    _frame[_frame_len++] = FRAME_MARK;
  }
  _deadline_millis = timeout_millis;
  _frame_waiting = true;
  _awaiting = false;
  _sent_at = now_millis;
  sendPending();
}

bool UnitFlasher::sendPending() {
  if (!_port.write(_frame, _frame_len)) {
    return false;   // the driver is still busy with the frame before: on a later pass
  }
  _frame_waiting = false;
  _awaiting = true;
  return true;
}

// Reads what has arrived. True: the answer to the command that is waited for is in _answer.
bool UnitFlasher::takeAnswer() {
  for (int c = _port.read(); c >= 0; c = _port.read()) {
    uint8_t value = (uint8_t)c;
    if (value == FRAME_MARK) {
      bool complete = _answer_inside && _answer_len > 0;
      size_t len = _answer_len;
      _answer_inside = true;   // this mark may as well begin the next frame
      _answer_escaped = false;
      _answer_len = 0;
      if (complete) {
        _answer_inside = false;
        if (len >= ANSWER_HEAD_SIZE && _answer[0] == 0x01 && _answer[1] == _operation) {
          _answer_len = len;
          return true;
        }
      }
      continue;
    }
    if (!_answer_inside) {
      continue;   // the bootloader's greeting and other text between the frames
    }
    if (_answer_escaped) {
      value = value == ESCAPED_MARK ? FRAME_MARK : FRAME_ESCAPE;
      _answer_escaped = false;
    } else if (value == FRAME_ESCAPE) {
      _answer_escaped = true;
      continue;
    }
    if (_answer_len < sizeof(_answer)) {
      _answer[_answer_len++] = value;
    }
  }
  return false;
}

/* ----------------------------------------- stages ----------------------------------------- */

// Sends the command of the stage.
void UnitFlasher::command(uint32_t now_millis) {
  ImagePiece piece = _image.piece(_piece);
  switch (_stage) {
    case STAGE_SYNC:
      beginFrame(OP_SYNC, 36, 0);
      put(0x07);
      put(0x07);
      put(0x12);
      put(0x20);
      for (int i = 0; i < 32; i++) {
        put(0x55);
      }
      endFrame(now_millis, SYNC_MILLIS);
      break;
    case STAGE_SPEED:
      beginFrame(OP_SPEED, 8, 0);
      put32(BOOT_FAST_SPEED);
      put32(0);
      endFrame(now_millis, SHORT_ANSWER_MILLIS);
      break;
    case STAGE_ATTACH:
      beginFrame(OP_FLASH_ATTACH, 8, 0);
      put32(0);
      put32(0);
      endFrame(now_millis, SHORT_ANSWER_MILLIS);
      break;
    case STAGE_PARAMETERS:
      beginFrame(OP_FLASH_PARAMETERS, 24, 0);
      put32(0);
      put32(FLASH_SIZE_TOLD);
      put32(64 * 1024);   // erase block
      put32(4 * 1024);    // sector
      put32(256);         // page
      put32(0xFFFF);
      endFrame(now_millis, SHORT_ANSWER_MILLIS);
      break;
    case STAGE_BEGIN: {
      // (the bootloader in ROM wants the size it has to erase in whole blocks)
      uint32_t blocks = (uint32_t)((piece.packed_size + BOOT_BLOCK_SIZE - 1) / BOOT_BLOCK_SIZE);
      uint32_t to_erase = (uint32_t)((piece.size + BOOT_BLOCK_SIZE - 1) / BOOT_BLOCK_SIZE * BOOT_BLOCK_SIZE);
      beginFrame(OP_PACKED_BEGIN, 20, 0);
      put32(to_erase);
      put32(blocks);
      put32((uint32_t)BOOT_BLOCK_SIZE);
      put32(piece.address);
      put32(0);   // not encrypted
      endFrame(now_millis, LONG_ANSWER_MILLIS + (uint32_t)((uint64_t)piece.size * ERASE_MILLIS_PER_MB / 1048576));
      break;
    }
    case STAGE_DATA: {
      uint32_t left = piece.packed_size - _piece_sent;
      _block_len = left < BOOT_BLOCK_SIZE ? left : (uint32_t)BOOT_BLOCK_SIZE;
      const uint8_t* block = piece.packed + _piece_sent;
      uint8_t checksum = CHECKSUM_SEED;
      for (uint32_t i = 0; i < _block_len; i++) {
        checksum ^= block[i];
      }
      beginFrame(OP_PACKED_DATA, (uint16_t)(16 + _block_len), checksum);
      put32(_block_len);
      put32(_sequence);
      put32(0);
      put32(0);
      for (uint32_t i = 0; i < _block_len; i++) {
        put(block[i]);
      }
      endFrame(now_millis, BLOCK_MILLIS);
      break;
    }
    case STAGE_DIGEST:
      beginFrame(OP_DIGEST, 16, 0);
      put32(piece.address);
      put32(piece.size);
      put32(0);
      put32(0);
      endFrame(now_millis, LONG_ANSWER_MILLIS + (uint32_t)((uint64_t)piece.size * DIGEST_MILLIS_PER_MB / 1048576));
      break;
    default:
      break;
  }
}

static int hexValue(uint8_t c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

// The answer to the command of the stage has arrived.
void UnitFlasher::answered(uint32_t now_millis) {
  _awaiting = false;
  if (_stage == STAGE_SYNC) {   // any answer to it will do: the bootloader is there
    _step = PROGRAM_WRITING;
    enter(STAGE_SYNC_REST, now_millis);
    return;
  }
  size_t data_len = (size_t)_answer[2] | ((size_t)_answer[3] << 8);
  const uint8_t* data = &_answer[ANSWER_HEAD_SIZE];
  if (data_len < ANSWER_STATUS_SIZE || ANSWER_HEAD_SIZE + data_len > _answer_len) {
    fail(now_millis, PROGRAM_FAILED, "broken answer from the unit", _operation);
    return;
  }
  const uint8_t* status = data + data_len - ANSWER_STATUS_SIZE;
  if (status[0] != 0) {
    char what[40];
    snprintf(what, sizeof(what), "the unit refused step %02X", (unsigned)_operation);
    fail(now_millis, PROGRAM_FAILED, what, status[1]);
    return;
  }

  ImagePiece piece = _image.piece(_piece);
  switch (_stage) {
    case STAGE_SPEED:
      _port.setSpeed(BOOT_FAST_SPEED);
      _speed = BOOT_FAST_SPEED;
      enter(STAGE_SPEED_REST, now_millis);
      break;
    case STAGE_ATTACH:
      enter(STAGE_PARAMETERS, now_millis);
      break;
    case STAGE_PARAMETERS:
      _piece = 0;
      enter(STAGE_BEGIN, now_millis);
      break;
    case STAGE_BEGIN:
      _piece_sent = 0;
      _sequence = 0;
      enter(STAGE_DATA, now_millis);
      break;
    case STAGE_DATA:
      _piece_sent += _block_len;
      _sent_total += _block_len;
      _sequence++;
      enter(_piece_sent >= piece.packed_size ? STAGE_DIGEST : STAGE_DATA, now_millis);
      break;
    case STAGE_DIGEST: {
      // the bootloader in ROM says the digest as 32 characters
      bool same = data_len == 2 * IMAGE_DIGEST_SIZE + ANSWER_STATUS_SIZE;
      for (size_t i = 0; same && i < IMAGE_DIGEST_SIZE; i++) {
        int high = hexValue(data[2 * i]);
        int low = hexValue(data[2 * i + 1]);
        same = high >= 0 && low >= 0 && (uint8_t)(high * 16 + low) == piece.digest[i];
      }
      if (!same) {
        fail(now_millis, PROGRAM_FAILED, "what was written differs, piece", _piece + 1);
        break;
      }
      _piece++;
      if (_piece < _image.pieces()) {
        enter(STAGE_BEGIN, now_millis);
      } else {
        leave(now_millis, PROGRAM_DONE);
      }
      break;
    }
    default:
      break;
  }
}

ProgramStep UnitFlasher::loop(uint32_t now_millis) {
  switch (_stage) {
    case STAGE_IDLE:
      return _result;
    case STAGE_RESET_LOW:
      if (now_millis - _stage_at >= RESET_LOW_MILLIS) {
        _port.holdReset(false);
        enter(STAGE_BOOT_WAIT, now_millis);
      }
      return _step;
    case STAGE_BOOT_WAIT:
    case STAGE_SYNC_REST:
    case STAGE_SPEED_REST:
      while (_port.read() >= 0) {
      }
      if (now_millis - _stage_at >= (_stage == STAGE_BOOT_WAIT ? BOOT_WAIT_MILLIS : REST_MILLIS)) {
        _answer_inside = false;
        _answer_len = 0;
        if (_stage == STAGE_BOOT_WAIT) {
          _tries = 0;
          enter(STAGE_SYNC, now_millis);
        } else if (_stage == STAGE_SYNC_REST && _fast) {
          enter(STAGE_SPEED, now_millis);
        } else {
          enter(STAGE_ATTACH, now_millis);
        }
      }
      return _step;
    case STAGE_RESTART_LOW:
      if (now_millis - _stage_at >= RESET_LOW_MILLIS) {
        _port.holdReset(false);
        _port.close();
        _stage = STAGE_IDLE;
        return _result;
      }
      return _step;
    default:
      break;
  }

  // a stage that sends a command and waits for its answer
  if (_frame_waiting) {
    if (!sendPending()) {
      return _step;
    }
    _sent_at = now_millis;
  }
  if (!_awaiting) {
    command(now_millis);
    return _step;
  }
  // (what has arrived is looked at before the clock: a pause of this board's own main loop
  // must not pass for the unit's silence)
  if (takeAnswer()) {
    answered(now_millis);
    return _stage == STAGE_IDLE ? _result : _step;
  }
  if (now_millis - _sent_at >= _deadline_millis) {
    if (_stage == STAGE_SYNC) {
      _tries++;
      if (_tries < SYNC_TRIES) {
        command(now_millis);
      } else {
        fail(now_millis, PROGRAM_NO_ANSWER, "no bootloader answered");
      }
    } else {
      char what[40];
      snprintf(what, sizeof(what), "no answer to step %02X", (unsigned)_operation);
      fail(now_millis, PROGRAM_FAILED, what, _stage == STAGE_DATA ? (int)_sequence : -1);
    }
  }
  return _step;
}

}  // namespace unitlink
