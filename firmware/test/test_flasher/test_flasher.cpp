// Writing the unit's program from the Heltec: the image and the talk with the bootloader,
// against a stand-in for the bootloader in the ESP32-C5's ROM.

#include <gtest/gtest.h>

#include <deque>
#include <memory>
#include <stdint.h>
#include <string>
#include <vector>

#include "../../src/unit_link/UnitFlasher.h"
#include "rom_stand_in.h"

using unitlink::ProgramStep;
using unitlink::UnitFlasher;
using unitlink::UnitImage;

namespace {

typedef std::vector<uint8_t> Bytes;

Bytes pattern(size_t size, uint8_t seed) {
  Bytes bytes(size);
  for (size_t i = 0; i < size; i++) {
    bytes[i] = (uint8_t)(seed + i * 7 + (i >> 8));
  }
  return bytes;
}

// Three pieces as the unit's program has them: small ones, and one of several blocks that
// holds every byte value (the framing has to double two of them).
struct Bench {
  Bench() {
    Bytes large = pattern(5000, 3);
    for (size_t i = 0; i < 600; i++) {
      large[i] = (i % 3 == 0) ? 0xC0 : (i % 3 == 1) ? 0xDB : (uint8_t)i;
    }
    pieces = { { 0x2000, pattern(700, 1) }, { 0x8000, pattern(48, 2) }, { 0x10000, large } };
    data = rom::makeImage(pieces, BUILD);
    image.reset(new UnitImage(data.data(), data.size()));
    frame.resize(unitlink::BOOT_FRAME_SIZE);
    flasher.reset(new UnitFlasher(chip, *image, frame.data(), frame.size()));
  }

  // runs until the flasher has a result, or for 'limit' milliseconds
  ProgramStep run(uint32_t limit = 120000, uint32_t step = 2) {
    ProgramStep result = unitlink::PROGRAM_IDLE;
    for (uint32_t passed = 0; passed < limit; passed += step) {
      now += step;
      result = flasher->loop(now);
      if (result == unitlink::PROGRAM_WRITING) {
        saw_writing = true;
      }
      if (result != unitlink::PROGRAM_CALLING && result != unitlink::PROGRAM_WRITING) {
        break;
      }
    }
    return result;
  }

  bool written() const {
    for (const rom::Piece& piece : pieces) {
      if (!chip.holds(piece.address, piece.bytes)) {
        return false;
      }
    }
    return true;
  }

  const uint8_t BUILD[8] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
  std::vector<rom::Piece> pieces;
  Bytes data;
  std::unique_ptr<UnitImage> image;
  Bytes frame;
  rom::Chip chip;
  std::unique_ptr<UnitFlasher> flasher;
  uint32_t now = 1000;
  bool saw_writing = false;
};

}  // namespace

TEST(UnitImage, GivesThePiecesAndTheBuild) {
  Bench bench;
  ASSERT_TRUE(bench.image->valid());
  EXPECT_EQ(3, bench.image->pieces());
  EXPECT_EQ(0, memcmp(bench.BUILD, bench.image->build(), 8));
  unitlink::ImagePiece piece = bench.image->piece(2);
  EXPECT_EQ(0x10000u, piece.address);
  EXPECT_EQ(5000u, piece.size);
  EXPECT_GT(piece.packed_size, 5000u);   // (the stand-in "compresses" without making it smaller)
  EXPECT_EQ(nullptr, bench.image->piece(3).packed);
  EXPECT_EQ(nullptr, bench.image->piece(-1).packed);
}

TEST(UnitImage, DataThatIsNotAnImageIsRefused) {
  Bench bench;
  EXPECT_FALSE(UnitImage(nullptr, 0).valid());
  EXPECT_FALSE(UnitImage(bench.data.data(), 10).valid());
  // cut anywhere: never taken for valid, never read beyond its end
  for (size_t size = 0; size < bench.data.size(); size += 13) {
    Bytes cut(bench.data.begin(), bench.data.begin() + size);
    EXPECT_FALSE(UnitImage(cut.data(), cut.size()).valid()) << size;
  }
  Bytes other = bench.data;
  other[0] = 'X';
  EXPECT_FALSE(UnitImage(other.data(), other.size()).valid());
  other = bench.data;
  other[4] = 9;   // more pieces than there can be
  EXPECT_FALSE(UnitImage(other.data(), other.size()).valid());
}

