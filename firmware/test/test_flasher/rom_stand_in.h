#pragma once

// A stand-in for the bootloader in the ROM of the unit's chip, on the wires the Heltec uses
// to program it, with a flash chip behind it; and a maker of images as scripts/unit_image.py
// makes them. For the tests only.
//
// The stand-in understands the commands UnitFlasher sends, checks them the way the real one
// does (frame, checksum, order of the blocks) and can be told to misbehave.

#include <deque>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>

#include "../../src/unit_link/UnitFlasher.h"

namespace rom {

typedef std::vector<uint8_t> Bytes;

/* ------------------------------------------ MD5 ------------------------------------------ */

inline void md5(const uint8_t* data, size_t len, uint8_t digest[16]) {
  static const uint32_t SHIFTS[64] = { 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
                                       5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
                                       4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
                                       6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21 };
  static const uint32_t SINES[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
    0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
    0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
    0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
    0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
    0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391
  };
  Bytes message(data, data + len);
  message.push_back(0x80);
  while (message.size() % 64 != 56) {
    message.push_back(0);
  }
  uint64_t bits = (uint64_t)len * 8;
  for (int i = 0; i < 8; i++) {
    message.push_back((uint8_t)(bits >> (8 * i)));
  }
  uint32_t state[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 };
  for (size_t offset = 0; offset < message.size(); offset += 64) {
    uint32_t words[16];
    for (int i = 0; i < 16; i++) {
      const uint8_t* p = &message[offset + 4 * i];
      words[i] = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    }
    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];
    for (int i = 0; i < 64; i++) {
      uint32_t f;
      int g;
      if (i < 16) {
        f = (b & c) | (~b & d);
        g = i;
      } else if (i < 32) {
        f = (d & b) | (~d & c);
        g = (5 * i + 1) % 16;
      } else if (i < 48) {
        f = b ^ c ^ d;
        g = (3 * i + 5) % 16;
      } else {
        f = c ^ (b | ~d);
        g = (7 * i) % 16;
      }
      uint32_t sum = a + f + SINES[i] + words[g];
      a = d;
      d = c;
      c = b;
      b = b + ((sum << SHIFTS[i]) | (sum >> (32 - SHIFTS[i])));
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
  }
  for (int i = 0; i < 4; i++) {
    for (int k = 0; k < 4; k++) {
      digest[4 * i + k] = (uint8_t)(state[i] >> (8 * k));
    }
  }
}

/* ------------------------------ "compressed" data and images ------------------------------ */

// A zlib stream that stores the data as it is (the format allows that): the flasher does not
// look into the compressed data, and the stand-in only has to unpack what is made here.
inline Bytes pack(const Bytes& data) {
  Bytes packed = { 0x78, 0x01 };
  size_t offset = 0;
  do {
    size_t len = data.size() - offset < 1500 ? data.size() - offset : 1500;
    bool last = offset + len == data.size();
    packed.push_back(last ? 1 : 0);
    packed.push_back((uint8_t)len);
    packed.push_back((uint8_t)(len >> 8));
    packed.push_back((uint8_t)~len);
    packed.push_back((uint8_t)(~len >> 8));
    packed.insert(packed.end(), data.begin() + offset, data.begin() + offset + len);
    offset += len;
  } while (offset < data.size());
  for (int i = 0; i < 4; i++) {
    packed.push_back(0);   // (the check value at the end: not looked at here)
  }
  return packed;
}

inline bool unpack(const Bytes& packed, Bytes& data) {
  data.clear();
  size_t at = 2;
  while (at + 5 <= packed.size()) {
    bool last = packed[at] == 1;
    size_t len = (size_t)packed[at + 1] | ((size_t)packed[at + 2] << 8);
    at += 5;
    if (at + len > packed.size()) {
      return false;
    }
    data.insert(data.end(), packed.begin() + at, packed.begin() + at + len);
    at += len;
    if (last) {
      return true;
    }
  }
  return false;
}

struct Piece {
  uint32_t address;
  Bytes bytes;
};

inline void put32(Bytes& dest, uint32_t value) {
  for (int i = 0; i < 4; i++) {
    dest.push_back((uint8_t)(value >> (8 * i)));
  }
}

inline Bytes makeImage(const std::vector<Piece>& pieces, const uint8_t build[8]) {
  Bytes image = { 'D', 'U', 'I', '1', (uint8_t)pieces.size(), 0, 0, 0 };
  image.insert(image.end(), build, build + 8);
  std::vector<Bytes> packed;
  for (const Piece& piece : pieces) {
    packed.push_back(pack(piece.bytes));
    put32(image, piece.address);
    put32(image, (uint32_t)piece.bytes.size());
    put32(image, (uint32_t)packed.back().size());
    uint8_t digest[16];
    md5(piece.bytes.data(), piece.bytes.size(), digest);
    image.insert(image.end(), digest, digest + 16);
  }
  for (const Bytes& data : packed) {
    image.insert(image.end(), data.begin(), data.end());
  }
  return image;
}

/* ---------------------------------------- the chip ---------------------------------------- */

class Chip : public unitlink::BootPort {
public:
  Chip() : flash(2 * 1024 * 1024, 0xFF) { }

