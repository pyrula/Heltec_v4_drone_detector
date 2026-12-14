#include <gtest/gtest.h>

#include <random>

#include "../../src/detector/ChannelHold.h"

// Staying on a channel after a disconnect frame: when the radio stays, for how long, and how
// little of its time somebody who sends such frames on purpose can take.

TEST(ChannelHold, WithoutASuspectFrameTheRadioHopsAsUsual) {
  det::ChannelHold hold;
  for (uint32_t now = 0; now < 100000; now += 120) {
    EXPECT_EQ(0u, hold.left(now));
  }
  EXPECT_EQ(0u, hold.holds());
}

TEST(ChannelHold, TheFirstSuspectFrameHoldsTheRadioForTwoSeconds) {
  det::ChannelHold hold;
  EXPECT_TRUE(hold.suspect(5000));
  EXPECT_EQ(det::HOLD_MILLIS, hold.left(5000));
  EXPECT_EQ(det::HOLD_MILLIS - 120, hold.left(5120));
  EXPECT_EQ(1u, hold.left(5000 + det::HOLD_MILLIS - 1));
  EXPECT_EQ(0u, hold.left(5000 + det::HOLD_MILLIS));
  EXPECT_EQ(1u, hold.holds());
}

TEST(ChannelHold, FurtherFramesDoNotMakeTheHoldLonger) {
  det::ChannelHold hold;
  ASSERT_TRUE(hold.suspect(1000));
  for (uint32_t now = 1040; now < 1000 + det::HOLD_MILLIS; now += 40) {   // a flood: 25 frames a second
    EXPECT_FALSE(hold.suspect(now));
  }
  EXPECT_EQ(0u, hold.left(1000 + det::HOLD_MILLIS));
  EXPECT_EQ(1u, hold.holds());
}

TEST(ChannelHold, AfterAHoldTheRadioHopsForAWhileWhateverArrives) {
  det::ChannelHold hold;
  ASSERT_TRUE(hold.suspect(1000));
  uint32_t free_at = 1000 + det::HOLD_MILLIS + det::HOLD_PAUSE_MILLIS;
  for (uint32_t now = 1000 + det::HOLD_MILLIS; now < free_at; now += 40) {
    EXPECT_FALSE(hold.suspect(now)) << now;
    EXPECT_EQ(0u, hold.left(now)) << now;
  }
  EXPECT_TRUE(hold.suspect(free_at));
  EXPECT_EQ(det::HOLD_MILLIS, hold.left(free_at));
  EXPECT_EQ(2u, hold.holds());
}

TEST(ChannelHold, SomebodyWhoSendsSuchFramesAllTheTimeTakesATenthOfTheRadiosTimeAtMost) {
  det::ChannelHold hold;
  uint32_t held = 0;
  const uint32_t total = 3600000;   // an hour, a frame every 10 ms on every channel
  for (uint32_t now = 0; now < total; now += 10) {
    hold.suspect(now);
    if (hold.left(now) > 0) {
      held += 10;
    }
  }
  EXPECT_LE(held, total / 10);
  EXPECT_GE(held, total / 12);   // ... and that much it does take: 2 s out of every 22 s
}

TEST(ChannelHold, WorksAcrossTheWrapAroundOfTheMillisecondCounter) {
  det::ChannelHold hold;
  uint32_t now = 0xFFFFFFFFu - 500;   // the hold begins before the wrap and ends after it
  ASSERT_TRUE(hold.suspect(now));
  EXPECT_EQ(det::HOLD_MILLIS - 400, hold.left(now + 400));
  EXPECT_EQ(det::HOLD_MILLIS - 1000, hold.left(now + 1000));
  EXPECT_FALSE(hold.suspect(now + 1000));
  EXPECT_EQ(0u, hold.left(now + det::HOLD_MILLIS));
  EXPECT_FALSE(hold.suspect(now + det::HOLD_MILLIS + det::HOLD_PAUSE_MILLIS - 1));
  EXPECT_TRUE(hold.suspect(now + det::HOLD_MILLIS + det::HOLD_PAUSE_MILLIS));
}

TEST(ChannelHold, AHoldLongAgoDoesNotKeepTheNextOneWaiting) {
  det::ChannelHold hold;
  ASSERT_TRUE(hold.suspect(1000));
  // The timer comes by all the time; 30 days later (the counter has wrapped, and the moment
  // of the old hold looks like one in the future) a frame arrives.
  uint32_t now = 1000;
  for (uint64_t passed = 0; passed < 30ull * 24 * 3600 * 1000; passed += 100000) {
    now += 100000;
    hold.left(now);
  }
  EXPECT_TRUE(hold.suspect(now));
  EXPECT_EQ(det::HOLD_MILLIS, hold.left(now));
}

TEST(ChannelHold, ARadioThatStartsAnewHoldsAtTheFirstFrameAgain) {
  det::ChannelHold hold;
  ASSERT_TRUE(hold.suspect(1000));
  hold.clear();
  EXPECT_EQ(0u, hold.left(1100));
  EXPECT_TRUE(hold.suspect(1200));
}

TEST(ChannelHold, AThinFloodOnARarelyVisitedChannelLeavesEnoughFramesInOneHold) {
  // 25 frames a second on a channel the radio visits for 120 ms every 4.1 s: three frames in a
  // visit without the hold. With it, the visit in which the first frame arrives lasts 2 s.
  std::mt19937 rng(89);
  for (int round = 0; round < 200; round++) {
    det::ChannelHold hold;
    uint32_t visit_start = 10000 + rng() % 4100;
    uint32_t first_frame = visit_start + rng() % 40;   // the flood's rhythm against the visit
    int frames = 0;
    uint32_t leave_at = visit_start + 120;
    for (uint32_t now = first_frame; now < leave_at; now += 40) {
      frames++;
      hold.suspect(now);
      if (now + 40 >= leave_at && hold.left(leave_at) > 0) {
        leave_at += hold.left(leave_at);   // the timer finds the hold and stays
      }
    }
    EXPECT_GE(frames, 45) << "round " << round;   // the guard's limit is 10
  }
}