TEST(UnitFlasher, WritesEveryPieceChecksItAndStartsTheUnit) {
  Bench bench;
  ASSERT_TRUE(bench.flasher->start(bench.now, 1));
  EXPECT_TRUE(bench.chip.opened);
  EXPECT_EQ(unitlink::PROGRAM_DONE, bench.run());
  EXPECT_TRUE(bench.saw_writing);
  EXPECT_TRUE(bench.written());
  EXPECT_EQ(100, bench.flasher->percent());
  EXPECT_EQ(3, bench.chip.digests_asked);
  EXPECT_EQ(unitlink::BOOT_FAST_SPEED, bench.chip.fastest_speed);   // the speed was raised
  // the unit runs what it was given, and the wires are let go of
  EXPECT_TRUE(bench.chip.runs_program);
  EXPECT_FALSE(bench.chip.boot_low);
  EXPECT_FALSE(bench.chip.reset_low);
  EXPECT_FALSE(bench.chip.opened);
  EXPECT_STREQ("", bench.flasher->failure());
  // the result stays until the next start
  EXPECT_EQ(unitlink::PROGRAM_DONE, bench.flasher->loop(bench.now + 10));
}

TEST(UnitFlasher, WithNoBootloaderThereItSaysSoWithinTwoSeconds) {
  Bench bench;
  bench.chip.present = false;
  ASSERT_TRUE(bench.flasher->start(bench.now, 1));
  uint32_t started = bench.now;
  EXPECT_EQ(unitlink::PROGRAM_NO_ANSWER, bench.run());
  EXPECT_LT(bench.now - started, 2000u);
  EXPECT_FALSE(bench.saw_writing);
  EXPECT_FALSE(bench.chip.boot_low);
  EXPECT_FALSE(bench.chip.reset_low);
  EXPECT_FALSE(bench.chip.opened);
}

TEST(UnitFlasher, AUnitThatIsBusyStartingStillAnswersALaterCall) {
  Bench bench;
  bench.chip.deaf_millis = 600;   // the first calls are not heard
  bench.chip.clock = &bench.now;
  ASSERT_TRUE(bench.flasher->start(bench.now, 1));
  EXPECT_EQ(unitlink::PROGRAM_DONE, bench.run());
  EXPECT_TRUE(bench.written());
}

TEST(UnitFlasher, TheThirdTryStaysAtTheSpeedTheBootloaderStartsWith) {
  Bench bench;
  ASSERT_TRUE(bench.flasher->start(bench.now, 3));
  EXPECT_EQ(unitlink::PROGRAM_DONE, bench.run());
  EXPECT_TRUE(bench.written());
  EXPECT_EQ(unitlink::BOOT_SPEED, bench.chip.fastest_speed);
}

TEST(UnitFlasher, ABlockTheUnitRefusesEndsTheTry) {
  Bench bench;
  bench.chip.refuse_block = 3;   // counted over all pieces
  ASSERT_TRUE(bench.flasher->start(bench.now, 1));
  EXPECT_EQ(unitlink::PROGRAM_FAILED, bench.run());
  EXPECT_STREQ("the unit refused step 11 (7)", bench.flasher->failure());
  EXPECT_FALSE(bench.written());
  EXPECT_FALSE(bench.chip.opened);
  EXPECT_FALSE(bench.chip.boot_low);
  // ... and the next one succeeds
  bench.chip.refuse_block = -1;
  ASSERT_TRUE(bench.flasher->start(bench.now, 2));
  EXPECT_EQ(unitlink::PROGRAM_DONE, bench.run());
  EXPECT_TRUE(bench.written());
}