  // the wires, as the Heltec uses them
  void open(uint32_t speed) override {
    opened = true;
    host_speed = speed;
  }
  void setSpeed(uint32_t speed) override { host_speed = speed; }
  void close() override { opened = false; }

  bool write(const uint8_t* data, size_t len) override {
    if (busy_every > 0 && (write_calls++ % busy_every) != 0) {
      return false;
    }
    Bytes bytes(data, data + len);
    writes_taken++;
    if (damage_write == writes_taken && len > 20) {
      bytes[len / 2] ^= 0x10;
    }
    if (!in_bootloader || silent || host_speed != rom_speed) {
      return true;   // nobody hears it
    }
    if (clock != nullptr && *clock - started_at < deaf_millis) {
      return true;
    }
    for (uint8_t value : bytes) {
      take(value);
    }
    return true;
  }

  int read() override {
    if (to_host.empty()) {
      return -1;
    }
    int value = to_host.front();
    to_host.pop_front();
    return value;
  }

  void holdBoot(bool low) override { boot_low = low; }

  void holdReset(bool low) override {
    if (low) {
      in_bootloader = false;
      runs_program = false;
      to_host.clear();
    } else if (reset_low) {   // let go of: the chip starts
      resets++;
      in_bootloader = present && boot_low;
      runs_program = present && !boot_low;
      rom_speed = unitlink::BOOT_SPEED;
      silent = false;
      inside = false;
      started_at = clock != nullptr ? *clock : 0;
      if (in_bootloader) {
        const char* greeting = "ESP-ROM:esp32c5-eco3-20250704\r\nrst:0x1 (POWERON),boot:0x8 (DOWNLOAD(UART0/USB))\r\n"
                               "waiting for download\r\n";
        to_host.insert(to_host.end(), greeting, greeting + strlen(greeting));
      }
    }
    reset_low = low;
  }

  bool holds(uint32_t address, const Bytes& bytes) const {
    return address + bytes.size() <= flash.size() && memcmp(&flash[address], bytes.data(), bytes.size()) == 0;
  }

  // what the test sets
  bool present = true;             // a chip is there at all
  uint32_t deaf_millis = 0;        // after a start it does not hear for this long (needs 'clock')
  const uint32_t* clock = nullptr;
  int refuse_block = -1;           // the data block with this number (from 0, over all pieces) is refused
  int silent_from_block = -1;      // from this data block on nothing is answered any more
  long spoil_address = -1;         // the flash chip keeps another byte there than it was given
  int damage_write = -1;           // the frame with this number (from 1) changes on the wire
  int busy_every = 0;              // only every n-th write finds room in the serial driver

  // what the test looks at
  bool opened = false;
  bool boot_low = false;
  bool reset_low = false;
  bool in_bootloader = false;
  bool runs_program = false;
  int resets = 0;
  int digests_asked = 0;
  uint32_t fastest_speed = unitlink::BOOT_SPEED;
  Bytes flash;

private:
  static uint32_t get32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
  }

  // one byte from the Heltec
  void take(uint8_t value) {
    if (value == 0xC0) {
      if (inside && !frame.empty()) {
        handle();
        inside = false;
      } else {
        inside = true;
      }
      frame.clear();
      escaped = false;
      return;
    }
    if (!inside) {
      return;
    }
    if (escaped) {
      value = value == 0xDC ? 0xC0 : 0xDB;
      escaped = false;
    } else if (value == 0xDB) {
      escaped = true;
      return;
    }
    frame.push_back(value);
  }