TEST(UnitFlasher, AUnitThatFallsSilentHalfwayEndsTheTryAfterTheWait) {
  Bench bench;
  bench.chip.silent_from_block = 4;
  ASSERT_TRUE(bench.flasher->start(bench.now, 1));
  uint32_t started = bench.now;
  EXPECT_EQ(unitlink::PROGRAM_FAILED, bench.run());
  EXPECT_GE(bench.now - started, 15000u);
  EXPECT_LT(bench.now - started, 20000u);
  EXPECT_EQ(0u, std::string(bench.flasher->failure()).find("no answer to step 11"));
  EXPECT_FALSE(bench.chip.opened);
}

TEST(UnitFlasher, WhatWasWrittenIsComparedWithTheImage) {
  Bench bench;
  bench.chip.spoil_address = 0x10000 + 4000;   // the flash chip keeps another byte there
  ASSERT_TRUE(bench.flasher->start(bench.now, 1));
  EXPECT_EQ(unitlink::PROGRAM_FAILED, bench.run());
  EXPECT_STREQ("what was written differs, piece (3)", bench.flasher->failure());
}

TEST(UnitFlasher, ADamagedBlockIsNoticedByTheUnit) {
  Bench bench;
  bench.chip.damage_write = 6;   // one byte of the sixth frame, the first block of data, changes on the wire
  ASSERT_TRUE(bench.flasher->start(bench.now, 1));
  ProgramStep result = bench.run();
  // either the unit refuses the block (checksum), or the frame is lost and nothing answers
  EXPECT_EQ(unitlink::PROGRAM_FAILED, result);
  EXPECT_FALSE(bench.written());
}

TEST(UnitFlasher, ABusySerialDriverOnlyDelays) {
  Bench bench;
  bench.chip.busy_every = 3;   // two of three writes find no room
  ASSERT_TRUE(bench.flasher->start(bench.now, 1));
  EXPECT_EQ(unitlink::PROGRAM_DONE, bench.run());
  EXPECT_TRUE(bench.written());
}

TEST(UnitFlasher, APauseOfTheMainLoopIsNotTakenForTheUnitsSilence) {
  Bench bench;
  ASSERT_TRUE(bench.flasher->start(bench.now, 1));
  bool paused = false;
  ProgramStep result = unitlink::PROGRAM_CALLING;
  for (int pass = 0; pass < 200000; pass++) {
    bench.now += 2;
    if (!paused && bench.flasher->percent() >= 40) {
      bench.now += 25000;   // MeshCore rewrites its contact file; the answer has long arrived
      paused = true;
    }
    result = bench.flasher->loop(bench.now);
    if (result != unitlink::PROGRAM_CALLING && result != unitlink::PROGRAM_WRITING) {
      break;
    }
  }
  EXPECT_TRUE(paused);
  EXPECT_EQ(unitlink::PROGRAM_DONE, result);
  EXPECT_TRUE(bench.written());
}

TEST(UnitFlasher, WithoutAnImageOrMemoryItDoesNotStart) {
  Bench bench;
  uint8_t nothing[4] = { 0 };
  UnitImage no_image(nothing, sizeof(nothing));
  UnitFlasher without_image(bench.chip, no_image, bench.frame.data(), bench.frame.size());
  EXPECT_FALSE(without_image.start(bench.now, 1));
  EXPECT_STREQ("no program to write", without_image.failure());
  UnitFlasher without_memory(bench.chip, *bench.image, bench.frame.data(), 100);
  EXPECT_FALSE(without_memory.start(bench.now, 1));
  EXPECT_STREQ("no memory", without_memory.failure());
  EXPECT_FALSE(bench.chip.opened);
  EXPECT_EQ(0, bench.chip.resets);
}

TEST(UnitFlasher, ASecondStartWhileAtWorkIsRefused) {
  Bench bench;
  ASSERT_TRUE(bench.flasher->start(bench.now, 1));
  EXPECT_FALSE(bench.flasher->start(bench.now, 2));
  EXPECT_EQ(unitlink::PROGRAM_DONE, bench.run());
}