  void answer(uint8_t operation, const Bytes& data, uint8_t status = 0, uint8_t error = 0) {
    Bytes body = { 0x01, operation, (uint8_t)(data.size() + 4), (uint8_t)((data.size() + 4) >> 8), 0, 0, 0, 0 };
    body.insert(body.end(), data.begin(), data.end());
    body.push_back(status);
    body.push_back(error);
    body.push_back(0);
    body.push_back(0);
    to_host.push_back(0xC0);
    for (uint8_t value : body) {
      if (value == 0xC0) {
        to_host.push_back(0xDB);
        to_host.push_back(0xDC);
      } else if (value == 0xDB) {
        to_host.push_back(0xDB);
        to_host.push_back(0xDD);
      } else {
        to_host.push_back(value);
      }
    }
    to_host.push_back(0xC0);
  }

  void handle() {
    if (frame.size() < 8 || frame[0] != 0x00) {
      return;
    }
    uint8_t operation = frame[1];
    size_t len = (size_t)frame[2] | ((size_t)frame[3] << 8);
    if (frame.size() != 8 + len) {
      return;   // a damaged frame: the real one says nothing either
    }
    uint32_t checksum = get32(&frame[4]);
    const uint8_t* data = frame.data() + 8;
    switch (operation) {
      case 0x08:
        for (int i = 0; i < 8; i++) {
          answer(operation, {});
        }
        break;
      case 0x0F:
        answer(operation, {});
        rom_speed = get32(data);
        if (rom_speed > fastest_speed) {
          fastest_speed = rom_speed;
        }
        break;
      case 0x0D:
        attached = true;
        answer(operation, {});
        break;
      case 0x0B:
        answer(operation, {});
        break;
      case 0x10: {
        if (!attached || len != 20) {
          answer(operation, {}, 1, 5);
          break;
        }
        uint32_t to_erase = get32(data);
        blocks_expected = get32(data + 4);
        write_address = get32(data + 12);
        blocks_taken = 0;
        packed.clear();
        if (write_address + to_erase > flash.size() || get32(data + 8) != unitlink::BOOT_BLOCK_SIZE) {
          answer(operation, {}, 1, 6);
          break;
        }
        memset(&flash[write_address], 0xFF, to_erase);
        answer(operation, {});
        break;
      }
      case 0x11: {
        int number = data_blocks++;
        if (silent_from_block >= 0 && number >= silent_from_block) {
          silent = true;
          break;
        }
        uint32_t block_len = len >= 16 ? get32(data) : 0;
        uint8_t sum = 0xEF;
        for (size_t i = 16; i < len; i++) {
          sum ^= data[i];
        }
        if (len < 16 || block_len != len - 16 || sum != (uint8_t)checksum || number == refuse_block) {
          answer(operation, {}, 1, 7);
          break;
        }
        if (get32(data + 4) != blocks_taken || blocks_taken >= blocks_expected) {
          answer(operation, {}, 1, 8);
          break;
        }
        packed.insert(packed.end(), data + 16, data + len);
        blocks_taken++;
        if (blocks_taken == blocks_expected) {
          Bytes plain;
          if (!unpack(packed, plain) || write_address + plain.size() > flash.size()) {
            answer(operation, {}, 1, 9);
            break;
          }
          memcpy(&flash[write_address], plain.data(), plain.size());
          if (spoil_address >= (long)write_address && spoil_address < (long)(write_address + plain.size())) {
            flash[spoil_address] ^= 0x5A;
          }
        }
        answer(operation, {});
        break;
      }
      case 0x13: {
        uint32_t address = get32(data);
        uint32_t size = get32(data + 4);
        if (len != 16 || address + size > flash.size()) {
          answer(operation, {}, 1, 5);
          break;
        }
        digests_asked++;
        uint8_t digest[16];
        md5(&flash[address], size, digest);
        Bytes text;
        for (int i = 0; i < 16; i++) {
          char pair[3];
          snprintf(pair, sizeof(pair), "%02x", digest[i]);
          text.push_back((uint8_t)pair[0]);
          text.push_back((uint8_t)pair[1]);
        }
        answer(operation, text);
        break;
      }
      default:
        answer(operation, {}, 1, 5);
        break;
    }
  }

  uint32_t host_speed = 0;
  uint32_t rom_speed = unitlink::BOOT_SPEED;
  bool silent = false;
  bool attached = false;
  uint32_t started_at = 0;
  int write_calls = 0;
  int writes_taken = 0;
  std::deque<uint8_t> to_host;
  Bytes frame;
  bool inside = false;
  bool escaped = false;
  uint32_t blocks_expected = 0;
  uint32_t blocks_taken = 0;
  uint32_t write_address = 0;
  int data_blocks = 0;
  Bytes packed;
};

}  // namespace rom
