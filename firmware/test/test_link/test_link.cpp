#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "../../src/cmd_channel/CommandChannel.h"
#include "../../src/detector/DetectorModule.h"
#include "../../src/detector/RadioShare.h"
#include "../../src/detector/RemoteIdSamples.h"
#include "../../src/detector/SealedStore.h"
#include "../../src/detector/StatsStore.h"
#include "../../src/guard/GuardModule.h"
#include "../../src/guard/GuardStore.h"
#include "../../src/unit_link/LinkEvents.h"
#include "../../src/unit_link/LinkFiles.h"
#include "../../src/unit_link/LinkFrame.h"
#include "../../src/unit_link/LinkNodes.h"
#include "../../src/unit_link/LinkRadio.h"
#include "../../src/unit_link/LinkSession.h"
#include "../../src/unit_link/LinkStream.h"

using unitlink::Frame;
using unitlink::FrameDecoder;
using unitlink::Stream;

namespace {

typedef std::vector<uint8_t> Bytes;

Bytes encoded(uint8_t type, uint8_t sequence, const Bytes& payload) {
  uint8_t buffer[unitlink::MAX_ENCODED_FRAME];
  size_t len = unitlink::encodeFrame(type, sequence, 0x5A, payload.data(), payload.size(), buffer, sizeof(buffer));
  return Bytes(buffer, buffer + len);
}

// Feeds bytes to a decoder; the frames that came out.
std::vector<Frame> decodeAll(FrameDecoder& decoder, const Bytes& bytes) {
  std::vector<Frame> frames;
  for (uint8_t byte : bytes) {
    if (decoder.feed(byte)) {
      frames.push_back(decoder.frame());
    }
  }
  return frames;
}

Bytes payloadOf(const Frame& frame) {
  return Bytes(frame.payload, frame.payload + frame.len);
}

Bytes text(const std::string& value) {
  return Bytes(value.begin(), value.end());
}

// One direction of a serial line, with faults on request.
struct Wire {
  std::deque<uint8_t> bytes;
  std::mt19937 rng{ 12345 };
  int flip_one_in = 0;       // a byte in so many gets a bit flipped
  int drop_one_in = 0;       // a byte in so many is lost
  bool cut = false;          // nothing gets through

  void put(const uint8_t* data, size_t len) {
    if (cut) {
      return;
    }
    for (size_t i = 0; i < len; i++) {
      uint8_t byte = data[i];
      if (drop_one_in > 0 && rng() % (unsigned)drop_one_in == 0) {
        continue;
      }
      if (flip_one_in > 0 && rng() % (unsigned)flip_one_in == 0) {
        byte ^= (uint8_t)(1u << (rng() % 8));
      }
      bytes.push_back(byte);
    }
  }
};

class End : public unitlink::Port {
public:
  End(Wire& out, Wire& in) : _out(out), _in(in) { }
  void write(const uint8_t* data, size_t len) override { _out.put(data, len); }
  int read() override {
    if (_in.bytes.empty()) {
      return -1;
    }
    uint8_t byte = _in.bytes.front();
    _in.bytes.pop_front();
    return byte;
  }

private:
  Wire& _out;
  Wire& _in;
};

const uint8_t MUST_ARRIVE = unitlink::RELIABLE_FLAG | 0x11;   // a message type that must arrive
const uint8_t NOW_AND_THEN = 0x21;                            // one that is sent once

// Two streams joined by two wires, and what each side received.
struct Pair {
  Wire a_to_b;
  Wire b_to_a;
  End end_a{ a_to_b, b_to_a };
  End end_b{ b_to_a, a_to_b };
  uint8_t queue_a[4096];
  uint8_t queue_b[4096];
  Stream a{ end_a, queue_a, sizeof(queue_a) };
  Stream b{ end_b, queue_b, sizeof(queue_b) };
  std::vector<Frame> got_a;
  std::vector<Frame> got_b;
  uint32_t now = 1000;

  void run(uint32_t millis, uint32_t step = 5) {
    for (uint32_t passed = 0; passed < millis; passed += step) {
      now += step;
      while (a.poll(now)) {
        got_a.push_back(a.received());
      }
      while (b.poll(now)) {
        got_b.push_back(b.received());
      }
    }
  }
};

}  // namespace

/* --------------------------------------- frames --------------------------------------- */

TEST(LinkFrame, ComesBackAsItWent) {
  std::vector<Bytes> payloads = {
    {},
    { 0 },
    { 0, 0, 0 },
    text("guard watch 1"),
    Bytes(253, 0x55),
    Bytes(254, 0x55),   // the lengths around which the stuffing adds a byte
    Bytes(255, 0x55),
    Bytes(unitlink::MAX_PAYLOAD, 0xAA),
    Bytes(unitlink::MAX_PAYLOAD, 0x00),
  };
  Bytes mixed;
  for (size_t i = 0; i < unitlink::MAX_PAYLOAD; i++) {
    mixed.push_back((uint8_t)(i * 7));
  }
  payloads.push_back(mixed);

  FrameDecoder decoder;
  uint8_t sequence = 0;
  for (const Bytes& payload : payloads) {
    Bytes bytes = encoded(0x93, sequence, payload);
    ASSERT_GE(bytes.size(), 7u);
    ASSERT_LE(bytes.size(), unitlink::MAX_ENCODED_FRAME);
    EXPECT_EQ(0, bytes.front());
    EXPECT_EQ(0, bytes.back());
    for (size_t i = 1; i + 1 < bytes.size(); i++) {
      ASSERT_NE(0, bytes[i]) << "a zero byte inside a frame of " << payload.size() << " bytes";
    }
    std::vector<Frame> frames = decodeAll(decoder, bytes);
    ASSERT_EQ(1u, frames.size()) << payload.size();
    EXPECT_EQ(0x93, frames[0].type);
    EXPECT_EQ(sequence, frames[0].sequence);
    EXPECT_EQ(0x5A, frames[0].session);
    EXPECT_EQ(payload, payloadOf(frames[0]));
    sequence++;
  }
  EXPECT_EQ(0u, decoder.framesDamaged());
}

TEST(LinkFrame, ContentThatIsTooLongIsRefused) {
  uint8_t buffer[unitlink::MAX_ENCODED_FRAME];
  Bytes payload(unitlink::MAX_PAYLOAD + 1, 1);
  EXPECT_EQ(0u, unitlink::encodeFrame(0x10, 0, 0, payload.data(), payload.size(), buffer, sizeof(buffer)));
  uint8_t small[16];
  EXPECT_EQ(0u, unitlink::encodeFrame(0x10, 0, 0, payload.data(), 4, small, sizeof(small)));
}

TEST(LinkFrame, NoiseBeforeAFrameCostsNothing) {
  FrameDecoder decoder;
  Bytes line = text("ESP-ROM:esp32s3-20210327\r\nrst:0x1 (POWERON),boot:0x8\r\n");   // what a chip says at its start
  Bytes frame = encoded(0x10, 7, text("hello"));
  line.insert(line.end(), frame.begin(), frame.end());
  std::vector<Frame> frames = decodeAll(decoder, line);
  ASSERT_EQ(1u, frames.size());
  EXPECT_EQ(text("hello"), payloadOf(frames[0]));
  EXPECT_EQ(1u, decoder.framesDamaged());   // the noise, counted once
}

TEST(LinkFrame, AFrameCutShortTakesOnlyItselfAlong) {
  FrameDecoder decoder;
  Bytes first = encoded(0x10, 1, Bytes(100, 0x31));
  first.resize(first.size() / 2);   // the sender restarted in the middle of it
  Bytes second = encoded(0x10, 2, text("after the restart"));
  first.insert(first.end(), second.begin(), second.end());
  std::vector<Frame> frames = decodeAll(decoder, first);
  ASSERT_EQ(1u, frames.size());
  EXPECT_EQ(2, frames[0].sequence);
  EXPECT_EQ(1u, decoder.framesDamaged());
}

TEST(LinkFrame, AnyDamagedByteIsNoticed) {
  Bytes good = encoded(0x91, 5, text("WIFI ATTACK: evil twin of \"Home\""));
  Bytes next = encoded(0x91, 6, text("the next one"));
  for (size_t at = 1; at + 1 < good.size(); at++) {
    for (uint8_t bit = 0; bit < 8; bit++) {
      Bytes damaged = good;
      damaged[at] ^= (uint8_t)(1u << bit);
      damaged.insert(damaged.end(), next.begin(), next.end());
      FrameDecoder decoder;
      std::vector<Frame> frames = decodeAll(decoder, damaged);
      // the damaged frame is gone (a flipped bit may turn a byte into zero and split it in two:
      // neither half passes), the one after it arrives
      ASSERT_EQ(1u, frames.size()) << "byte " << at << " bit " << (int)bit;
      EXPECT_EQ(6, frames[0].sequence);
      EXPECT_GE(decoder.framesDamaged(), 1u);
    }
  }
}

TEST(LinkFrame, RandomBytesNeverReachBeyondTheBuffers) {
  // (run under the address sanitizer: the point is that nothing is read or written out of place)
  std::mt19937 rng(20261205);
  FrameDecoder decoder;
  size_t frames = 0;
  for (int i = 0; i < 400000; i++) {
    uint8_t byte = (uint8_t)rng();
    if (rng() % 40 == 0) {
      byte = 0;   // rare zero bytes: long runs that overflow the frame buffer
    }
    if (decoder.feed(byte)) {
      frames++;
      ASSERT_LE(decoder.frame().len, unitlink::MAX_PAYLOAD);
    }
  }
  EXPECT_LT(frames, 5u);                    // two bytes of checksum: a chance hit is rare
  EXPECT_GT(decoder.framesDamaged(), 1000u);
}

/* -------------------------------------- the stream -------------------------------------- */

TEST(LinkStream, MessagesThatMustArriveDoSoInOrderAndOnce) {
  Pair pair;
  for (int i = 0; i < 20; i++) {
    ASSERT_TRUE(pair.a.send(MUST_ARRIVE, text("message " + std::to_string(i)).data(), 9 + (i >= 10 ? 1 : 0)));
  }
  EXPECT_EQ(20, pair.a.queued());
  pair.run(200);
  ASSERT_EQ(20u, pair.got_b.size());
  for (int i = 0; i < 20; i++) {
    EXPECT_EQ(text("message " + std::to_string(i)), payloadOf(pair.got_b[(size_t)i]));
    EXPECT_EQ(MUST_ARRIVE, pair.got_b[(size_t)i].type);
  }
  EXPECT_EQ(0, pair.a.queued());
  EXPECT_EQ(0u, pair.a.resends());
  EXPECT_TRUE(pair.got_a.empty());   // acknowledgements are not handed to the user
}

TEST(LinkStream, BothDirectionsAtOnce) {
  Pair pair;
  for (int i = 0; i < 10; i++) {
    pair.a.send(MUST_ARRIVE, text("to b " + std::to_string(i)).data(), 6);
    pair.b.send(MUST_ARRIVE, text("to a " + std::to_string(i)).data(), 6);
  }
  pair.run(200);
  ASSERT_EQ(10u, pair.got_a.size());
  ASSERT_EQ(10u, pair.got_b.size());
  EXPECT_EQ(text("to a 9"), payloadOf(pair.got_a[9]));
  EXPECT_EQ(text("to b 9"), payloadOf(pair.got_b[9]));
}

TEST(LinkStream, ABadLineDelaysButLosesNothing) {
  Pair pair;
  pair.a_to_b.flip_one_in = 300;   // about one frame in ten damaged, both ways
  pair.b_to_a.flip_one_in = 60;    // (acknowledgements are short: flip more to hit them)
  pair.a_to_b.drop_one_in = 900;
  const int count = 300;
  int queued = 0;
  for (int round = 0; round < 4000 && (queued < count || pair.a.queued() > 0); round++) {
    while (queued < count) {
      std::string message = "alert number " + std::to_string(queued) + std::string((size_t)(queued % 40), 'x');
      if (!pair.a.send(MUST_ARRIVE, text(message).data(), message.size())) {
        break;   // the queue is full: later
      }
      queued++;
    }
    pair.run(50);
    ASSERT_FALSE(pair.a.stalled());
  }
  ASSERT_EQ((size_t)count, pair.got_b.size());
  for (int i = 0; i < count; i++) {
    std::string expected = "alert number " + std::to_string(i) + std::string((size_t)(i % 40), 'x');
    ASSERT_EQ(text(expected), payloadOf(pair.got_b[(size_t)i])) << i;
  }
  EXPECT_GT(pair.a.resends(), 10u);          // the line was bad indeed
  EXPECT_GT(pair.b.framesDamaged(), 10u);
}

TEST(LinkStream, ALostAcknowledgementDoesNotDeliverTwice) {
  Pair pair;
  pair.a.send(MUST_ARRIVE, text("once").data(), 4);
  pair.b_to_a.cut = true;          // b takes the message, its acknowledgements do not get back
  pair.run(1000);
  EXPECT_EQ(1u, pair.got_b.size());
  EXPECT_GE(pair.a.resends(), 3u);
  EXPECT_EQ(1, pair.a.queued());   // a does not know yet

  pair.b_to_a.cut = false;
  pair.a.send(MUST_ARRIVE, text("twice?").data(), 6);
  pair.run(500);
  ASSERT_EQ(2u, pair.got_b.size());
  EXPECT_EQ(text("once"), payloadOf(pair.got_b[0]));
  EXPECT_EQ(text("twice?"), payloadOf(pair.got_b[1]));
  EXPECT_EQ(0, pair.a.queued());
}

TEST(LinkStream, MessagesSentOnceAreNotRepeated) {
  Pair pair;
  pair.a.send(NOW_AND_THEN, text("position 1").data(), 10);
  pair.a_to_b.cut = true;
  pair.a.send(NOW_AND_THEN, text("position 2").data(), 10);   // lost
  pair.a_to_b.cut = false;
  pair.a.send(NOW_AND_THEN, text("position 3").data(), 10);
  pair.run(1000);
  ASSERT_EQ(2u, pair.got_b.size());
  EXPECT_EQ(text("position 1"), payloadOf(pair.got_b[0]));
  EXPECT_EQ(text("position 3"), payloadOf(pair.got_b[1]));
  EXPECT_EQ(0u, pair.a.resends());
  EXPECT_EQ(0, pair.a.queued());
}

TEST(LinkStream, AFullQueueRefusesAndKeepsWhatItHas) {
  Pair pair;
  pair.a_to_b.cut = true;
  Bytes large(unitlink::MAX_PAYLOAD, 0x42);
  int accepted = 0;
  while (pair.a.send(MUST_ARRIVE, large.data(), large.size())) {
    accepted++;
    ASSERT_LT(accepted, 100);
  }
  EXPECT_EQ(7, accepted);                       // 4096 bytes of queue, 515 per message of this size
  EXPECT_TRUE(pair.a.send(MUST_ARRIVE, large.data(), 400));   // a smaller one still fits
  EXPECT_FALSE(pair.a.send(MUST_ARRIVE, large.data(), unitlink::MAX_PAYLOAD + 1));

  pair.a_to_b.cut = false;
  pair.run(500);
  ASSERT_EQ(8u, pair.got_b.size());
  EXPECT_EQ(400u, pair.got_b[7].len);
}

TEST(LinkStream, ASilentPeerStallsTheStreamAfterThreeSeconds) {
  Pair pair;
  pair.a_to_b.cut = true;
  pair.a.send(MUST_ARRIVE, text("anybody?").data(), 8);
  pair.run(2900);
  EXPECT_FALSE(pair.a.stalled());
  pair.run(400);
  EXPECT_TRUE(pair.a.stalled());
  EXPECT_EQ(1, pair.a.queued());   // kept: the session decides what becomes of it

  // a new session on both sides: the queue is emptied and the line works again
  pair.a_to_b.cut = false;
  pair.a_to_b.bytes.clear();
  pair.a.reset(2);
  pair.b.reset(2);
  EXPECT_FALSE(pair.a.stalled());
  EXPECT_EQ(0, pair.a.queued());
  pair.a.send(MUST_ARRIVE, text("again").data(), 5);
  pair.run(100);
  ASSERT_EQ(1u, pair.got_b.size());
  EXPECT_EQ(text("again"), payloadOf(pair.got_b[0]));
}

TEST(LinkStream, APeerThatStartedAnewIsNotMisunderstood) {
  Pair pair;
  for (int i = 0; i < 5; i++) {
    pair.a.send(MUST_ARRIVE, text("before").data(), 6);
  }
  pair.run(200);
  ASSERT_EQ(5u, pair.got_b.size());

  pair.a.reset(0);   // a restarted and numbers anew; b still expects number 5
  pair.a.send(MUST_ARRIVE, text("after my restart").data(), 16);
  pair.run(4000);
  EXPECT_EQ(5u, pair.got_b.size());   // not taken as a repetition, not taken out of order
  EXPECT_TRUE(pair.a.stalled());      // ... which is how the session notices
}

TEST(LinkStream, FramesOfAnotherSessionAreNotTaken) {
  Pair pair;
  pair.a.reset(7);
  pair.b.reset(8);   // b is in another session than a
  pair.a.send(MUST_ARRIVE, text("for session 7").data(), 13);
  pair.run(500);
  EXPECT_TRUE(pair.got_b.empty());
  EXPECT_EQ(1, pair.a.queued());   // and not acknowledged either

  // messages sent once pass: with them the two sides agree on a session in the first place
  pair.a.send(NOW_AND_THEN, text("hello").data(), 5);
  pair.run(100);
  ASSERT_EQ(1u, pair.got_b.size());
  EXPECT_EQ(7, pair.got_b[0].session);

  pair.b.reset(7);
  pair.run(500);
  ASSERT_EQ(2u, pair.got_b.size());
  EXPECT_EQ(text("for session 7"), payloadOf(pair.got_b[1]));
  EXPECT_EQ(0, pair.a.queued());
}

TEST(LinkStream, KeepAliveTellsThatThePeerIsThere) {
  Pair pair;
  EXPECT_FALSE(pair.b.heardSince(pair.now, 100000));   // never heard
  pair.a.setKeepAlive(true);
  pair.run(5000);
  EXPECT_TRUE(pair.b.heardSince(pair.now, 1500));
  EXPECT_TRUE(pair.got_b.empty());   // "still here" is not handed to the user

  pair.a_to_b.cut = true;
  pair.run(3000);
  EXPECT_FALSE(pair.b.heardSince(pair.now, 1500));
  EXPECT_TRUE(pair.b.heardSince(pair.now, 10000));
}

TEST(LinkStream, WorksAcrossTheWrapOfTheMillisecondCounter) {
  Pair pair;
  pair.now = 0xFFFFFFFFu - 300;
  pair.a.setKeepAlive(true);
  for (int i = 0; i < 300; i++) {   // more than 256: the sequence numbers wrap as well
    ASSERT_TRUE(pair.a.send(MUST_ARRIVE, text("m").data(), 1));
    pair.run(10);
  }
  pair.run(100);
  EXPECT_EQ(300u, pair.got_b.size());
  EXPECT_EQ(0u, pair.a.resends());
  EXPECT_TRUE(pair.b.heardSince(pair.now, 1500));
}

TEST(LinkStream, RandomBytesOnTheLineDoNoHarm) {
  Pair pair;
  std::mt19937 rng(77);
  for (int round = 0; round < 200; round++) {
    for (int i = 0; i < 300; i++) {
      pair.a_to_b.bytes.push_back((uint8_t)rng());   // noise in between the frames
    }
    pair.a_to_b.bytes.push_back(0);
    std::string message = "real " + std::to_string(round);
    ASSERT_TRUE(pair.a.send(MUST_ARRIVE, text(message).data(), message.size()));
    pair.run(60);
  }
  pair.run(500);
  // every real message arrived, in order; a chance frame out of the noise may have been
  // taken as a message sent once, never as one of those that must arrive in order
  std::vector<std::string> real;
  for (const Frame& frame : pair.got_b) {
    if (frame.type == MUST_ARRIVE) {
      real.push_back(std::string((const char*)frame.payload, frame.len));
    }
  }
  ASSERT_EQ(200u, real.size());
  for (int round = 0; round < 200; round++) {
    EXPECT_EQ("real " + std::to_string(round), real[(size_t)round]);
  }
}

/* -------------------------------------- the session -------------------------------------- */

namespace {

using unitlink::HostSession;
using unitlink::SessionEvent;
using unitlink::UnitSession;

const uint8_t USER_MUST_ARRIVE = unitlink::RELIABLE_FLAG | 0x21;
const uint8_t USER_NOW_AND_THEN = 0x31;

// What a side went through, in order: "connected", "lost", "incompatible", or "msg:<text>".
typedef std::vector<std::string> Story;

// A Heltec and a unit on a serial line; either can be switched off, restarted or unplugged.
struct Bench {
  Wire host_to_unit;
  Wire unit_to_host;
  End host_end{ host_to_unit, unit_to_host };
  End unit_end{ unit_to_host, host_to_unit };
  uint8_t host_queue[4096];
  uint8_t unit_queue[4096];
  std::unique_ptr<HostSession> host;
  std::unique_ptr<UnitSession> unit;
  Story host_story;
  Story unit_story;
  uint32_t now = 5000;
  uint8_t host_first_session = 1;

  void startHost() {
    host.reset(new HostSession(host_end, host_queue, sizeof(host_queue), "0.6.0", 154, host_first_session));
  }
  void startUnit(const char* version = "0.6.0") {
    unit.reset(new UnitSession(unit_end, unit_queue, sizeof(unit_queue), version));
  }
  void unplug(bool unplugged) {
    host_to_unit.cut = unplugged;
    unit_to_host.cut = unplugged;
    if (unplugged) {
      host_to_unit.bytes.clear();
      unit_to_host.bytes.clear();
    }
  }

  static void note(Story& story, SessionEvent event, const unitlink::Frame& message) {
    switch (event) {
      case unitlink::SESSION_CONNECTED:
        story.push_back("connected");
        break;
      case unitlink::SESSION_LOST:
        story.push_back("lost");
        break;
      case unitlink::SESSION_INCOMPATIBLE:
        story.push_back("incompatible");
        break;
      case unitlink::SESSION_MESSAGE:
        story.push_back("msg:" + std::string((const char*)message.payload, message.len));
        break;
      default:
        break;
    }
  }

  void run(uint32_t millis, uint32_t step = 5) {
    for (uint32_t passed = 0; passed < millis; passed += step) {
      now += step;
      if (host) {
        for (SessionEvent event = host->poll(now); event != unitlink::SESSION_NOTHING; event = host->poll(now)) {
          note(host_story, event, host->message());
        }
      }
      if (unit) {
        for (SessionEvent event = unit->poll(now); event != unitlink::SESSION_NOTHING; event = unit->poll(now)) {
          note(unit_story, event, unit->message());
        }
      }
    }
  }

  bool hostSends(const std::string& message, uint8_t type = USER_MUST_ARRIVE) {
    return host->send(type, (const uint8_t*)message.data(), message.size());
  }
  bool unitSends(const std::string& message, uint8_t type = USER_MUST_ARRIVE) {
    return unit->send(type, (const uint8_t*)message.data(), message.size());
  }
};

}  // namespace

TEST(LinkSession, AHostWithoutAUnitGoesOnCallingAndNothingElseHappens) {
  Bench bench;
  bench.startHost();
  bench.run(30000);
  EXPECT_TRUE(bench.host_story.empty());
  EXPECT_FALSE(bench.host->connected());
  EXPECT_FALSE(bench.hostSends("det"));   // nobody to send to
  // one hello a second, each a short frame: the line is not flooded
  EXPECT_GT(bench.host_to_unit.bytes.size(), 25u * 10u);
  EXPECT_LT(bench.host_to_unit.bytes.size(), 35u * 20u);
}

TEST(LinkSession, AUnitIsFoundWhetherItIsThereFirstOrComesLater) {
  {
    Bench bench;   // both start together
    bench.startHost();
    bench.startUnit("0.6.0-c5");
    bench.run(200);
    EXPECT_EQ(Story({ "connected" }), bench.host_story);
    EXPECT_EQ(Story({ "connected" }), bench.unit_story);
    EXPECT_STREQ("0.6.0-c5", bench.host->unitVersion());
    EXPECT_EQ(unitlink::LINK_VERSION, bench.host->unitLinkVersion());
    EXPECT_STREQ("0.6.0", bench.unit->hostVersion());
    EXPECT_EQ(154, bench.unit->maxMessageLen());
  }
  {
    Bench bench;   // the unit is plugged in while the host has been running for a while
    bench.startHost();
    bench.run(20000);
    bench.host_to_unit.bytes.clear();   // (nothing was listening)
    bench.startUnit();
    bench.run(1200);                    // found with the next hello
    EXPECT_EQ(Story({ "connected" }), bench.host_story);
    EXPECT_EQ(Story({ "connected" }), bench.unit_story);
  }
}

TEST(LinkSession, MessagesTravelBothWaysWithinASession) {
  Bench bench;
  bench.startHost();
  bench.startUnit();
  EXPECT_FALSE(bench.unitSends("too early"));   // no session yet
  bench.run(200);
  ASSERT_TRUE(bench.hostSends("guard watch 1"));
  ASSERT_TRUE(bench.unitSends("Watching \"Home\": WPA2, 2 transmitters"));
  ASSERT_TRUE(bench.hostSends("position", USER_NOW_AND_THEN));
  bench.run(200);
  EXPECT_EQ(Story({ "connected", "msg:Watching \"Home\": WPA2, 2 transmitters" }), bench.host_story);
  // (a message sent once goes out at once and may overtake one that waits its turn in the
  // queue: order is kept among the messages that must arrive, not between the two kinds)
  ASSERT_EQ(3u, bench.unit_story.size());
  EXPECT_EQ("connected", bench.unit_story[0]);
  EXPECT_EQ(Story({ "msg:guard watch 1", "msg:position" }),
            Story({ std::min(bench.unit_story[1], bench.unit_story[2]), std::max(bench.unit_story[1], bench.unit_story[2]) }));
  // the session's own message types are not the user's to send
  EXPECT_FALSE(bench.host->send(unitlink::MSG_HELLO, NULL, 0));
  EXPECT_FALSE(bench.unit->send(unitlink::TYPE_ACK, NULL, 0));
}

TEST(LinkSession, AnUnpluggedUnitIsNoticedWithinSecondsAndFoundAgain) {
  Bench bench;
  bench.startHost();
  bench.startUnit();
  bench.run(60000);   // a quiet minute: "still here" keeps the session up
  ASSERT_EQ(Story({ "connected" }), bench.host_story);
  ASSERT_EQ(Story({ "connected" }), bench.unit_story);

  bench.unplug(true);
  bench.run(1900);
  EXPECT_EQ(1u, bench.host_story.size());   // not yet: three seconds since the last word
  bench.run(1300);
  EXPECT_EQ(Story({ "connected", "lost" }), bench.host_story);
  EXPECT_EQ(Story({ "connected" }), bench.unit_story) << "the unit sits out a longer silence of the host";
  EXPECT_FALSE(bench.hostSends("det"));

  bench.unplug(false);
  bench.run(1500);
  EXPECT_EQ(Story({ "connected", "lost", "connected" }), bench.host_story);
  EXPECT_EQ(Story({ "connected", "lost", "connected" }), bench.unit_story);
  ASSERT_TRUE(bench.hostSends("det"));
  bench.run(100);
  EXPECT_EQ("msg:det", bench.unit_story.back());
}

TEST(LinkSession, AHostThatStoodStillForSecondsKeepsItsUnit) {
  Bench bench;
  bench.startHost();
  bench.startUnit();
  bench.run(2000);
  ASSERT_EQ(Story({ "connected" }), bench.host_story);

  // The host rewrites its contact file: seven seconds in which only the unit runs. It has
  // something to say meanwhile.
  std::unique_ptr<HostSession> busy_host = std::move(bench.host);
  bench.run(3000);
  ASSERT_TRUE(bench.unitSends("DRONE heard while the board was busy"));
  bench.run(4000);
  EXPECT_EQ(Story({ "connected" }), bench.unit_story) << "the unit waits";

  bench.host = std::move(busy_host);
  bench.run(1000);
  EXPECT_EQ(Story({ "connected", "msg:DRONE heard while the board was busy" }), bench.host_story);
  EXPECT_EQ(Story({ "connected" }), bench.unit_story);
  ASSERT_TRUE(bench.hostSends("det"));
  bench.run(100);
  EXPECT_EQ("msg:det", bench.unit_story.back());

  // a unit that really fell silent during such a pause is still noticed, three seconds after it
  busy_host = std::move(bench.host);
  bench.unit.reset();
  bench.unit_to_host.bytes.clear();
  bench.run(7000);
  bench.host = std::move(busy_host);
  bench.run(2500);
  EXPECT_EQ(2u, bench.host_story.size()) << "not yet";
  bench.run(1000);
  EXPECT_EQ("lost", bench.host_story.back());
}

TEST(LinkSession, AUnitGivesTheSessionUpAfterALongSilenceOfTheHost) {
  Bench bench;
  bench.startHost();
  bench.startUnit();
  bench.run(2000);
  bench.host_to_unit.cut = true;   // the wire from the host broke
  bench.run(unitlink::HOST_SILENCE_MILLIS - 1500);
  EXPECT_EQ(Story({ "connected" }), bench.unit_story);
  bench.run(2500);
  EXPECT_EQ(Story({ "connected", "lost" }), bench.unit_story);
}

TEST(LinkSession, AHostThatStoodStillLongerThanTheUnitWaitsStartsAnew) {
  Bench bench;
  bench.startHost();
  bench.startUnit();
  bench.run(2000);
  std::unique_ptr<HostSession> busy_host = std::move(bench.host);
  bench.run(unitlink::HOST_SILENCE_MILLIS + 2000);
  EXPECT_EQ(Story({ "connected", "lost" }), bench.unit_story);
  bench.host = std::move(busy_host);
  bench.run(2500);
  EXPECT_EQ(Story({ "connected", "lost", "connected" }), bench.host_story);
  EXPECT_EQ(Story({ "connected", "lost", "connected" }), bench.unit_story);
}

TEST(LinkSession, AUnitThatRestartsIsTakenBackInAFreshSession) {
  Bench bench;
  bench.startHost();
  bench.startUnit();
  bench.run(500);
  for (int i = 0; i < 3; i++) {
    bench.unitSends("alert " + std::to_string(i));
  }
  bench.run(100);
  ASSERT_EQ(4u, bench.host_story.size());

  bench.startUnit();   // power glitch on the unit: it knows nothing of the session
  bench.unit_story.clear();
  bench.hostSends("guard");   // the host does not know yet and goes on sending
  bench.run(4500);
  EXPECT_EQ(Story({ "connected", "msg:alert 0", "msg:alert 1", "msg:alert 2", "lost", "connected" }), bench.host_story);
  EXPECT_EQ(Story({ "connected" }), bench.unit_story);   // "guard" belonged to the old session: dropped

  // the new session numbers anew on both sides and nothing of the old one turns up in it
  bench.unitSends("alert after the restart");
  bench.hostSends("det");
  bench.run(200);
  EXPECT_EQ("msg:alert after the restart", bench.host_story.back());
  EXPECT_EQ(Story({ "connected", "msg:det" }), bench.unit_story);
}

TEST(LinkSession, AHostThatRestartsEndsTheUnitsSessionAndStartsANewOne) {
  for (uint8_t first_session : { (uint8_t)1, (uint8_t)40 }) {   // also when it names the same session again
    Bench bench;
    bench.startHost();
    bench.startUnit();
    bench.run(500);
    bench.unitSends("queued for the old host");
    bench.host_first_session = first_session;
    bench.startHost();   // the Heltec restarted
    bench.host_story.clear();
    bench.run(1500);
    EXPECT_EQ(Story({ "connected" }), bench.host_story) << (int)first_session;
    EXPECT_EQ(Story({ "connected", "lost", "connected" }), bench.unit_story) << (int)first_session;
    bench.unitSends("for the new host");
    bench.run(200);
    EXPECT_EQ(Story({ "connected", "msg:for the new host" }), bench.host_story) << (int)first_session;
  }
}

TEST(LinkSession, AUnitOfAnotherLinkVersionIsToldOnceAndNotUsed) {
  Bench bench;
  bench.startHost();
  bench.startUnit("0.9.0");
  // A hello of another version of the link, built by hand: the unit answers "not accepted",
  // as it does to a host it would not understand.
  uint8_t hello[] = { (uint8_t)(unitlink::LINK_VERSION + 1), 154, 0, '9', '.', '9' };
  uint8_t frame[unitlink::MAX_ENCODED_FRAME];
  size_t len = unitlink::encodeFrame(unitlink::MSG_HELLO, 0, 9, hello, sizeof(hello), frame, sizeof(frame));
  bench.host.reset();   // only the hand-made host speaks
  for (int i = 0; i < 5; i++) {
    bench.host_to_unit.put(frame, len);
    bench.run(1000);
  }
  EXPECT_TRUE(bench.unit_story.empty());        // the unit joins no session it would not understand
  EXPECT_FALSE(bench.unit->connected());

  // its answers reach a real host, which tells it once
  bench.host_to_unit.bytes.clear();
  Bytes answers(bench.unit_to_host.bytes.begin(), bench.unit_to_host.bytes.end());
  bench.unit_to_host.bytes.clear();
  bench.unit.reset();
  bench.startHost();
  bench.run(100);
  for (uint8_t byte : answers) {
    bench.unit_to_host.bytes.push_back(byte);
  }
  bench.run(5000);
  EXPECT_EQ(Story({ "incompatible" }), bench.host_story);
  EXPECT_FALSE(bench.host->connected());
  EXPECT_STREQ("0.9.0", bench.host->unitVersion());
  EXPECT_EQ(unitlink::LINK_VERSION, bench.host->unitLinkVersion());   // (this unit's own version of the link)
}

TEST(LinkSession, ABadLineStillGetsASessionAndKeepsIt) {
  Bench bench;
  bench.host_to_unit.flip_one_in = 400;
  bench.unit_to_host.flip_one_in = 400;
  bench.startHost();
  bench.startUnit();
  bench.run(10000);
  ASSERT_FALSE(bench.host_story.empty());
  EXPECT_EQ("connected", bench.host_story[0]);
  int sent = 0;
  for (int round = 0; round < 600; round++) {
    if (bench.unit->connected() && bench.unitSends("alert " + std::to_string(sent))) {
      sent++;
    }
    bench.run(100);
  }
  // whatever happened to the session on the way, every alert that was handed over within a
  // session that lasted arrived once and in order
  std::vector<int> got;
  for (const std::string& entry : bench.host_story) {
    if (entry.rfind("msg:alert ", 0) == 0) {
      got.push_back(std::stoi(entry.substr(10)));
    }
  }
  ASSERT_GT(got.size(), 500u);
  for (size_t i = 1; i < got.size(); i++) {
    EXPECT_GT(got[i], got[i - 1]);
  }
  size_t losses = 0;
  for (const std::string& entry : bench.host_story) {
    losses += entry == "lost" ? 1 : 0;
  }
  EXPECT_LE(losses, 2u);   // a line this bad costs resends, not the session
}

TEST(LinkSession, AFirstMessageThatArrivesWithTheSessionIsNotLost) {
  Bench bench;
  bench.startHost();
  bench.startUnit();
  // run the two by hand so that the host's "still here" after the answer is lost and its
  // first message is what tells the unit that the session is on
  for (int i = 0; i < 40 && bench.host_story.empty(); i++) {
    bench.now += 5;
    if (bench.host->poll(bench.now) == unitlink::SESSION_CONNECTED) {
      bench.host_story.push_back("connected");
      break;
    }
    while (bench.unit->poll(bench.now) != unitlink::SESSION_NOTHING) {
    }
  }
  ASSERT_EQ(Story({ "connected" }), bench.host_story);
  bench.host_to_unit.bytes.clear();   // the "still here" that followed the answer
  ASSERT_TRUE(bench.unit_story.empty());
  ASSERT_TRUE(bench.hostSends("first command"));
  bench.run(300);
  EXPECT_EQ(Story({ "connected", "msg:first command" }), bench.unit_story);
}

TEST(LinkSession, NoiseOnTheLineStartsNoSession) {
  Bench bench;
  bench.startUnit();
  std::mt19937 rng(4242);
  for (int i = 0; i < 300000; i++) {
    bench.host_to_unit.bytes.push_back((uint8_t)rng());
    if (i % 500 == 0) {
      bench.run(20);
    }
  }
  bench.run(5000);
  EXPECT_TRUE(bench.unit_story.empty());
  EXPECT_FALSE(bench.unit->connected());
}

/* ------------------------- commands, answers and alerts over the link ------------------------- */

namespace {

struct Said {
  std::string text;
  bool is_alert;
};

class ListeningSink : public cmdch::Sink {
public:
  std::vector<Said> said;
  void deliver(const char* message, bool is_alert) override { said.push_back({ message, is_alert }); }

  std::vector<std::string> texts() const {
    std::vector<std::string> all;
    for (const Said& entry : said) {
      all.push_back(entry.text);
    }
    return all;
  }
};

// Stands for a detection module. The same class is put on the Heltec ("local") and on the
// unit ("unit"), as the real modules are.
class DetectStandIn : public cmdch::Module {
public:
  explicit DetectStandIn(const char* where) : commands_taken(0), raise_alert(false), _where(where), _alerts(0) { }

  const char* name() const override { return "det"; }
  void help(cmdch::Reply& reply) override { reply.line("det - drone detection; det list"); }

  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override {
    if (strcmp(command, "det") != 0) {
      return false;
    }
    commands_taken++;
    if (strcmp(args, "list") == 0) {
      for (int i = 1; i <= 12; i++) {
        reply.printf("%d. TEST-DRONE-%04d (RID WiFi) rssi -%d, 1.%d km NE, seen %ds ago", i, i, 40 + i, i, i * 3);
      }
    } else if (strncmp(args, "echo ", 5) == 0) {
      reply.printf("echo: %s", args + 5);
    } else {
      reply.printf("detect ON (%s)", _where);
    }
    return true;
  }

  void loop(cmdch::CommandChannel& channel, uint32_t) override {
    if (raise_alert) {
      raise_alert = false;
      _alerts++;
      channel.alert("DRONE TEST-DRONE-0001 (RID WiFi) rssi -47 (%s)", _where);
    }
  }

  uint32_t alertCount() const override { return _alerts; }

  int commands_taken;
  bool raise_alert;

private:
  const char* _where;
  uint32_t _alerts;
};

class PingModule : public cmdch::Module {
public:
  const char* name() const override { return "system"; }
  void help(cmdch::Reply& reply) override { reply.line("ping - check the channel"); }
  bool handleCommand(const char* command, const char*, cmdch::Reply& reply) override {
    if (strcmp(command, "ping") != 0) {
      return false;
    }
    reply.line("pong");
    return true;
  }
};

const char* const HANDED_OVER[] = { "det", "guard" };

// A Heltec with its command channel and a unit with its own, joined by a serial line.
struct Rig {
  explicit Rig(uint16_t max_message_len = 154, size_t host_queue_size = 4096)
      : host_queue(host_queue_size),
        host_node(host_end, host_queue.data(), host_queue.size(), "0.6.0", max_message_len, 1, user),
        handed_over(host_node, HANDED_OVER, 2),
        host_channel(user, max_message_len),
        unit_node(unit_end, unit_queue, sizeof(unit_queue), "0.6.0"),
        unit_channel(unit_node.sink(), cmdch::MAX_MESSAGE_LEN) {
    host_channel.addModule(&ping);
    host_channel.addModule(&handed_over);   // before the module it stands in for
    host_channel.addModule(&local_detect);
    unit_channel.addModule(&unit_detect);
    unit_node.attach(unit_channel);
  }

  Wire host_to_unit;
  Wire unit_to_host;
  End host_end{ host_to_unit, unit_to_host };
  End unit_end{ unit_to_host, host_to_unit };
  ListeningSink user;                    // what the user sees in the app
  std::vector<uint8_t> host_queue;
  unitlink::HostNode host_node;
  unitlink::RemoteCommands handed_over;
  PingModule ping;
  DetectStandIn local_detect{ "local" };
  cmdch::CommandChannel host_channel;
  uint8_t unit_queue[16384];
  unitlink::UnitNode unit_node;
  DetectStandIn unit_detect{ "unit" };
  cmdch::CommandChannel unit_channel;
  bool unit_powered = true;
  Story host_story;
  Story unit_story;
  uint32_t now = 9000;

  static void note(Story& story, unitlink::NodeEvent event) {
    story.push_back(event == unitlink::NODE_CONNECTED ? "connected"
                    : event == unitlink::NODE_LOST    ? "lost"
                    : event == unitlink::NODE_REPORT  ? "report"
                                                      : "incompatible");
  }

  void run(uint32_t millis, uint32_t step = 5) {
    for (uint32_t passed = 0; passed < millis; passed += step) {
      now += step;
      for (unitlink::NodeEvent event = host_node.loop(now); event != unitlink::NODE_NOTHING; event = host_node.loop(now)) {
        note(host_story, event);
      }
      host_channel.loop(now);
      if (unit_powered) {
        for (unitlink::NodeEvent event = unit_node.loop(now); event != unitlink::NODE_NOTHING; event = unit_node.loop(now)) {
          note(unit_story, event);
        }
      }
    }
  }

  // the user types a command in the app; what came back within half a second
  std::vector<std::string> type(const std::string& command) {
    size_t before = user.said.size();
    host_channel.submit(command.c_str(), command.size());
    run(500);
    std::vector<std::string> answers;
    for (size_t i = before; i < user.said.size(); i++) {
      answers.push_back(user.said[i].text);
    }
    return answers;
  }
};

typedef std::vector<std::string> Lines;

}  // namespace

TEST(LinkCommands, WithoutAUnitTheBoardAnswersItself) {
  Rig rig;
  rig.unit_powered = false;
  rig.run(5000);
  EXPECT_EQ(Lines({ "detect ON (local)" }), rig.type("det"));
  EXPECT_EQ(Lines({ "pong" }), rig.type("ping"));
  EXPECT_EQ(1, rig.local_detect.commands_taken);
  EXPECT_TRUE(rig.host_story.empty());
}

TEST(LinkCommands, WithAUnitTheUnitAnswers) {
  Rig rig;
  rig.run(300);
  ASSERT_EQ(Story({ "connected" }), rig.host_story);
  EXPECT_EQ(Lines({ "detect ON (unit)" }), rig.type("det"));
  EXPECT_EQ(Lines({ "echo: Hello There" }), rig.type("det echo Hello There"));
  EXPECT_EQ(0, rig.local_detect.commands_taken);
  EXPECT_EQ(2, rig.unit_detect.commands_taken);
  EXPECT_FALSE(rig.user.said.back().is_alert);

  // as typed on a phone, and with the prefixes the channel accepts
  EXPECT_EQ(Lines({ "detect ON (unit)" }), rig.type("Det"));
  EXPECT_EQ(Lines({ "detect ON (unit)" }), rig.type("/det"));
  EXPECT_EQ(Lines({ "detect ON (unit)" }), rig.type("  !det  "));

  // what is not the detection's stays on the board
  EXPECT_EQ(Lines({ "pong" }), rig.type("ping"));
  EXPECT_EQ(Lines({ "Unknown command 'bogus'. Send 'help'." }), rig.type("bogus"));
  // 'help' is answered by the board: its modules list the same commands as the unit's
  Lines help = rig.type("help");
  ASSERT_EQ(1u, help.size());
  EXPECT_NE(std::string::npos, help[0].find("det - drone detection; det list"));
}

TEST(LinkCommands, AnAlertOfTheUnitReachesTheUserAsAnAlert) {
  Rig rig;
  rig.run(300);
  rig.unit_detect.raise_alert = true;
  rig.run(200);
  ASSERT_EQ(1u, rig.user.said.size());
  EXPECT_EQ("DRONE TEST-DRONE-0001 (RID WiFi) rssi -47 (unit)", rig.user.said[0].text);
  EXPECT_TRUE(rig.user.said[0].is_alert);
  EXPECT_EQ(1u, rig.host_node.alertsFromUnit());
  EXPECT_EQ(1u, rig.host_channel.alertCount());   // counted with the board's own, for 'status'

  rig.type("det");
  EXPECT_FALSE(rig.user.said.back().is_alert);
  EXPECT_EQ(1u, rig.host_node.alertsFromUnit());
}

TEST(LinkCommands, ALongAnswerIsPackedForTheHostAndKeepsItsOrder) {
  for (uint16_t max_len : { (uint16_t)154, (uint16_t)60 }) {
    Rig rig(max_len);
    rig.run(300);
    Lines answer = rig.type("det list");
    ASSERT_GT(answer.size(), 3u) << max_len;
    std::string joined;
    for (const std::string& message : answer) {
      EXPECT_LE(message.size(), (size_t)max_len);
      joined += message + "\n";
    }
    // what the same module answers on the board itself, packed the same way
    Rig alone(max_len);
    alone.unit_powered = false;
    alone.run(100);
    Lines local = alone.type("det list");
    EXPECT_EQ(local, answer) << max_len;
    EXPECT_NE(std::string::npos, joined.find("12. TEST-DRONE-0012"));
  }
}

TEST(LinkCommands, WhenTheUnitGoesTheBoardAnswersAgainAndTheOtherWayRound) {
  Rig rig;
  rig.run(300);
  EXPECT_EQ(Lines({ "detect ON (unit)" }), rig.type("det"));

  rig.unit_powered = false;        // unplugged
  rig.host_to_unit.cut = true;
  rig.run(4000);
  EXPECT_EQ(Story({ "connected", "lost" }), rig.host_story);
  EXPECT_EQ(Lines({ "detect ON (local)" }), rig.type("det"));

  rig.unit_powered = true;         // plugged in again
  rig.host_to_unit.cut = false;
  rig.run(5000);
  EXPECT_EQ(Story({ "connected", "lost", "connected" }), rig.host_story);
  EXPECT_EQ(Lines({ "detect ON (unit)" }), rig.type("det"));
}

TEST(LinkCommands, ACommandTypedJustAsTheUnitGoesIsNotAnsweredTwice) {
  Rig rig;
  rig.run(300);
  rig.unit_powered = false;        // the unit hangs: the board does not know yet
  Lines answers = rig.type("det");
  EXPECT_TRUE(answers.empty());    // handed over, no answer
  rig.run(4000);
  EXPECT_EQ(Story({ "connected", "lost" }), rig.host_story);
  // The command is gone with the session (the user sees no answer and sends it again);
  // it is not carried out later by a unit that comes back, nor by the board on its own.
  rig.unit_powered = true;
  rig.run(5000);
  EXPECT_TRUE(rig.user.said.empty());
  EXPECT_EQ(0, rig.unit_detect.commands_taken);
  EXPECT_EQ(0, rig.local_detect.commands_taken);
}

TEST(LinkCommands, AUnitThatDoesNotTakeCommandsFastEnoughIsToldToTheUser) {
  Rig rig(154, 64);                // room for only a few commands in the host's queue
  rig.run(300);
  rig.unit_powered = false;        // stops taking them
  int busy = 0;
  for (int i = 0; i < 12; i++) {
    rig.host_channel.submit("det echo 0123456789", 19);
    rig.host_channel.loop(rig.now);
  }
  for (const Said& entry : rig.user.said) {
    busy += entry.text == "Detector unit is busy: send the command again." ? 1 : 0;
  }
  EXPECT_GE(busy, 8);
  EXPECT_LT(busy, 12);             // the first few were queued
}

TEST(LinkCommands, ABadLineLosesNoCommandAndNoAnswer) {
  Rig rig;
  rig.host_to_unit.flip_one_in = 500;
  rig.unit_to_host.flip_one_in = 500;
  rig.run(5000);
  ASSERT_FALSE(rig.host_story.empty());
  int answered = 0;
  for (int i = 0; i < 100; i++) {
    std::string command = "det echo number " + std::to_string(i);
    Lines answers;
    rig.host_channel.submit(command.c_str(), command.size());
    size_t before = rig.user.said.size();
    for (int waited = 0; waited < 40 && rig.user.said.size() == before; waited++) {
      rig.run(100);
    }
    if (rig.user.said.size() > before) {
      ASSERT_EQ(before + 1, rig.user.said.size()) << i;
      EXPECT_EQ("echo: number " + std::to_string(i), rig.user.said.back().text);
      answered++;
    }
  }
  EXPECT_EQ(100, answered);
  EXPECT_EQ(100, rig.unit_detect.commands_taken);   // each carried out once
}

/* ------------------------- the stored files, position and time ------------------------- */

namespace {

// The file system of the Heltec.
class MemoryFiles : public det::BlobFiles {
public:
  std::map<std::string, Bytes> files;
  bool fail_writes = false;
  int writes = 0;

  size_t read(const char* path, uint8_t* dest, size_t max_len) override {
    auto found = files.find(path);
    if (found == files.end()) {
      return 0;
    }
    size_t len = found->second.size() < max_len ? found->second.size() : max_len;
    memcpy(dest, found->second.data(), len);
    return len;
  }
  bool write(const char* path, const uint8_t* src, size_t len) override {
    if (fail_writes) {
      return false;
    }
    writes++;
    files[path] = Bytes(src, src + len);
    return true;
  }
  bool remove(const char* path) override { return files.erase(path) > 0; }
};

// A radio that hears nothing but the test drone it is told to hear.
class QuietRadio : public det::ScanBackend {
public:
  bool can_start = true;
  int wifi_users = 0;   // the detector and the guard each switch it on for themselves
  bool ble_on = false;
  bool left_24 = false;   // another radio has the 2.4 GHz band
  std::deque<det::Frame> frames;

  bool listening() const { return wifi_users > 0 || ble_on; }

  bool startWifi() override {
    if (can_start) {
      wifi_users++;
    }
    return can_start;
  }
  void stopWifi() override {
    if (wifi_users > 0) {
      wifi_users--;
    }
  }
  bool startBle() override {
    ble_on = can_start;
    return can_start;
  }
  void stopBle() override { ble_on = false; }
  const char* wifiError() const override { return can_start ? "" : "no radio"; }
  const char* bleError() const override { return can_start ? "" : "no radio"; }
  void loop(uint32_t) override { }
  void readCounters(det::ScanCounters& dest) const override { dest = det::ScanCounters(); }
  void leave24GhzToAnother(bool on) override { left_24 = on; }
  bool pollFrame(det::Frame& dest) override {
    if (wifi_users == 0) {
      frames.clear();   // a radio that is off hears nothing
    }
    if (frames.empty()) {
      return false;
    }
    dest = frames.front();
    frames.pop_front();
    return true;
  }

  // A Remote ID beacon of the sample drone, under another name (20 characters) and address.
  void hearDrone(const std::string& id, uint8_t last_address_byte) {
    det::Frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.transport = det::TRANSPORT_WIFI;
    frame.rssi = -58;
    frame.channel = 6;
    frame.len = (uint16_t)sizeof(rid_samples::WIFI_BEACON);
    memcpy(frame.data, rid_samples::WIFI_BEACON, frame.len);
    for (size_t i = 0; i + 20 <= frame.len; i++) {
      if (memcmp(&frame.data[i], rid_samples::DRONE_ID, 20) == 0) {
        memcpy(&frame.data[i], id.data(), 20);
      }
    }
    frame.data[15] = last_address_byte;   // transmitter
    frame.data[21] = last_address_byte;   // network
    memcpy(frame.address, &frame.data[10], 6);
    frames.push_back(frame);
  }
};

const size_t GUARD_RECORD_SIZE = det::SEALED_HEADER_SIZE + guard::GUARD_CONTENT_SIZE;

// The files of unit_link/LinkModules.h.
const int MIRRORED = 6;
const size_t UNIT_FILES_MEMORY = 2 * det::STORE_RECORD_SIZE + 2 * GUARD_RECORD_SIZE + 2 * det::STATS_RECORD_SIZE;

struct MirrorList {
  unitlink::MirroredFile files[MIRRORED];
  MirrorList() {
    files[0] = { det::SealedStore::SLOT_PATHS[0], det::STORE_RECORD_SIZE, false };
    files[1] = { det::SealedStore::SLOT_PATHS[1], det::STORE_RECORD_SIZE, false };
    files[2] = { guard::SealedGuardStore::SLOT_PATHS[0], GUARD_RECORD_SIZE, false };
    files[3] = { guard::SealedGuardStore::SLOT_PATHS[1], GUARD_RECORD_SIZE, false };
    files[4] = { det::SealedStatsStore::SLOT_PATHS[0], det::STATS_RECORD_SIZE, true };
    files[5] = { det::SealedStatsStore::SLOT_PATHS[1], det::STATS_RECORD_SIZE, true };
  }
};

// What the guard of a board handed to the log.
class RecordingLog : public evlog::EventSink {
public:
  struct Entry {
    uint8_t kind;
    std::string text;
    uint32_t age_millis;
  };
  std::vector<Entry> entries;
  void record(uint8_t kind, const char* text, uint32_t age_millis) override {
    entries.push_back({ kind, text, age_millis });
  }
};

// The detection modules with their radio and their stores, as each of the two boards has
// them: the same code on both.
struct DetectionModules {
  // 'detector_radio', 'guard_radio': what the modules listen with instead of 'radio' (a unit
  // that also has the Heltec's radio: each module is a user of the pair of them).
  DetectionModules(det::BlobFiles& files, det::PositionSource& position, det::TimeSource& clock,
                   det::ScanBackend* detector_radio = nullptr, det::ScanBackend* guard_radio = nullptr,
                   uint32_t stats_millis = det::STATS_SAVE_MILLIS)
      : stats_work(det::STATS_STORE_WORK_SIZE),
        stats_store(files, stats_work.data(), stats_work.size()),
        guard_work(guard::GUARD_STORE_WORK_SIZE),
        guard_store(files, guard_work.data(), guard_work.size()),
        guard_module(guard_radio != nullptr ? *guard_radio : radio, guard_store),
        detector_work(det::STORE_WORK_SIZE),
        detector_store(files, detector_work.data(), detector_work.size()),
        tracks(det::TRACK_CAPACITY),
        tracker(tracks.data(), det::TRACK_CAPACITY),
        detector_module(detector_radio != nullptr ? *detector_radio : radio, detector_store, tracker, position,
                        clock) {
    switched[0] = &detector_module;   // the order both boards agree on
    switched[1] = &guard_module;
    detector_module.attachStats(stats_store, stats_millis);
    guard_module.attachStats(stats_store, clock, stats_millis);
  }

  // The sample drone transmits for a while; the modules run in between.
  template <typename RunFunction>
  void hearDroneFor(uint32_t millis, const std::string& id, uint8_t last_address_byte, RunFunction run) {
    for (uint32_t passed = 0; passed < millis; passed += 1000) {
      radio.hearDrone(id, last_address_byte);
      run(1000);
    }
  }

  QuietRadio radio;
  std::vector<uint8_t> stats_work;
  det::SealedStatsStore stats_store;
  std::vector<uint8_t> guard_work;
  guard::SealedGuardStore guard_store;
  guard::GuardModule guard_module;
  std::vector<uint8_t> detector_work;
  det::SealedStore detector_store;
  std::vector<det::Track> tracks;
  det::Tracker tracker;
  det::DetectorModule detector_module;
  cmdch::Module* switched[2];
};

// Everything on the unit's board: built anew when the unit is powered up.
struct UnitBoard {
  // 'two_radios': the unit's program puts the Heltec's radio to use beside its own (own_radio);
  // the modules listen with the pair of them.
  UnitBoard(unitlink::Port& port, const MirrorList& list, const unitlink::UnitReport* self_test = nullptr,
            bool two_radios = false)
      : memory(UNIT_FILES_MEMORY),
        queue(16384),
        mirror(list.files, MIRRORED, memory.data(), memory.size()),
        node(port, queue.data(), queue.size(), "0.6.0"),
        channel(node.sink(), cmdch::MAX_MESSAGE_LEN),
        frame_room(8),
        remote(frame_room.data(), (int)frame_room.size()),
        pair(own_radio, remote),
        share(pair),
        detector_user(share, 0x01, true),
        guard_user(share, 0x02, false),
        modules(mirror, context, context, two_radios ? &detector_user : nullptr,
                two_radios ? &guard_user : nullptr, det::STATS_SAVE_MILLIS_ON_UNIT),
        events(0x5EED0001) {
    if (two_radios) {
      node.attachRadio(remote);
    }
    modules.detector_module.attachEventLog(events.port(evlog::LOG_DETECTOR));
    modules.guard_module.attachEventLog(events.port(evlog::LOG_GUARD));
    node.attachEvents(events);
    channel.addModule(&modules.detector_module);
    channel.addModule(&modules.guard_module);
    node.attach(channel);
    node.attachFiles(mirror);
    node.attachContext(context);
    node.attachModules(modules.switched, 2);   // paused until the Heltec says who is to work
    if (self_test != nullptr) {
      node.setReport(*self_test);   // what it found when it tested itself at its start
    }
  }

  std::vector<uint8_t> memory;
  std::vector<uint8_t> queue;
  unitlink::MirrorUnit mirror;
  unitlink::UnitContext context;
  unitlink::UnitNode node;
  cmdch::CommandChannel channel;
  QuietRadio own_radio;   // (two radios) the unit's own one
  std::vector<det::Frame> frame_room;
  unitlink::RemoteRadio remote;
  unitlink::RadioPair pair;
  det::RadioShare share;
  det::RadioUser detector_user;
  det::RadioUser guard_user;
  DetectionModules modules;
  unitlink::EventRelay events;
};

// The Heltec with its files, its position and its clock, and a unit that can be powered,
// unplugged and replaced.
struct StoreRig : det::PositionSource, det::TimeSource {
  StoreRig()
      : scratch(det::STORE_RECORD_SIZE),
        host_queue(8192),
        mirror_host(host_files, list.files, MIRRORED, scratch.data(), scratch.size()),
        host_node(host_end, host_queue.data(), host_queue.size(), "0.6.0", 154, 1, user),
        handed_over(host_node, HANDED_OVER, 2),
        host_channel(user, 154),
        deferred(2 * det::STATS_RECORD_SIZE),
        intake() {
    mirror_host.setDeferredMemory(deferred.data(), deferred.size());
    intake.attach(evlog::LOG_DETECTOR, board_det_log);
    intake.attach(evlog::LOG_GUARD, board_log);
    host_node.attachEvents(intake);
    host_node.attachFiles(mirror_host);
    host_node.attachContext(*this, *this);
    host_channel.addModule(&handed_over);
    position.valid = false;
    position.lat_e7 = 0;
    position.lon_e7 = 0;
  }

  det::Position ownPosition() override { return position; }
  uint32_t epochSeconds() override { return clock_set ? clock_base + (now - clock_base_at) / 1000 : 0; }
  void setClock(uint32_t epoch) {
    clock_set = true;
    clock_base = epoch;
    clock_base_at = now;
  }

  void powerUnit() { unit.reset(new UnitBoard(unit_end, list)); }
  void unplugUnit() {
    unit.reset();
    host_to_unit.bytes.clear();
    unit_to_host.bytes.clear();
  }

  void run(uint32_t millis, uint32_t step = 5) {
    for (uint32_t passed = 0; passed < millis; passed += step) {
      now += step;
      for (unitlink::NodeEvent event = host_node.loop(now); event != unitlink::NODE_NOTHING; event = host_node.loop(now)) {
        Rig::note(host_story, event);
      }
      host_channel.loop(now);
      if (unit) {
        for (unitlink::NodeEvent event = unit->node.loop(now); event != unitlink::NODE_NOTHING;
             event = unit->node.loop(now)) {
          Rig::note(unit_story, event);
          if (event == unitlink::NODE_CONNECTED) {
            unit_synced_when_told = unit->mirror.synced();   // (the modules have read their settings by now)
          }
        }
      }
    }
  }

  Lines type(const std::string& command, uint32_t wait = 500) {
    size_t before = user.said.size();
    host_channel.submit(command.c_str(), command.size());
    run(wait);
    Lines answers;
    for (size_t i = before; i < user.said.size(); i++) {
      answers.push_back(user.said[i].text);
    }
    return answers;
  }

  // what a module on the Heltec itself would read from its files now
  // (looked up in a copy of the files: looking must not change them)
  guard::GuardSettings guardSettingsOnTheBoard() {
    std::vector<uint8_t> work(guard::GUARD_STORE_WORK_SIZE);
    MemoryFiles copy = host_files;
    guard::SealedGuardStore store(copy, work.data(), work.size());
    guard::GuardSettings settings;
    store.load(settings);
    return settings;
  }
  void storeGuardSettingsOnTheBoard(bool autostart) {
    std::vector<uint8_t> work(guard::GUARD_STORE_WORK_SIZE);
    guard::SealedGuardStore store(host_files, work.data(), work.size());
    guard::GuardSettings settings;
    settings.autostart = autostart;
    ASSERT_TRUE(store.save(settings));
  }

  MirrorList list;
  Wire host_to_unit;
  Wire unit_to_host;
  End host_end{ host_to_unit, unit_to_host };
  End unit_end{ unit_to_host, host_to_unit };
  ListeningSink user;
  MemoryFiles host_files;
  std::vector<uint8_t> scratch;
  std::vector<uint8_t> host_queue;
  unitlink::MirrorHost mirror_host;
  unitlink::HostNode host_node;
  unitlink::RemoteCommands handed_over;
  cmdch::CommandChannel host_channel;
  std::vector<uint8_t> deferred;
  RecordingLog board_log;
  RecordingLog board_det_log;   // the detector's log
  unitlink::EventIntake intake;
  std::unique_ptr<UnitBoard> unit;
  det::Position position;
  bool clock_set = false;
  uint32_t clock_base = 0;
  uint32_t clock_base_at = 0;
  Story host_story;
  Story unit_story;
  bool unit_synced_when_told = false;
  uint32_t now = 20000;
};

}  // namespace

TEST(LinkFiles, TheUnitStartsWithTheFilesOfTheBoard) {
  StoreRig rig;
  rig.storeGuardSettingsOnTheBoard(true);
  rig.powerUnit();
  rig.run(1000);
  ASSERT_EQ(Story({ "connected" }), rig.host_story);
  ASSERT_EQ(Story({ "connected" }), rig.unit_story);
  EXPECT_TRUE(rig.unit_synced_when_told);   // the unit is told only when the files are there
  Lines answer = rig.type("guard");
  ASSERT_EQ(1u, answer.size());
  EXPECT_EQ("guard OFF, autostart on", answer[0]);

  // a board without stored files: the unit starts with the defaults, as the board would
  StoreRig fresh;
  fresh.powerUnit();
  fresh.run(1000);
  EXPECT_EQ(Lines({ "guard OFF, autostart off" }), fresh.type("guard"));
}

TEST(LinkFiles, ACommandThatArrivesBeforeTheFilesWaitsForThem) {
  StoreRig rig;
  rig.storeGuardSettingsOnTheBoard(true);
  rig.powerUnit();
  while (rig.host_story.empty()) {
    rig.run(5);
  }
  ASSERT_TRUE(rig.unit_story.empty());   // the unit is not ready yet
  // typed in the very moment the unit is found: answered once the unit has read its settings
  EXPECT_EQ(Lines({ "guard OFF, autostart on" }), rig.type("guard", 1000));
}

TEST(LinkFiles, WhatTheUnitSavesIsStoredOnTheBoard) {
  StoreRig rig;
  rig.powerUnit();
  rig.run(1000);
  EXPECT_FALSE(rig.guardSettingsOnTheBoard().autostart);
  Lines answer = rig.type("guard autostart on");
  ASSERT_EQ(1u, answer.size());
  EXPECT_EQ(std::string::npos, answer[0].find("NOT saved")) << answer[0];
  EXPECT_TRUE(rig.guardSettingsOnTheBoard().autostart);
  EXPECT_EQ(0u, rig.mirror_host.writesFailed());

  // the files on the board are the unit's copy, byte for byte (the counters are held, see LinkStats)
  for (const unitlink::MirroredFile& file : rig.list.files) {
    if (file.deferred) {
      continue;
    }
    Bytes copy(file.capacity);
    copy.resize(rig.unit->mirror.read(file.path, copy.data(), copy.size()));
    auto on_board = rig.host_files.files.find(file.path);
    if (copy.empty()) {
      EXPECT_TRUE(on_board == rig.host_files.files.end()) << file.path;
    } else {
      ASSERT_TRUE(on_board != rig.host_files.files.end()) << file.path;
      EXPECT_EQ(copy, on_board->second) << file.path;
    }
  }
}

TEST(LinkFiles, WhenTheUnitIsGoneTheBoardHasWhatItSavedAndTheNextUnitGetsIt) {
  StoreRig rig;
  rig.powerUnit();
  rig.run(1000);
  rig.type("guard autostart on");
  rig.unplugUnit();
  rig.run(4000);
  ASSERT_EQ(Story({ "connected", "lost" }), rig.host_story);
  EXPECT_TRUE(rig.guardSettingsOnTheBoard().autostart);   // what the board's own module reads now

  rig.storeGuardSettingsOnTheBoard(false);   // changed on the board while it worked alone
  rig.powerUnit();                           // another unit is plugged in
  rig.run(2000);
  EXPECT_EQ(Lines({ "guard OFF, autostart off" }), rig.type("guard"));
}

TEST(LinkFiles, ALargeFileTravelsInPiecesAndIsStoredOnlyWhole) {
  ASSERT_GT(det::STORE_RECORD_SIZE, 3 * unitlink::FILE_CHUNK_SIZE);   // the detector's file: four pieces
  StoreRig rig;
  {
    std::vector<uint8_t> work(det::STORE_WORK_SIZE);   // the board's own detector saved its settings before
    det::SealedStore store(rig.host_files, work.data(), work.size());
    det::Settings settings;
    settings.update_secs = 30;
    ASSERT_TRUE(store.save(settings));
  }
  rig.powerUnit();
  rig.run(2000);
  ASSERT_EQ(Story({ "connected" }), rig.unit_story);
  det::Settings on_unit;
  ASSERT_TRUE(rig.unit->modules.detector_store.load(on_unit));
  EXPECT_EQ(30, on_unit.update_secs);

  // the unit saves; the line goes dead after a few pieces
  std::map<std::string, Bytes> before = rig.host_files.files;
  int writes_before = rig.host_files.writes;
  on_unit.update_secs = 120;
  ASSERT_TRUE(rig.unit->modules.detector_store.save(on_unit));
  rig.run(15);
  rig.unit_to_host.cut = true;
  rig.run(5000);
  EXPECT_EQ(writes_before, rig.host_files.writes);   // nothing half-written
  EXPECT_EQ(before, rig.host_files.files);

  // with the line in order the whole file arrives and the board reads the new setting
  rig.unit_to_host.cut = false;
  rig.unplugUnit();
  rig.powerUnit();
  rig.run(2000);
  ASSERT_TRUE(rig.unit->modules.detector_store.load(on_unit));
  EXPECT_EQ(30, on_unit.update_secs);   // (the save that was cut short is lost, the one before is in use)
  on_unit.update_secs = 600;
  ASSERT_TRUE(rig.unit->modules.detector_store.save(on_unit));
  rig.run(1000);
  EXPECT_EQ(writes_before + 1, rig.host_files.writes);
  std::vector<uint8_t> work(det::STORE_WORK_SIZE);
  det::SealedStore store(rig.host_files, work.data(), work.size());
  det::Settings on_board;
  ASSERT_TRUE(store.load(on_board));
  EXPECT_EQ(600, on_board.update_secs);
}

TEST(LinkFiles, AFileTheBoardCannotStoreIsToldToTheUser) {
  StoreRig rig;
  rig.host_files.fail_writes = true;   // the flash of the board is out of order
  rig.powerUnit();
  rig.run(1000);
  rig.type("guard autostart on", 1000);
  bool told = false;
  for (const Said& entry : rig.user.said) {
    if (entry.text == "Storage error on the main board: the last change was NOT saved") {
      told = true;
      EXPECT_TRUE(entry.is_alert);
    }
  }
  EXPECT_TRUE(told);
  EXPECT_GE(rig.mirror_host.writesFailed(), 1u);
  EXPECT_TRUE(rig.host_files.files.empty());
}

TEST(LinkFiles, AFileThatIsNotOnTheListIsNotTaken) {
  StoreRig rig;
  rig.powerUnit();
  rig.run(1000);
  std::map<std::string, Bytes> before = rig.host_files.files;
  uint8_t data[4] = { 1, 2, 3, 4 };
  EXPECT_FALSE(rig.unit->mirror.write("/contacts3", data, sizeof(data)));   // MeshCore's own: not the unit's business
  EXPECT_FALSE(rig.unit->mirror.remove("/contacts3"));
  EXPECT_EQ(0u, rig.unit->mirror.read("/contacts3", data, sizeof(data)));
  std::vector<uint8_t> too_long(GUARD_RECORD_SIZE + 1);
  EXPECT_FALSE(rig.unit->mirror.write(guard::SealedGuardStore::SLOT_PATHS[0], too_long.data(), too_long.size()));
  rig.run(500);
  EXPECT_EQ(before, rig.host_files.files);
  EXPECT_EQ(0u, rig.host_files.files.count("/contacts3"));

  // before the files have arrived nothing can be written either (it would not be kept)
  StoreRig early;
  early.powerUnit();
  EXPECT_FALSE(early.unit->mirror.write(guard::SealedGuardStore::SLOT_PATHS[0], data, sizeof(data)));
}

TEST(LinkFiles, RemovingAFileOnTheUnitRemovesItOnTheBoard) {
  StoreRig rig;
  rig.storeGuardSettingsOnTheBoard(true);
  ASSERT_FALSE(rig.host_files.files.empty());
  rig.powerUnit();
  rig.run(1000);
  for (const char* path : guard::SealedGuardStore::SLOT_PATHS) {
    rig.unit->mirror.remove(path);
  }
  rig.run(500);
  for (const char* path : guard::SealedGuardStore::SLOT_PATHS) {
    EXPECT_EQ(0u, rig.host_files.files.count(path)) << path;
  }
}

TEST(LinkContext, PositionAndTimeReachTheUnitAndFollowTheBoard) {
  StoreRig rig;
  rig.position.valid = true;
  rig.position.lat_e7 = 521234567;
  rig.position.lon_e7 = -210987654;
  rig.setClock(1796480000u);
  rig.powerUnit();
  rig.run(500);
  det::Position on_unit = rig.unit->context.ownPosition();
  EXPECT_TRUE(on_unit.valid);
  EXPECT_EQ(521234567, on_unit.lat_e7);
  EXPECT_EQ(-210987654, on_unit.lon_e7);
  EXPECT_NEAR((double)rig.epochSeconds(), (double)rig.unit->context.epochSeconds(), 1.0);

  rig.run(3000);   // between two issues the unit's clock runs on by itself
  EXPECT_NEAR((double)rig.epochSeconds(), (double)rig.unit->context.epochSeconds(), 1.0);

  rig.position.lat_e7 = 500000000;   // the board moved; the app set the clock
  rig.setClock(1800000000u);
  rig.run(unitlink::CONTEXT_MILLIS + 200);
  EXPECT_EQ(500000000, rig.unit->context.ownPosition().lat_e7);
  EXPECT_NEAR(1800000005.0, (double)rig.unit->context.epochSeconds(), 1.5);
}

TEST(LinkContext, WhatTheBoardDoesNotKnowTheUnitDoesNotInvent) {
  StoreRig rig;   // no position set, clock not set
  rig.powerUnit();
  rig.run(6000);
  EXPECT_FALSE(rig.unit->context.ownPosition().valid);
  EXPECT_EQ(0u, rig.unit->context.epochSeconds());

  // and what it knew is forgotten when the board is gone
  rig.position.valid = true;
  rig.setClock(1796480000u);
  rig.run(6000);
  EXPECT_TRUE(rig.unit->context.ownPosition().valid);
  rig.host_to_unit.cut = true;
  rig.run(unitlink::HOST_SILENCE_MILLIS + 1000);   // the unit waits that long for a silent board
  EXPECT_FALSE(rig.unit->context.ownPosition().valid);
  EXPECT_EQ(0u, rig.unit->context.epochSeconds());
}

/* ------------------------------ who works: the board or the unit ------------------------------ */

namespace {

// The Heltec as the firmware builds it - its own detection modules, their files, and the
// switch in front of them in the command channel - and a unit. By default the unit is
// soldered in and the Heltec holds its enable pin; with UNIT_PLUGGABLE it sits in a socket.
struct SwitchRig : det::PositionSource, det::TimeSource, unitlink::UnitPower, unitlink::UnitMemory {
  explicit SwitchRig(const unitlink::UnitPolicy& policy = unitlink::UNIT_FIXED)
      : scratch(det::STORE_RECORD_SIZE),
        host_queue(8192),
        mirror_host(host_files, list.files, MIRRORED, scratch.data(), scratch.size()),
        host_node(host_end, host_queue.data(), host_queue.size(), "0.6.0", 154, 1, user),
        board(host_files, *this, *this),
        unit_switch(host_node, HANDED_OVER, 2, policy),
        host_channel(user, 154),
        deferred(2 * det::STATS_RECORD_SIZE),
        intake() {
    mirror_host.setDeferredMemory(deferred.data(), deferred.size());
    intake.attach(evlog::LOG_DETECTOR, board_det_log);
    intake.attach(evlog::LOG_GUARD, board_log);
    host_node.attachEvents(intake);
    board.detector_module.attachEventLog(board_det_log);
    board.guard_module.attachEventLog(board_log);
    host_node.attachFiles(mirror_host);
    host_node.attachContext(*this, *this);
    host_node.attachModules(board.switched, 2);
    if (policy.give_up_after > 0) {
      unit_switch.attachPower(*this);
    }
    unit_switch.attachMemory(*this);
    host_channel.addModule(&unit_switch);   // runs the link; before the modules it stands in for
    host_channel.addModule(&board.detector_module);
    host_channel.addModule(&board.guard_module);
    position.valid = false;
    position.lat_e7 = 0;
    position.lon_e7 = 0;
  }

  det::Position ownPosition() override { return position; }
  uint32_t epochSeconds() override { return clock_base + (now - clock_base_at) / 1000; }

  // the firmware starts: the modules read their files
  void boot() {
    board.detector_module.begin();
    board.guard_module.begin();
  }

  // the unit's enable pin, as the Heltec drives it
  void enable(bool on) override {
    if (on == enabled) {
      return;
    }
    enabled = on;
    if (!on) {
      pulled_low++;
      stopUnit();
    } else if (fitted && !dead) {
      startUnit();   // a restart cures a unit that hung
    }
  }
  void lineNotNeeded() override { line_given_back++; }
  bool unitExpected() override { return remembered; }
  void rememberUnit(bool expected) override {
    remembered = expected;
    memory_writes++;
  }

  // a unit is fitted (and starts, when its enable pin lets it), or taken out
  void powerUnit() {
    fitted = true;
    dead = false;
    if (enabled) {
      startUnit();
    }
  }
  void unplugUnit() {
    fitted = false;
    stopUnit();
  }
  void startUnit() {
    unit.reset(new UnitBoard(unit_end, list, self_test_set ? &self_test : nullptr, unit_two_radios));
    unit->node.setBuild(unit_build.data());
    hung = false;
    unit_started_at = now;
  }
  void stopUnit() {
    unit.reset();
    host_to_unit.bytes.clear();
    unit_to_host.bytes.clear();
  }

  void run(uint32_t millis, uint32_t step = 5) {
    for (uint32_t passed = 0; passed < millis; passed += step) {
      now += step;
      host_channel.loop(now);
      if (unit && hangs_after > 0 && now - unit_started_at >= hangs_after) {
        hung = true;   // its program stops: it neither works nor talks
      }
      if (unit && !hung) {
        while (unit->node.loop(now) != unitlink::NODE_NOTHING) {
        }
      }
    }
  }

  Lines type(const std::string& command, uint32_t wait = 500) {
    size_t before = user.said.size();
    host_channel.submit(command.c_str(), command.size());
    run(wait);
    Lines answers;
    for (size_t i = before; i < user.said.size(); i++) {
      if (!user.said[i].is_alert) {
        answers.push_back(user.said[i].text);
      }
    }
    return answers;
  }

  // the messages nobody asked for, from the given one on
  Lines alertsSince(size_t first) const {
    Lines alerts;
    for (size_t i = first; i < user.said.size(); i++) {
      if (user.said[i].is_alert) {
        alerts.push_back(user.said[i].text);
      }
    }
    return alerts;
  }

  std::string unitLine() const {
    char line[120];
    unit_switch.describe(line, sizeof(line));
    return line;
  }

  // the firmware of both boards knows how the unit uses the Heltec's radio (LinkRadio.h)
  void lendTheBoardsRadio() {
    host_node.attachRadio(radio_server);
    unit_two_radios = true;
  }

  // one session of the given length, ended by pulling the plug
  void unitFor(uint32_t millis) {
    powerUnit();
    run(millis);
    unplugUnit();
    run(4000);
  }

  MirrorList list;
  Wire host_to_unit;
  Wire unit_to_host;
  End host_end{ host_to_unit, unit_to_host };
  End unit_end{ unit_to_host, host_to_unit };
  ListeningSink user;
  MemoryFiles host_files;
  std::vector<uint8_t> scratch;
  std::vector<uint8_t> host_queue;
  unitlink::MirrorHost mirror_host;
  unitlink::HostNode host_node;
  DetectionModules board;
  unitlink::RadioServer radio_server{ board.radio, board.radio };   // (used after lendTheBoardsRadio())
  bool unit_two_radios = false;
  unitlink::UnitSwitch unit_switch;
  cmdch::CommandChannel host_channel;
  std::vector<uint8_t> deferred;
  RecordingLog board_log;   // the guard's log the Heltec keeps: its own guard and the unit's log here
  RecordingLog board_det_log;   // the detector's log
  unitlink::EventIntake intake;
  std::unique_ptr<UnitBoard> unit;
  bool enabled = true;         // the level of the unit's enable pin (pulled up while nobody drives it)
  int pulled_low = 0;
  int line_given_back = 0;     // the Heltec said it does not need the line any more
  bool fitted = false;
  bool hung = false;
  bool dead = false;           // does not start any more
  uint32_t hangs_after = 0;    // the unit's program stops this long after each start; 0: it does not
  uint32_t unit_started_at = 0;
  bool remembered = false;     // what the Heltec keeps across its restarts
  std::vector<uint8_t> unit_build = std::vector<uint8_t>(unitlink::BUILD_ID_SIZE, 0);   // of the unit's program
  int memory_writes = 0;
  bool self_test_set = false;
  unitlink::UnitReport self_test = { unitlink::UNIT_RESET_POWER_ON, 0, 8192 };
  det::Position position;
  uint32_t clock_base = 1796480000u;   // the board's clock is set
  uint32_t clock_base_at = 0;
  uint32_t now = 30000;
};

const char CONNECTED_NOTICE[] = "Detector unit connected (0.6.0): detection runs on the unit";
const char LOST_NOTICE[] = "Detector unit lost: detection continues on this board";
const char DETECT_STARTED[] = "Detect started: wifi scanning, ble scanning";

bool contains(const Lines& lines, const std::string& part) {
  for (const std::string& line : lines) {
    if (line.find(part) != std::string::npos) {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST(LinkSwitch, WithoutAUnitTheBoardWorksAsItAlwaysDid) {
  SwitchRig rig;
  {
    std::vector<uint8_t> work(guard::GUARD_STORE_WORK_SIZE);
    guard::SealedGuardStore store(rig.host_files, work.data(), work.size());
    guard::GuardSettings settings;
    settings.autostart = true;
    ASSERT_TRUE(store.save(settings));
  }
  rig.boot();
  rig.run(unitlink::UNIT_FIXED.first_search_millis - 500);
  EXPECT_TRUE(rig.unit_switch.lookingForUnit());   // so far it has been calling for one
  EXPECT_EQ(0, rig.line_given_back);

  // ... for a few seconds after its start; then it has none, and that is that: the search
  // is over before the board's own modules start
  ASSERT_LT(unitlink::UNIT_FIXED.first_search_millis + 2000, guard::GUARD_AUTOSTART_DELAY_MILLIS);
  rig.run(1000);
  EXPECT_FALSE(rig.unit_switch.lookingForUnit());
  EXPECT_EQ(1, rig.line_given_back);
  EXPECT_FALSE(rig.board.guard_module.isRunning());
  rig.run(guard::GUARD_AUTOSTART_DELAY_MILLIS);
  EXPECT_EQ(Lines({ "Guard started after reboot" }), rig.alertsSince(0));
  EXPECT_TRUE(rig.board.guard_module.isRunning());
  EXPECT_EQ(Lines({ "Detect ON: wifi scanning, ble scanning" }), rig.type("det on"));
  EXPECT_EQ("unit: none", rig.unitLine());
  EXPECT_EQ(0u, rig.unit_switch.connections());
  size_t called = rig.host_to_unit.bytes.size();
  rig.run(10000);
  EXPECT_EQ(called, rig.host_to_unit.bytes.size());   // not a byte goes out any more
  EXPECT_EQ(1u, rig.alertsSince(0).size());           // and nothing was said about it
  EXPECT_EQ(0, rig.pulled_low);
  EXPECT_EQ(0, rig.memory_writes);
  EXPECT_FALSE(contains(rig.type("help"), "unit"));
  EXPECT_EQ(Lines({ "unit: none" }), rig.type("unit"));

  rig.powerUnit();   // a unit fitted now is found at the next start of the board
  rig.run(5000);
  EXPECT_EQ(0u, rig.unit_switch.connections());
  EXPECT_TRUE(rig.board.detector_module.isRunning());
}

TEST(LinkSwitch, TheStateLineForStatusLooksTheSameWhereverTheWorkIs) {
  SwitchRig rig;
  rig.boot();
  rig.type("det on");
  char states[64];
  rig.host_channel.describeStates(states, sizeof(states));
  EXPECT_STREQ("det ON, guard OFF", states);

  rig.powerUnit();
  rig.run(3000);
  ASSERT_TRUE(rig.board.detector_module.isPaused());
  rig.host_channel.describeStates(states, sizeof(states));
  EXPECT_STREQ("det ON, guard OFF", states) << "told by the unit now";

  rig.type("guard on", 1500);   // carried out on the unit, which reports its state at once
  rig.host_channel.describeStates(states, sizeof(states));
  EXPECT_STREQ("det ON, guard ON", states);

  rig.unplugUnit();
  rig.run(4000);
  ASSERT_FALSE(rig.board.detector_module.isPaused());
  rig.host_channel.describeStates(states, sizeof(states));
  EXPECT_STREQ("det ON, guard ON", states) << "the board's own modules again";
}

TEST(LinkSwitch, AUnitTakesTheWorkOverAndTheBoardTakesItBack) {
  SwitchRig rig;
  rig.boot();
  rig.type("det on");
  rig.type("guard on");
  ASSERT_TRUE(rig.board.radio.listening());

  size_t before = rig.user.said.size();
  rig.powerUnit();
  rig.run(3000);
  EXPECT_EQ(Lines({ CONNECTED_NOTICE, DETECT_STARTED, "Guard started" }), rig.alertsSince(before));
  EXPECT_FALSE(rig.board.radio.listening());   // the board's radio is free
  EXPECT_TRUE(rig.board.detector_module.isPaused());
  EXPECT_TRUE(rig.board.guard_module.isPaused());
  EXPECT_TRUE(rig.unit->modules.detector_module.isRunning());
  EXPECT_TRUE(rig.unit->modules.guard_module.isRunning());
  EXPECT_EQ(2, rig.unit->modules.radio.wifi_users);

  // the commands are the unit's now
  Lines answer = rig.type("det");
  ASSERT_FALSE(answer.empty());
  EXPECT_EQ(0u, answer[0].rfind("detect ON, autostart off, running ", 0)) << answer[0];
  EXPECT_EQ(Lines({ "Detect is already ON" }), rig.type("det on"));

  before = rig.user.said.size();
  rig.unplugUnit();
  rig.run(5000);
  EXPECT_EQ(Lines({ LOST_NOTICE, DETECT_STARTED, "Guard started" }), rig.alertsSince(before));
  EXPECT_TRUE(rig.board.detector_module.isRunning());
  EXPECT_TRUE(rig.board.guard_module.isRunning());
  EXPECT_EQ(2, rig.board.radio.wifi_users);
  answer = rig.type("guard");
  ASSERT_FALSE(answer.empty());
  EXPECT_EQ(0u, answer[0].rfind("guard ON, autostart off, running ", 0)) << answer[0];
}

TEST(LinkSwitch, WhatWasOffStaysOffAndWhatTheUserDidOnTheUnitCounts) {
  SwitchRig rig;
  rig.boot();
  rig.type("guard on");   // the detector stays off

  size_t before = rig.user.said.size();
  rig.powerUnit();
  rig.run(3000);
  EXPECT_EQ(Lines({ CONNECTED_NOTICE, "Guard started" }), rig.alertsSince(before));
  EXPECT_FALSE(rig.unit->modules.detector_module.isRunning());
  EXPECT_TRUE(rig.unit->modules.guard_module.isRunning());

  // on the unit the user turns it round
  EXPECT_EQ(Lines({ "Guard OFF" }), rig.type("guard off"));
  EXPECT_EQ(Lines({ "Detect ON: wifi scanning, ble scanning" }), rig.type("det on"));

  before = rig.user.said.size();
  rig.unplugUnit();
  rig.run(5000);
  EXPECT_EQ(Lines({ LOST_NOTICE, DETECT_STARTED }), rig.alertsSince(before));
  EXPECT_TRUE(rig.board.detector_module.isRunning());
  EXPECT_FALSE(rig.board.guard_module.isRunning());

  // nothing at work at all: the notices come, nothing starts
  rig.type("det off");
  before = rig.user.said.size();
  rig.powerUnit();
  rig.run(3000);
  rig.unplugUnit();
  rig.run(5000);
  EXPECT_EQ(Lines({ CONNECTED_NOTICE, LOST_NOTICE }), rig.alertsSince(before));
  EXPECT_FALSE(rig.board.radio.listening());
}

TEST(LinkSwitch, ACommandGivenJustBeforeTheUnitGoesStillCounts) {
  SwitchRig rig;
  rig.boot();
  rig.type("det on");
  rig.powerUnit();
  rig.run(3000);
  ASSERT_TRUE(rig.unit->modules.detector_module.isRunning());

  EXPECT_EQ(Lines({ "Detect OFF" }), rig.type("det off", 100));   // the unit says so at once, not a second later
  rig.unplugUnit();
  rig.run(5000);
  EXPECT_FALSE(rig.board.detector_module.isRunning());
  EXPECT_FALSE(rig.board.radio.listening());
}

TEST(LinkSwitch, AfterARestartOfTheBoardItsSettingsDecideAndTheUnitStarts) {
  SwitchRig rig;
  {
    std::vector<uint8_t> work(guard::GUARD_STORE_WORK_SIZE);
    guard::SealedGuardStore store(rig.host_files, work.data(), work.size());
    guard::GuardSettings settings;
    settings.autostart = true;
    ASSERT_TRUE(store.save(settings));
  }
  rig.boot();        // the board starts with the unit plugged in:
  rig.powerUnit();   // the unit is found before the board's own delayed start
  rig.run(3000);
  EXPECT_EQ(Lines({ CONNECTED_NOTICE, "Guard started" }), rig.alertsSince(0));
  EXPECT_TRUE(rig.unit->modules.guard_module.isRunning());
  EXPECT_FALSE(rig.unit->modules.detector_module.isRunning());   // its autostart is off

  rig.run(2 * guard::GUARD_AUTOSTART_DELAY_MILLIS);   // the board's own start does not come on top
  EXPECT_EQ(2u, rig.alertsSince(0).size());
  EXPECT_FALSE(rig.board.radio.listening());
}

TEST(LinkSwitch, SettingsChangedOnOneBoardAreTheOthersAfterTheSwitch) {
  SwitchRig rig;
  rig.boot();
  rig.powerUnit();
  rig.run(3000);
  ASSERT_EQ(1u, rig.type("det update 120").size());
  ASSERT_EQ(1u, rig.type("guard autostart on").size());
  EXPECT_NE(120, rig.board.detector_module.settings().update_secs);   // (the board's modules are asleep)

  size_t before = rig.user.said.size();
  rig.unplugUnit();
  rig.run(5000);
  EXPECT_EQ(120, rig.board.detector_module.settings().update_secs);
  EXPECT_TRUE(rig.board.guard_module.settings().autostart);
  // autostart is about a restart: taking the work back starts nothing that was not at work
  EXPECT_EQ(Lines({ LOST_NOTICE }), rig.alertsSince(before));
  EXPECT_FALSE(rig.board.guard_module.isRunning());

  // and the other way round
  ASSERT_EQ(1u, rig.type("det update 300").size());
  ASSERT_EQ(1u, rig.type("guard autostart off").size());
  rig.powerUnit();
  rig.run(3000);
  EXPECT_EQ(300, rig.unit->modules.detector_module.settings().update_secs);
  EXPECT_FALSE(rig.unit->modules.guard_module.settings().autostart);
}

TEST(LinkSwitch, TheDetectionsOfBothBoardsGoToTheLogOfTheBoard) {
  SwitchRig rig;
  rig.boot();
  rig.type("det on");
  auto run = [&rig](uint32_t millis) { rig.run(millis); };
  auto logged = [&rig](uint8_t kind, const std::string& part) {
    int found = 0;
    for (const RecordingLog::Entry& entry : rig.board_det_log.entries) {
      if (entry.kind == kind && entry.text.find(part) != std::string::npos) {
        found++;
      }
    }
    return found;
  };

  // a drone heard by the board
  rig.board.hearDroneFor(4000, "TEST-DRONE-ON-BOARD1", 0x11, run);
  ASSERT_TRUE(contains(rig.alertsSince(0), "DRONE TEST-DRONE-ON-BOARD1"));
  EXPECT_EQ(1, logged(evlog::EVENT_BEGINS, "DRONE TEST-DRONE-ON-BOARD1"));
  EXPECT_EQ(1u, rig.host_channel.alertCount());

  // the unit takes over: the drone the board still hears is not followed further there
  rig.powerUnit();
  rig.run(3000);
  EXPECT_EQ(1, logged(evlog::EVENT_INTERRUPTED, "(not followed further: the work moved to the other board)"));

  // a drone heard by the unit: the alert reaches the user, counts as one, and is in the board's log
  size_t before = rig.user.said.size();
  rig.unit->modules.hearDroneFor(4000, "TEST-DRONE-ON-UNIT-1", 0x22, run);
  EXPECT_TRUE(contains(rig.alertsSince(before), "DRONE TEST-DRONE-ON-UNIT-1"));
  EXPECT_EQ(1u, rig.host_node.alertsFromUnit());   // (its "started" notices are no alerts)
  EXPECT_EQ(2u, rig.host_channel.alertCount());
  rig.run(1000);
  EXPECT_EQ(1, logged(evlog::EVENT_BEGINS, "DRONE TEST-DRONE-ON-UNIT-1"));

  // the unit goes: what it counted is not forgotten with it
  rig.run(3000);
  rig.unplugUnit();
  rig.run(5000);
  EXPECT_EQ(2u, rig.host_channel.alertCount());
  EXPECT_EQ(0u, rig.mirror_host.writesFailed());
}

TEST(LinkSwitch, AUnitWhoseRadioFailsSaysSoAndTheBoardStillTakesTheWorkBack) {
  SwitchRig rig;
  rig.boot();
  rig.type("det on");
  rig.powerUnit();
  rig.unit->modules.radio.can_start = false;
  size_t before = rig.user.said.size();
  rig.run(3000);
  EXPECT_EQ(Lines({ CONNECTED_NOTICE,
                    "Detect start FAILED: wifi unavailable (no radio), ble unavailable (no radio)" }),
            rig.alertsSince(before));

  // the user wanted detection: the board goes on with it
  rig.unplugUnit();
  rig.run(5000);
  EXPECT_TRUE(rig.board.detector_module.isRunning());
}

TEST(LinkSwitch, AUnitInASocketThatKeepsComingAndGoingIsLeftAloneForAWhile) {
  SwitchRig rig(unitlink::UNIT_PLUGGABLE);
  rig.boot();
  rig.type("det on");

  size_t before = rig.user.said.size();
  rig.unitFor(2000);   // the first short session: could be a single slip
  EXPECT_TRUE(contains(rig.alertsSince(before), LOST_NOTICE));
  rig.powerUnit();
  rig.run(2000);
  EXPECT_EQ(2u, rig.unit_switch.connections());   // taken back at once

  before = rig.user.said.size();
  rig.unplugUnit();    // the second in a row
  rig.run(4000);
  EXPECT_TRUE(contains(rig.alertsSince(before),
                       "Detector unit lost again: detection continues on this board, the unit is tried again in 30 s"));
  EXPECT_TRUE(rig.board.detector_module.isRunning());   // the board works meanwhile
  EXPECT_NE(std::string::npos, rig.unitLine().find("tried again in 2")) << rig.unitLine();

  rig.powerUnit();     // it is back, and has to wait
  rig.run(20000);
  EXPECT_EQ(2u, rig.unit_switch.connections());
  EXPECT_TRUE(rig.board.detector_module.isRunning());
  rig.run(12000);
  EXPECT_EQ(3u, rig.unit_switch.connections());
  EXPECT_TRUE(rig.unit->modules.detector_module.isRunning());

  before = rig.user.said.size();
  rig.unplugUnit();    // the third: twice the wait
  rig.run(4000);
  EXPECT_TRUE(contains(rig.alertsSince(before), "the unit is tried again in 60 s"));

  // a session that holds makes it a good unit again
  rig.powerUnit();
  rig.run(62000);
  ASSERT_EQ(4u, rig.unit_switch.connections());
  rig.run(unitlink::UNIT_STABLE_MILLIS);
  before = rig.user.said.size();
  rig.unplugUnit();
  rig.run(4000);
  EXPECT_TRUE(contains(rig.alertsSince(before), LOST_NOTICE));
  rig.powerUnit();
  rig.run(2000);
  EXPECT_EQ(5u, rig.unit_switch.connections());
  EXPECT_EQ(4u, rig.unit_switch.losses());
}

TEST(LinkSwitch, AUnitOfAnotherLinkVersionIsNamedOnceAndTheBoardGoesOnWorking) {
  SwitchRig rig;
  rig.boot();
  rig.type("det on");

  // the answer of a unit that speaks the next version of the link, built by hand
  uint8_t answer[] = { (uint8_t)(unitlink::LINK_VERSION + 1), 0, 9, 9, 9, 9, 9, 9, 9, 9, '0', '.', '9', '.', '0' };
  uint8_t frame[unitlink::MAX_ENCODED_FRAME];
  size_t len = unitlink::encodeFrame(unitlink::MSG_HELLO_ACK, 0, 1, answer, sizeof(answer), frame, sizeof(frame));
  size_t before = rig.user.said.size();
  for (int i = 0; i < 5; i++) {
    rig.unit_to_host.put(frame, len);
    rig.run(1000);
  }
  EXPECT_EQ(Lines({ "Detector unit NOT used: its link version is 3, this board's is 2 (unit firmware 0.9.0). "
                    "Update the older of the two." }),
            rig.alertsSince(before));
  EXPECT_EQ("unit: NOT used, link version 3 (here 2)", rig.unitLine());
  EXPECT_TRUE(rig.board.detector_module.isRunning());
  EXPECT_FALSE(rig.board.detector_module.isPaused());
}

TEST(LinkSwitch, TheLineForStatusTellsWhereTheUnitIs) {
  SwitchRig rig;
  rig.boot();
  rig.type("det on");   // (a unit with nothing to do would be switched off meanwhile)
  EXPECT_EQ("unit: none", rig.unitLine());
  rig.powerUnit();
  rig.run(1500);
  ASSERT_EQ(1u, rig.unit_switch.connections());
  rig.run(65000);
  EXPECT_EQ(0u, rig.unitLine().rfind("unit: 0.6.0, connected 1m 0", 0)) << rig.unitLine();
  rig.unplugUnit();
  rig.run(13000);
  EXPECT_EQ(0u, rig.unitLine().rfind("unit: lost 1", 0)) << rig.unitLine();
  EXPECT_NE(std::string::npos, rig.unitLine().find("s ago, losses: 1")) << rig.unitLine();
}

TEST(LinkSwitch, ABadLineMovesTheWorkWithoutLosingTheState) {
  SwitchRig rig;
  rig.host_to_unit.flip_one_in = 400;
  rig.unit_to_host.drop_one_in = 500;
  rig.boot();
  rig.type("det on");
  rig.type("guard on");
  rig.powerUnit();
  rig.run(8000);
  ASSERT_EQ(1u, rig.unit_switch.connections());
  EXPECT_TRUE(rig.unit->modules.detector_module.isRunning());
  EXPECT_TRUE(rig.unit->modules.guard_module.isRunning());
  EXPECT_FALSE(rig.board.radio.listening());
  rig.run(30000);
  EXPECT_EQ(0u, rig.unit_switch.losses());   // and the session holds
}

/* ------------------------- a unit that is soldered in: there, missing, hung ------------------------- */

TEST(LinkSwitch, TheFirstUnitIsRememberedOnce) {
  SwitchRig rig;
  rig.boot();
  rig.powerUnit();
  rig.run(3000);
  ASSERT_EQ(1u, rig.unit_switch.connections());
  EXPECT_TRUE(rig.remembered);
  EXPECT_EQ(1, rig.memory_writes);
  EXPECT_TRUE(contains(rig.type("help"), "unit - detector unit state; unit forget"));
  EXPECT_EQ(Lines({ "The detector unit is connected: nothing to forget" }), rig.type("unit forget"));
  EXPECT_EQ(Lines({ "Usage: unit | unit forget" }), rig.type("unit off"));

  rig.unplugUnit();
  rig.run(5000);
  rig.powerUnit();
  rig.run(3000);
  ASSERT_EQ(2u, rig.unit_switch.connections());
  EXPECT_EQ(1, rig.memory_writes);   // nothing is written again
}

TEST(LinkSwitch, AUnitThatWasThereBeforeAndDoesNotAnswerIsMissed) {
  SwitchRig rig;
  rig.remembered = true;   // this board has worked with a unit
  rig.boot();
  rig.type("det on");
  EXPECT_EQ("unit: not answering yet", rig.unitLine());

  rig.run(3 * unitlink::UNIT_FIXED.search_millis + 1000);
  EXPECT_EQ(Lines({ "Detector unit does not answer: detection runs on this board. "
                    "If the unit was removed: unit forget" }),
            rig.alertsSince(0));
  EXPECT_EQ(2u, rig.unit_switch.restarts());   // it was restarted by its enable pin, twice
  EXPECT_FALSE(rig.enabled);                   // and is held in reset now
  EXPECT_FALSE(rig.unit_switch.lookingForUnit());
  EXPECT_EQ("unit: does NOT answer", rig.unitLine());
  EXPECT_TRUE(rig.board.detector_module.isRunning());   // the board worked all the while

  // the unit was taken out for good
  EXPECT_EQ(Lines({ "Detector unit forgotten: it is not missed at the next start" }), rig.type("UNIT Forget"));
  EXPECT_FALSE(rig.remembered);
  EXPECT_EQ(Lines({ "unit: none" }), rig.type("unit"));
}

TEST(LinkSwitch, AUnitThatHangsIsRestartedByItsEnablePinAndTakesTheWorkAgain) {
  SwitchRig rig;
  rig.boot();
  rig.type("det on");
  rig.powerUnit();
  rig.run(3000);
  ASSERT_TRUE(rig.unit->modules.detector_module.isRunning());

  size_t before = rig.user.said.size();
  rig.hung = true;   // its program stops
  rig.run(4000);
  EXPECT_TRUE(rig.board.detector_module.isRunning());   // three seconds of silence: the board works
  EXPECT_EQ(0, rig.pulled_low);                         // the unit still has its moment to come back by itself
  rig.run(6000);
  EXPECT_EQ(1, rig.pulled_low);
  EXPECT_TRUE(rig.enabled);
  EXPECT_EQ(2u, rig.unit_switch.connections());
  EXPECT_EQ(Lines({ LOST_NOTICE, DETECT_STARTED, CONNECTED_NOTICE, DETECT_STARTED }), rig.alertsSince(before));
  EXPECT_TRUE(rig.unit->modules.detector_module.isRunning());
  EXPECT_FALSE(rig.board.radio.listening());
}

TEST(LinkSwitch, AUnitThatCrashedAndCameBackByItselfTellsWhy) {
  SwitchRig rig;
  rig.self_test_set = true;
  rig.boot();
  rig.powerUnit();
  rig.run(3000);
  EXPECT_EQ(Lines({ CONNECTED_NOTICE }), rig.alertsSince(0));   // a self-test without findings is no news
  Lines state = rig.type("unit");
  ASSERT_EQ(1u, state.size());
  EXPECT_EQ(0u, state[0].rfind("unit: 0.6.0, connected ", 0)) << state[0];
  EXPECT_NE(std::string::npos, state[0].find("\nself-test OK, last restart: power on, psram 8192 k")) << state[0];

  size_t before = rig.user.said.size();
  rig.self_test.reset_reason = unitlink::UNIT_RESET_PANIC;
  rig.stopUnit();    // its program crashes
  rig.startUnit();   // and the chip starts it anew
  rig.run(6000);
  EXPECT_EQ(Lines({ LOST_NOTICE, CONNECTED_NOTICE,
                    "Detector unit reports: self-test OK, last restart: crash, psram 8192 k" }),
            rig.alertsSince(before));
  EXPECT_EQ(0, rig.pulled_low);   // it was back before the board reached for its enable pin
}

TEST(LinkSwitch, WhatTheUnitsSelfTestFoundIsToldToTheUser) {
  SwitchRig rig;
  rig.self_test_set = true;
  rig.self_test.reset_reason = unitlink::UNIT_RESET_BROWNOUT;
  rig.self_test.faults = unitlink::UNIT_FAULT_WIFI_5 | unitlink::UNIT_FAULT_BLE;
  rig.boot();
  rig.powerUnit();
  rig.run(3000);
  const char found[] = "self-test FAILED: wifi 5 GHz, bluetooth; last restart: brownout";
  EXPECT_EQ(Lines({ CONNECTED_NOTICE, std::string("Detector unit reports: ") + found }), rig.alertsSince(0));
  Lines state = rig.type("unit");
  ASSERT_EQ(1u, state.size());
  EXPECT_NE(std::string::npos, state[0].find(found)) << state[0];

  // every fault has its name, and one this firmware does not know is not passed over
  unitlink::UnitReport report = { unitlink::UNIT_RESET_WATCHDOG, 0xFF, 0 };
  char line[120];
  unitlink::describeUnitReport(report, line, sizeof(line));
  EXPECT_STREQ("self-test FAILED: memory, wifi 2.4 GHz, wifi 5 GHz, bluetooth, other; last restart: watchdog", line);
  EXPECT_TRUE(unitlink::unitReportAbnormal(report));
  report = { unitlink::UNIT_RESET_SOFTWARE, 0, 8192 };
  EXPECT_FALSE(unitlink::unitReportAbnormal(report));
}

TEST(LinkSwitch, AUnitThatFailsThreeTimesInARowIsSwitchedOffUntilTheBoardRestarts) {
  SwitchRig rig;
  rig.boot();
  rig.type("det on");
  rig.hangs_after = 4000;   // its program stops four seconds after every start
  rig.powerUnit();
  rig.run(40000);
  EXPECT_EQ(3u, rig.unit_switch.connections());
  EXPECT_EQ(3u, rig.unit_switch.losses());
  EXPECT_EQ(2u, rig.unit_switch.restarts());
  EXPECT_FALSE(rig.enabled);   // held in reset
  EXPECT_TRUE(contains(rig.alertsSince(0), "Detector unit FAILED 3 times in a row: switched off until this board "
                                           "restarts, detection continues on this board"));
  EXPECT_EQ("unit: OFF after 3 failures in a row", rig.unitLine());
  EXPECT_TRUE(rig.board.detector_module.isRunning());

  // and that is the end of it: no more notices, however long it takes
  size_t notices = rig.alertsSince(0).size();
  rig.hangs_after = 0;
  rig.run(120000);
  EXPECT_EQ(notices, rig.alertsSince(0).size());
  EXPECT_EQ(3u, rig.unit_switch.connections());
}

TEST(LinkSwitch, AUnitThatDiesAfterWorkingWellIsRestartedThreeTimesAndThenGivenUp) {
  SwitchRig rig;
  rig.boot();
  rig.type("det on");
  rig.powerUnit();
  rig.run(unitlink::UNIT_STABLE_MILLIS + 5000);
  ASSERT_EQ(1u, rig.unit_switch.connections());

  size_t before = rig.user.said.size();
  rig.dead = true;
  rig.hung = true;
  rig.run(3000 + unitlink::UNIT_GRACE_MILLIS + 3 * unitlink::UNIT_FIXED.search_millis + 5000);
  EXPECT_EQ(3u, rig.unit_switch.restarts());
  EXPECT_FALSE(rig.enabled);
  EXPECT_EQ(Lines({ LOST_NOTICE, DETECT_STARTED,
                    "Detector unit FAILED 3 times in a row: switched off until this board restarts, "
                    "detection continues on this board" }),
            rig.alertsSince(before));
  EXPECT_TRUE(rig.board.detector_module.isRunning());
}

/* ------------------------- a unit with nothing to do is switched off ------------------------- */

namespace {

// The rig with a unit that is connected and has nothing to do: neither module is at work.
struct RestRig : SwitchRig {
  RestRig() {
    boot();
    powerUnit();
    run(3000);
  }

  std::string states() {
    char text[64];
    host_channel.describeStates(text, sizeof(text));
    return text;
  }

  void sleep() { run(unitlink::UNIT_FIXED.rest_after_millis + 1000); }
};

}  // namespace

TEST(LinkRest, AUnitWithNothingToDoIsSwitchedOffAfterHalfAMinute) {
  RestRig rig;
  ASSERT_EQ(1u, rig.unit_switch.connections());
  size_t before = rig.user.said.size();

  rig.run(unitlink::UNIT_FIXED.rest_after_millis - 4000);
  EXPECT_TRUE(rig.enabled);
  EXPECT_FALSE(rig.unit_switch.asleep());

  rig.run(5000);
  EXPECT_FALSE(rig.enabled);            // its enable pin is held low
  EXPECT_TRUE(rig.unit_switch.asleep());
  EXPECT_EQ(1u, rig.unit_switch.rests());
  EXPECT_EQ(nullptr, rig.unit.get());
  EXPECT_TRUE(rig.alertsSince(before).empty());   // nothing of it is told
  EXPECT_EQ(0u, rig.unit_switch.losses());
  EXPECT_EQ(0u, rig.unit_switch.restarts());

  // the board does not start to detect by itself: there is nothing to do
  EXPECT_TRUE(rig.board.detector_module.isPaused());
  EXPECT_TRUE(rig.board.guard_module.isPaused());
  EXPECT_FALSE(rig.board.radio.listening());
  EXPECT_EQ("det OFF, guard OFF", rig.states());
  EXPECT_EQ(0u, rig.unitLine().rfind("unit: 0.6.0, asleep ", 0)) << rig.unitLine();

  rig.run(10 * 60 * 1000);   // and so it stays
  EXPECT_FALSE(rig.enabled);
  EXPECT_EQ(1, rig.pulled_low);
  EXPECT_EQ(0, rig.line_given_back);   // the line is needed to wake it
}

TEST(LinkRest, AUnitAtWorkStaysOn) {
  SwitchRig rig;
  rig.boot();
  rig.type("guard on");
  rig.powerUnit();
  rig.run(5 * 60 * 1000);
  EXPECT_TRUE(rig.enabled);
  EXPECT_EQ(0u, rig.unit_switch.rests());
  EXPECT_TRUE(rig.unit->modules.guard_module.isRunning());
}

TEST(LinkRest, AModuleThatIsToStartByItselfKeepsTheUnitOn) {
  SwitchRig rig;
  rig.boot();
  rig.type("det autostart on");   // stored; this board restarts ...
  SwitchRig restarted;
  restarted.host_files.files = rig.host_files.files;
  restarted.boot();               // ... and the unit is found before the detector has started
  restarted.powerUnit();
  restarted.run(5 * 60 * 1000);
  EXPECT_TRUE(restarted.enabled);
  EXPECT_EQ(0u, restarted.unit_switch.rests());
  EXPECT_TRUE(restarted.unit->modules.detector_module.isRunning());
}

TEST(LinkRest, SwitchingTheLastModuleOffSwitchesTheUnitOffHalfAMinuteLater) {
  SwitchRig rig;
  rig.boot();
  rig.type("det on");
  rig.powerUnit();
  rig.run(2 * 60 * 1000);
  ASSERT_TRUE(rig.enabled);

  EXPECT_EQ(Lines({ "Detect OFF" }), rig.type("det off"));
  rig.run(unitlink::UNIT_FIXED.rest_after_millis - 2000);
  EXPECT_TRUE(rig.enabled);
  rig.run(4000);
  EXPECT_FALSE(rig.enabled);
  EXPECT_TRUE(rig.unit_switch.asleep());
}

TEST(LinkRest, ACommandWakesTheUnitWhichAnswersAndIsSwitchedOffAgain) {
  RestRig rig;
  rig.sleep();
  ASSERT_TRUE(rig.unit_switch.asleep());

  size_t before = rig.user.said.size();
  Lines answer = rig.type("det", 2000);
  ASSERT_FALSE(answer.empty());
  EXPECT_EQ(0u, answer[0].rfind("detect OFF, autostart off", 0)) << answer[0];
  EXPECT_TRUE(rig.enabled);
  ASSERT_NE(nullptr, rig.unit.get());
  EXPECT_TRUE(rig.alertsSince(before).empty());   // no word about the unit coming back
  EXPECT_EQ(1u, rig.unit_switch.connections());
  EXPECT_EQ(0u, rig.unitLine().rfind("unit: 0.6.0, connected ", 0)) << rig.unitLine();

  rig.sleep();
  EXPECT_FALSE(rig.enabled);
  EXPECT_EQ(2u, rig.unit_switch.rests());
  EXPECT_EQ(0u, rig.unit_switch.losses());
}

TEST(LinkRest, ACommandThatPutsAModuleToWorkKeepsTheUnitOn) {
  RestRig rig;
  rig.sleep();
  ASSERT_TRUE(rig.unit_switch.asleep());

  EXPECT_EQ(Lines({ "Detect ON: wifi scanning, ble scanning" }), rig.type("det on", 2000));
  ASSERT_NE(nullptr, rig.unit.get());
  EXPECT_TRUE(rig.unit->modules.detector_module.isRunning());
  EXPECT_FALSE(rig.board.radio.listening());   // the board's own radio never started
  EXPECT_EQ("det ON, guard OFF", rig.states());

  rig.run(5 * 60 * 1000);
  EXPECT_TRUE(rig.enabled);
  EXPECT_EQ(1u, rig.unit_switch.rests());
}

TEST(LinkRest, TwoCommandsAreKeptForTheWakingUnitAndAThirdIsSentBack) {
  RestRig rig;
  rig.sleep();
  ASSERT_TRUE(rig.unit_switch.asleep());

  size_t before = rig.user.said.size();
  rig.dead = true;   // (the unit of the rig starts in no time: this one takes a moment)
  rig.host_channel.submit("det", 3);
  rig.host_channel.submit("guard", 5);
  rig.host_channel.submit("det list", 8);
  rig.run(1000);
  rig.dead = false;
  rig.startUnit();
  rig.run(2500);
  Lines said;
  for (size_t i = before; i < rig.user.said.size(); i++) {
    said.push_back(rig.user.said[i].text);
  }
  ASSERT_EQ(3u, said.size());
  EXPECT_EQ("Detector unit is waking up: send the command again.", said[0]);
  EXPECT_EQ(0u, said[1].rfind("detect OFF", 0)) << said[1];   // in the order they were typed
  EXPECT_EQ(0u, said[2].rfind("guard OFF", 0)) << said[2];
}

TEST(LinkRest, WhatTheUnitHadNotStoredYetIsStoredBeforeItsPowerIsCut) {
  SwitchRig rig;
  rig.boot();
  rig.type("det on");
  rig.powerUnit();
  rig.run(3000);
  auto run = [&rig](uint32_t millis) { rig.run(millis); };

  // 'det off' with a drone still there: what the unit logs then reaches the board before the unit
  // is switched off.
  rig.unit->modules.hearDroneFor(4000, "TEST-DRONE-ON-UNIT-1", 0x22, run);
  ASSERT_TRUE(contains(rig.alertsSince(0), "DRONE TEST-DRONE-ON-UNIT-1"));
  rig.run(3000);
  rig.type("det off");
  rig.run(unitlink::UNIT_FIXED.rest_after_millis + 1000);
  ASSERT_TRUE(rig.unit_switch.asleep());
  EXPECT_EQ(0u, rig.mirror_host.writesFailed());
  EXPECT_EQ(1u, rig.host_channel.alertCount());   // what the unit counted is not forgotten with it

  ASSERT_EQ(4u, rig.board_det_log.entries.size());
  EXPECT_EQ("Detect ON", rig.board_det_log.entries[0].text);   // (typed while the board worked alone)
  EXPECT_EQ(evlog::EVENT_BEGINS, rig.board_det_log.entries[1].kind);
  EXPECT_EQ(evlog::EVENT_INTERRUPTED, rig.board_det_log.entries[2].kind);
  EXPECT_NE(std::string::npos, rig.board_det_log.entries[2].text.find("TEST-DRONE-ON-UNIT-1"));
  EXPECT_NE(std::string::npos, rig.board_det_log.entries[2].text.find("(not followed further: det off)"))
      << rig.board_det_log.entries[2].text;
  EXPECT_EQ("Detect OFF", rig.board_det_log.entries[3].text);
}

TEST(LinkRest, ASettingChangedOnAUnitWokenForItIsKept) {
  RestRig rig;
  rig.sleep();
  ASSERT_TRUE(rig.unit_switch.asleep());

  EXPECT_EQ(Lines({ "Autostart on" }), rig.type("det autostart on", 2000));
  rig.sleep();
  ASSERT_TRUE(rig.unit_switch.asleep());   // (it holds after a restart; nothing is at work now)

  // the board restarts without its unit: its own detector has the setting
  SwitchRig alone;
  alone.host_files.files = rig.host_files.files;
  alone.boot();
  Lines answer = alone.type("det");
  ASSERT_FALSE(answer.empty());
  EXPECT_EQ(0u, answer[0].rfind("detect OFF, autostart on", 0)) << answer[0];
}

TEST(LinkRest, AUnitThatDoesNotComeBackIsALostUnitAndTheBoardAnswers) {
  RestRig rig;
  rig.sleep();
  ASSERT_TRUE(rig.unit_switch.asleep());

  rig.dead = true;   // it does not start any more
  size_t before = rig.user.said.size();
  Lines answer = rig.type("det", unitlink::UNIT_WAKE_MILLIS + 1000);
  EXPECT_TRUE(contains(rig.alertsSince(before), LOST_NOTICE));
  ASSERT_FALSE(answer.empty());
  EXPECT_EQ(0u, answer[0].rfind("detect OFF, autostart off", 0)) << answer[0];   // the board's own detector
  EXPECT_FALSE(rig.board.detector_module.isPaused());
  EXPECT_FALSE(rig.board.guard_module.isPaused());
  EXPECT_FALSE(rig.board.radio.listening());   // off it was, off it stays
  EXPECT_EQ(1u, rig.unit_switch.losses());

  // from here on it is the unit that fell silent: restarted by its pin, given up in the end
  rig.run(unitlink::UNIT_GRACE_MILLIS + 3 * unitlink::UNIT_FIXED.search_millis + 5000);
  EXPECT_FALSE(rig.enabled);
  EXPECT_EQ(0u, rig.unitLine().rfind("unit: OFF after 3 failures in a row", 0)) << rig.unitLine();
  EXPECT_EQ(Lines({ "Detect ON: wifi scanning, ble scanning" }), rig.type("det on"));
  EXPECT_TRUE(rig.board.radio.listening());
}

TEST(LinkRest, ABoardThatStoodStillDoesNotTakeTheWakingUnitForLost) {
  RestRig rig;
  rig.sleep();
  ASSERT_TRUE(rig.unit_switch.asleep());

  size_t before = rig.user.said.size();
  rig.dead = true;   // (the unit of the rig starts in no time: this one takes its seconds)
  rig.host_channel.submit("det", 3);
  rig.run(2000);
  rig.now += 12000;   // the board rewrites its contact file: its main loop stands still
  rig.dead = false;
  rig.startUnit();
  rig.run(3000);
  EXPECT_EQ(0u, rig.unit_switch.losses());
  EXPECT_TRUE(rig.alertsSince(before).empty());
  ASSERT_GT(rig.user.said.size(), before);
  EXPECT_EQ(0u, rig.user.said[before].text.rfind("detect OFF", 0)) << rig.user.said[before].text;
}

TEST(LinkRest, SleepingAndWakingManyTimesIsNoFailure) {
  RestRig rig;
  for (int round = 0; round < 6; round++) {
    rig.sleep();
    ASSERT_TRUE(rig.unit_switch.asleep()) << "round " << round;
    Lines answer = rig.type("guard", 2000);
    ASSERT_FALSE(answer.empty()) << "round " << round;
    EXPECT_EQ(0u, answer[0].rfind("guard OFF", 0)) << answer[0];
  }
  EXPECT_EQ(6u, rig.unit_switch.rests());
  EXPECT_EQ(0u, rig.unit_switch.losses());
  EXPECT_EQ(0u, rig.unit_switch.restarts());
  EXPECT_EQ(1u, rig.unit_switch.connections());
  EXPECT_TRUE(rig.enabled);
}

TEST(LinkRest, TheUnitsOwnCommandIsAnsweredWhileItSleeps) {
  RestRig rig;
  rig.sleep();
  ASSERT_TRUE(rig.unit_switch.asleep());
  Lines answer = rig.type("unit");
  ASSERT_EQ(1u, answer.size());
  EXPECT_EQ(0u, answer[0].rfind("unit: 0.6.0, asleep ", 0)) << answer[0];
  EXPECT_FALSE(rig.enabled);   // asking about it does not wake it
}

TEST(LinkRest, AUnitInASocketIsNeverSwitchedOff) {
  SwitchRig rig(unitlink::UNIT_PLUGGABLE);
  rig.boot();
  rig.powerUnit();
  rig.run(5 * 60 * 1000);
  EXPECT_EQ(0u, rig.unit_switch.rests());
  ASSERT_NE(nullptr, rig.unit.get());
  EXPECT_EQ(0u, rig.unitLine().rfind("unit: 0.6.0, connected 4m 5", 0)) << rig.unitLine();
}

/* ------------------------- the unit's program, written by the Heltec ------------------------- */

namespace {

const uint8_t CARRIED[unitlink::BUILD_ID_SIZE] = { 1, 2, 3, 4, 5, 6, 7, 8 };   // the build this Heltec carries
const char WRITING_NOTICE[] =
    "Detector unit: writing its program into it (try 1 of 3). Detection runs on this board meanwhile.";
const char WRITTEN_NOTICE[] = "Detector unit: program written in 20 s, starting it";
const char FAILURE[] = "the unit refused step 11 (7)";

// Stands in for UnitFlasher: takes its time and ends the way the test says.
class ScriptedProgrammer : public unitlink::UnitProgrammer {
public:
  const uint8_t* build() const override { return CARRIED; }
  bool start(uint32_t now_millis, int attempt) override {
    if (working) {
      return false;
    }
    starts++;
    attempts.push_back(attempt);
    started_at = now_millis;
    working = true;
    if (on_start) {
      on_start();
    }
    return true;
  }
  unitlink::ProgramStep loop(uint32_t now_millis) override {
    if (!working) {
      return last;
    }
    uint32_t elapsed = now_millis - started_at;
    if (!bootloader_answers) {
      if (elapsed < 1600) {
        return unitlink::PROGRAM_CALLING;
      }
      working = false;
      return last = unitlink::PROGRAM_NO_ANSWER;
    }
    if (elapsed < 400) {
      return unitlink::PROGRAM_CALLING;
    }
    if (elapsed < 20000) {
      return unitlink::PROGRAM_WRITING;
    }
    working = false;
    if (failures_left > 0) {
      failures_left--;
      return last = unitlink::PROGRAM_FAILED;
    }
    if (on_done) {
      on_done();
    }
    return last = unitlink::PROGRAM_DONE;
  }
  uint8_t percent() const override { return 50; }
  const char* failure() const override { return FAILURE; }

  bool bootloader_answers = true;
  int failures_left = 0;
  std::function<void()> on_start;
  std::function<void()> on_done;
  int starts = 0;
  std::vector<int> attempts;
  bool working = false;
  uint32_t started_at = 0;
  unitlink::ProgramStep last = unitlink::PROGRAM_IDLE;
};

// A Heltec that carries the unit's program.
struct ProgramRig : SwitchRig {
  ProgramRig() {
    programmer.on_start = [this]() { stopUnit(); };   // the unit sits in its bootloader meanwhile
    programmer.on_done = [this]() {                   // ... and starts what it was given
      unit_build.assign(CARRIED, CARRIED + sizeof(CARRIED));
      fitted = true;
      startUnit();
    };
    unit_switch.attachProgrammer(programmer);
  }
  ScriptedProgrammer programmer;
};

}  // namespace

TEST(LinkProgram, AUnitWithTheCarriedProgramIsTakenAsEver) {
  ProgramRig rig;
  rig.unit_build.assign(CARRIED, CARRIED + sizeof(CARRIED));
  rig.boot();
  rig.powerUnit();
  rig.run(3000);
  EXPECT_TRUE(contains(rig.alertsSince(0), CONNECTED_NOTICE));
  EXPECT_EQ(0, rig.programmer.starts);
  EXPECT_EQ(1u, rig.unit_switch.connections());
}

TEST(LinkProgram, AUnitWithAnotherProgramGetsTheCarriedOneAndIsTakenThen) {
  ProgramRig rig;
  rig.boot();
  rig.type("det on");
  size_t before = rig.user.said.size();
  rig.powerUnit();   // its build is another one
  rig.run(3000);

  // it is not taken: the work stays here, and its program is being replaced
  EXPECT_EQ(1, rig.programmer.starts);
  EXPECT_EQ(0u, rig.unit_switch.connections());
  EXPECT_TRUE(rig.unit_switch.programming());
  EXPECT_TRUE(rig.board.detector_module.isRunning());
  EXPECT_FALSE(rig.board.detector_module.isPaused());
  EXPECT_EQ(Lines({ WRITING_NOTICE }), rig.alertsSince(before));
  EXPECT_EQ("unit: its program is being written, try 1 of 3, 50%", rig.unitLine());
  EXPECT_EQ(Lines({ "Detect is already ON" }), rig.type("det on"));   // answered by this board

  rig.run(25000);
  Lines alerts = rig.alertsSince(before);
  ASSERT_GE(alerts.size(), 3u);
  EXPECT_EQ(WRITTEN_NOTICE, alerts[1]);
  EXPECT_EQ(CONNECTED_NOTICE, alerts[2]);
  EXPECT_EQ(1u, rig.unit_switch.connections());
  EXPECT_EQ(1, rig.programmer.starts);
  EXPECT_TRUE(rig.board.detector_module.isPaused());   // the unit works now
  EXPECT_TRUE(rig.remembered);
}

TEST(LinkProgram, ABoardWithoutAUnitCallsTheBootloaderOnceAndSaysNothing) {
  ProgramRig rig;
  rig.programmer.bootloader_answers = false;
  rig.boot();
  rig.type("det on");
  size_t before = rig.user.said.size();
  rig.run(60000);
  EXPECT_EQ(Lines(), rig.alertsSince(before));
  EXPECT_EQ(1, rig.programmer.starts);
  EXPECT_EQ("unit: none", rig.unitLine());
  EXPECT_FALSE(rig.unit_switch.lookingForUnit());
  EXPECT_TRUE(rig.board.detector_module.isRunning());
  EXPECT_FALSE(rig.remembered);
}

TEST(LinkProgram, AUnitWithoutAnyProgramIsGivenOneAfterTheSearch) {
  ProgramRig rig;
  rig.boot();
  size_t before = rig.user.said.size();
  // nothing answers on the link (the unit holds no program), but its bootloader does
  rig.run(unitlink::UNIT_FIXED.first_search_millis - 1000);
  EXPECT_EQ(0, rig.programmer.starts);
  rig.run(2000);
  EXPECT_EQ(1, rig.programmer.starts);
  rig.run(25000);
  Lines alerts = rig.alertsSince(before);
  ASSERT_GE(alerts.size(), 3u);
  EXPECT_EQ(WRITING_NOTICE, alerts[0]);
  EXPECT_EQ(WRITTEN_NOTICE, alerts[1]);
  EXPECT_EQ(CONNECTED_NOTICE, alerts[2]);
  EXPECT_TRUE(rig.remembered);
  EXPECT_EQ(std::vector<int>({ 1 }), rig.programmer.attempts);
}

TEST(LinkProgram, AFailedTryIsFollowedByAnother) {
  ProgramRig rig;
  rig.programmer.failures_left = 1;
  rig.boot();
  size_t before = rig.user.said.size();
  rig.powerUnit();
  rig.run(50000);
  Lines alerts = rig.alertsSince(before);
  ASSERT_GE(alerts.size(), 4u);
  EXPECT_EQ(WRITING_NOTICE, alerts[0]);
  EXPECT_EQ("Detector unit: writing its program into it (try 2 of 3). Detection runs on this board meanwhile.",
            alerts[1]);
  EXPECT_EQ(WRITTEN_NOTICE, alerts[2]);
  EXPECT_EQ(CONNECTED_NOTICE, alerts[3]);
  EXPECT_EQ(std::vector<int>({ 1, 2 }), rig.programmer.attempts);
}

TEST(LinkProgram, AfterThreeFailedTriesTheBoardWorksAloneAndSaysWhy) {
  ProgramRig rig;
  rig.programmer.failures_left = 5;
  rig.boot();
  rig.type("det on");
  size_t before = rig.user.said.size();
  rig.powerUnit();
  rig.run(120000);
  Lines alerts = rig.alertsSince(before);
  ASSERT_EQ(4u, alerts.size());
  EXPECT_EQ("Detector unit: writing its program into it (try 3 of 3). Detection runs on this board meanwhile.",
            alerts[2]);
  EXPECT_EQ("Detector unit: writing its program FAILED 3 times (the unit refused step 11 (7)): detection runs on "
            "this board until it restarts",
            alerts[3]);
  EXPECT_EQ(std::vector<int>({ 1, 2, 3 }), rig.programmer.attempts);
  EXPECT_EQ("unit: writing its program FAILED (the unit refused step 11 (7))", rig.unitLine());
  EXPECT_FALSE(rig.enabled);   // held in reset: it neither draws its current nor talks
  EXPECT_TRUE(rig.board.detector_module.isRunning());
  EXPECT_FALSE(rig.board.detector_module.isPaused());
  rig.run(120000);
  EXPECT_EQ(4u, rig.alertsSince(before).size());   // said once
}

TEST(LinkProgram, AUnitThatWasThereAndAnswersNeitherWayIsMissedAsBefore) {
  ProgramRig rig;
  rig.remembered = true;
  rig.programmer.bootloader_answers = false;
  rig.boot();
  size_t before = rig.user.said.size();
  rig.run(90000);
  EXPECT_EQ(Lines({ "Detector unit does not answer: detection runs on this board. "
                    "If the unit was removed: unit forget" }),
            rig.alertsSince(before));
  EXPECT_EQ(1, rig.programmer.starts);
}

TEST(LinkProgram, AUnitWithAnotherProgramOnABoardWithoutTheProgrammingWiresIsNamedOnce) {
  ProgramRig rig;
  rig.programmer.bootloader_answers = false;
  rig.programmer.on_start = nullptr;   // the unit knows nothing of it and goes on answering
  rig.boot();
  rig.type("det on");
  size_t before = rig.user.said.size();
  rig.powerUnit();
  rig.run(60000);
  EXPECT_EQ(Lines({ "Detector unit NOT used: its program (0.6.0) is not the one this board works with, and "
                    "could not be replaced. Detection runs on this board." }),
            rig.alertsSince(before));
  EXPECT_EQ("unit: NOT used, another program (0.6.0)", rig.unitLine());
  EXPECT_EQ(1, rig.programmer.starts);
  EXPECT_TRUE(rig.board.detector_module.isRunning());
  EXPECT_FALSE(rig.board.detector_module.isPaused());
}

TEST(LinkSession, TheUnitSaysTheBuildOfItsProgramAndTheHostCanInsistOnOne) {
  Bench bench;
  const uint8_t build[unitlink::BUILD_ID_SIZE] = { 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8 };
  const uint8_t other[unitlink::BUILD_ID_SIZE] = { 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8 };
  bench.startHost();
  bench.startUnit();
  bench.unit->setBuild(build);
  bench.host->expectBuild(other);
  bench.run(5000);
  EXPECT_EQ(Story({ "incompatible" }), bench.host_story);   // told once, however often it answers
  EXPECT_TRUE(bench.host->unitHasOtherProgram());
  EXPECT_EQ(0, memcmp(build, bench.host->unitBuild(), sizeof(build)));
  EXPECT_FALSE(bench.host->connected());

  bench.host->expectBuild(build);
  bench.host->holdOff(bench.now, 1000);   // (looking anew, as after the unit was given its program)
  bench.run(3000);
  EXPECT_EQ(Story({ "incompatible", "connected" }), bench.host_story);
  EXPECT_FALSE(bench.host->unitHasOtherProgram());
}

TEST(LinkSwitch, TheLineIsGivenBackOnlyWhenNoUnitIsLookedForAnyMore) {
  {   // a board without a unit: after the search
    SwitchRig rig;
    rig.boot();
    rig.run(unitlink::UNIT_FIXED.first_search_millis - 1000);
    EXPECT_EQ(0, rig.line_given_back);
    rig.run(2000);
    EXPECT_EQ(1, rig.line_given_back);
    EXPECT_EQ("unit: none", rig.unitLine());
  }
  {   // a unit at work, also through a loss and its return: never
    SwitchRig rig;
    rig.boot();
    rig.powerUnit();
    rig.run(10000);
    rig.hangs_after = 1;
    rig.run(3000);
    rig.hangs_after = 0;
    rig.run(20000);
    EXPECT_EQ(2u, rig.unit_switch.connections());
    EXPECT_EQ(0, rig.line_given_back);
  }
  {   // a unit that was there and does not answer: when it is given up
    SwitchRig rig;
    rig.remembered = true;
    rig.boot();
    rig.run(20000);
    EXPECT_EQ(0, rig.line_given_back);   // still tried
    rig.run(60000);
    EXPECT_EQ("unit: does NOT answer", rig.unitLine());
    EXPECT_EQ(1, rig.line_given_back);
  }
  {   // a board that carries the unit's program and has no unit: after the one call of the bootloader
    ProgramRig rig;
    rig.programmer.bootloader_answers = false;
    rig.boot();
    rig.run(30000);
    EXPECT_EQ(1, rig.line_given_back);
  }
  {   // ... and one whose unit could not be programmed
    ProgramRig rig;
    rig.programmer.failures_left = 5;
    rig.boot();
    rig.powerUnit();
    rig.run(120000);
    EXPECT_EQ(1, rig.line_given_back);
  }
}

/* ------------------------- the board's radio, lent to the unit ------------------------- */

TEST(LinkTwoRadios, ADroneHeardByTheBoardsRadioIsReportedByTheUnit) {
  SwitchRig rig;
  rig.lendTheBoardsRadio();
  rig.boot();
  rig.type("det on");
  rig.powerUnit();
  rig.run(3000);
  ASSERT_TRUE(rig.board.detector_module.isPaused());
  ASSERT_TRUE(rig.unit->modules.detector_module.isRunning());
  // the board's own modules are paused, and its radio listens all the same: for the unit
  EXPECT_EQ(1, rig.board.radio.wifi_users);
  EXPECT_TRUE(rig.radio_server.listening());
  EXPECT_TRUE(rig.unit->own_radio.listening());
  EXPECT_TRUE(rig.unit->own_radio.left_24);
  EXPECT_TRUE(rig.unit->pair.otherListens());
  EXPECT_TRUE(contains(rig.type("unit"), "this board's radio: listens for the unit (WiFi 2.4 GHz)"));
  rig.type("guard on");
  EXPECT_TRUE(contains(rig.type("unit"), "this board's radio: listens for the unit (WiFi 2.4 GHz, guard)"));
  rig.type("guard off");

  auto run = [&rig](uint32_t millis) { rig.run(millis); };
  size_t before = rig.user.said.size();
  rig.board.hearDroneFor(4000, "TEST-ON-BOARD-RADIO1", 0x31, run);
  EXPECT_TRUE(contains(rig.alertsSince(before), "DRONE TEST-ON-BOARD-RADIO1")) << "heard there, decoded on the unit";
  EXPECT_EQ(1, rig.unit->modules.tracker.visibleCount());
  EXPECT_EQ(0, rig.board.tracker.visibleCount());
  EXPECT_EQ(1u, rig.host_node.alertsFromUnit());

  // ... and one heard by the unit's own radio, as ever
  before = rig.user.said.size();
  for (int second = 0; second < 4; second++) {
    rig.unit->own_radio.hearDrone("TEST-ON-UNITS-RADIO1", 0x32);
    rig.run(1000);
  }
  EXPECT_TRUE(contains(rig.alertsSince(before), "DRONE TEST-ON-UNITS-RADIO1"));
}

TEST(LinkTwoRadios, WhenTheUnitGoesTheBoardsRadioIsTheBoardsAgain) {
  SwitchRig rig;
  rig.lendTheBoardsRadio();
  rig.boot();
  rig.type("det on");
  rig.type("guard on");
  rig.powerUnit();
  rig.run(3000);
  ASSERT_EQ(1, rig.board.radio.wifi_users);   // lent: one user, the unit

  size_t before = rig.user.said.size();
  rig.unplugUnit();
  rig.run(5000);
  EXPECT_EQ(Lines({ LOST_NOTICE, DETECT_STARTED, "Guard started" }), rig.alertsSince(before));
  EXPECT_FALSE(rig.radio_server.listening());
  EXPECT_EQ(2, rig.board.radio.wifi_users);   // its own two modules, and nobody else

  auto run = [&rig](uint32_t millis) { rig.run(millis); };
  before = rig.user.said.size();
  rig.board.hearDroneFor(4000, "TEST-BOARD-ALONE-001", 0x33, run);
  EXPECT_TRUE(contains(rig.alertsSince(before), "DRONE TEST-BOARD-ALONE-001"));
  EXPECT_EQ(1, rig.board.tracker.visibleCount());

  // the unit comes back: lent again
  rig.powerUnit();
  rig.run(3000);
  EXPECT_EQ(1, rig.board.radio.wifi_users);
  EXPECT_TRUE(rig.radio_server.listening());
}

TEST(LinkTwoRadios, WithDetectionOffTheBoardsRadioIsOffAndAUnitThatSleepsLeavesItOff) {
  SwitchRig rig;
  rig.lendTheBoardsRadio();
  rig.boot();
  rig.powerUnit();
  rig.run(3000);
  EXPECT_FALSE(rig.board.radio.listening());   // nothing to listen for
  EXPECT_FALSE(rig.radio_server.listening());
  EXPECT_TRUE(contains(rig.type("unit"), "this board's radio: not asked for"));

  EXPECT_EQ(Lines({ "Detect ON: wifi scanning, ble scanning" }), rig.type("det on"));
  EXPECT_TRUE(rig.board.radio.listening());
  EXPECT_EQ(Lines({ "Detect OFF" }), rig.type("det off"));
  EXPECT_FALSE(rig.board.radio.listening());

  rig.run(unitlink::UNIT_FIXED.rest_after_millis + 2000);   // the unit is switched off, with nothing to do
  ASSERT_TRUE(rig.unit_switch.asleep());
  EXPECT_FALSE(rig.board.radio.listening());

  // a command wakes it, and the radio is lent again
  rig.type("det on", 6000);
  EXPECT_TRUE(rig.unit->modules.detector_module.isRunning());
  EXPECT_TRUE(rig.board.radio.listening());
  EXPECT_EQ(1, rig.board.radio.wifi_users);
}

TEST(LinkTwoRadios, ABoardWhoseRadioCannotListenLeavesTheUnitToItsOwn) {
  SwitchRig rig;
  rig.lendTheBoardsRadio();
  rig.boot();
  rig.board.radio.can_start = false;   // its WiFi is the link to the app
  rig.powerUnit();
  rig.run(3000);
  EXPECT_EQ(Lines({ "Detect ON: wifi scanning, ble scanning" }), rig.type("det on"));
  EXPECT_FALSE(rig.radio_server.listening());
  EXPECT_TRUE(rig.unit->own_radio.listening());
  EXPECT_FALSE(rig.unit->own_radio.left_24);   // both bands
  EXPECT_STREQ("no radio", rig.unit->remote.error());
  EXPECT_TRUE(contains(rig.type("unit"), "this board's radio: NOT used (no radio)"));

  for (int second = 0; second < 4; second++) {
    rig.unit->own_radio.hearDrone("TEST-UNIT-BOTH-BANDS", 0x34);
    rig.run(1000);
  }
  EXPECT_TRUE(contains(rig.alertsSince(0), "DRONE TEST-UNIT-BOTH-BANDS"));
}

TEST(LinkTwoRadios, ABoardOrAUnitThatKnowsNothingOfItWorksAsBefore) {
  {
    SwitchRig rig;   // new unit, old board
    rig.unit_two_radios = true;
    rig.boot();
    rig.type("det on");
    rig.powerUnit();
    rig.run(3000);
    ASSERT_TRUE(rig.unit->modules.detector_module.isRunning());
    EXPECT_FALSE(rig.board.radio.listening());
    EXPECT_FALSE(rig.unit->own_radio.left_24);
    for (int second = 0; second < 4; second++) {
      rig.unit->own_radio.hearDrone("TEST-NEW-UNIT-OLD-BD", 0x35);
      rig.run(1000);
    }
    EXPECT_TRUE(contains(rig.alertsSince(0), "DRONE TEST-NEW-UNIT-OLD-BD"));
  }
  {
    SwitchRig rig;   // new board, old unit
    rig.host_node.attachRadio(rig.radio_server);
    rig.boot();
    rig.type("det on");
    rig.powerUnit();
    rig.run(3000);
    ASSERT_TRUE(rig.unit->modules.detector_module.isRunning());
    EXPECT_FALSE(rig.board.radio.listening());   // nobody asked for it
    auto run = [&rig](uint32_t millis) { rig.run(millis); };
    rig.unit->modules.hearDroneFor(4000, "TEST-OLD-UNIT-NEW-BD", 0x36, run);
    EXPECT_TRUE(contains(rig.alertsSince(0), "DRONE TEST-OLD-UNIT-NEW-BD"));
  }
}

TEST(LinkTwoRadios, ABadLineLosesNoFrameOfTheBoardsRadio) {
  SwitchRig rig;
  rig.lendTheBoardsRadio();
  rig.boot();
  rig.type("det on");
  rig.powerUnit();
  rig.run(3000);
  ASSERT_TRUE(rig.radio_server.listening());
  rig.host_to_unit.flip_one_in = 300;
  rig.unit_to_host.drop_one_in = 300;

  auto run = [&rig](uint32_t millis) { rig.run(millis); };
  rig.board.hearDroneFor(6000, "TEST-OVER-A-BAD-LINE", 0x37, run);
  EXPECT_TRUE(contains(rig.alertsSince(0), "DRONE TEST-OVER-A-BAD-LINE"));
  std::string status;
  for (const std::string& line : rig.type("det", 1500)) {
    status += line + "\n";
  }
  EXPECT_NE(std::string::npos, status.find("rid: 6 decoded, 0 rejected"))
      << "every one of the six frames arrived, and arrived once: " << status;
}


/* ------------------------ counters and the guard's log, with a unit ------------------------ */

TEST(LinkStats, TheCountersGoOnAcrossBothBoardsAndTheUnitsAreKeptWhenItIsGone) {
  SwitchRig rig(unitlink::UNIT_PLUGGABLE);   // (a soldered-in unit is looked for only at the start)
  rig.boot();
  rig.type("guard on");
  rig.run(20000, 50);   // the board watches for 20 s
  rig.powerUnit();
  rig.run(3000, 10);
  ASSERT_TRUE(rig.unit->modules.guard_module.isRunning());
  // the board wrote its counters when the unit took over: the unit goes on from them
  Bytes stored_at_handover = rig.host_files.files[det::SealedStatsStore::SLOT_PATHS[0]];
  ASSERT_FALSE(stored_at_handover.empty());

  rig.run(25000, 50);   // the unit writes its counters every 10 s: the board holds them in memory
  EXPECT_TRUE(rig.mirror_host.holding());
  EXPECT_EQ(stored_at_handover, rig.host_files.files[det::SealedStatsStore::SLOT_PATHS[0]]);

  rig.unplugUnit();     // gone: the board stores what it holds, and its own guard goes on from there
  rig.run(5000, 10);
  EXPECT_FALSE(rig.mirror_host.holding());
  ASSERT_TRUE(rig.board.guard_module.isRunning());
  uint32_t watched = rig.board.guard_module.total(guard::GUARD_TOTAL_SECONDS);
  EXPECT_GE(watched, 20u + 25u - 10u);   // at most the unit's last 10 s are lost
  EXPECT_LE(watched, 20u + 3u + 25u + 5u);
}

TEST(LinkStats, WhileTheUnitWorksTheBoardStoresItsCountersEveryFewMinutes) {
  SwitchRig rig;
  rig.boot();
  rig.powerUnit();
  rig.run(3000, 10);
  rig.type("guard on");
  int writes = rig.host_files.writes;
  rig.run(unitlink::DEFERRED_STORE_MILLIS - 30000, 100);
  EXPECT_EQ(writes, rig.host_files.writes);   // held: about 27 copies came, none was written
  rig.run(40000, 100);
  EXPECT_GT(rig.host_files.writes, writes);
}

TEST(LinkEvents, TheUnitsGuardLogsIntoTheLogOfTheBoard) {
  SwitchRig rig;
  rig.boot();
  rig.powerUnit();
  rig.run(3000);
  rig.type("guard on", 1000);
  rig.type("guard off", 1000);
  ASSERT_EQ(2u, rig.board_log.entries.size());
  EXPECT_EQ("Guard ON", rig.board_log.entries[0].text);
  EXPECT_EQ(evlog::EVENT_NOTE, rig.board_log.entries[0].kind);
  EXPECT_EQ("Guard OFF", rig.board_log.entries[1].text);
  EXPECT_EQ(0, rig.unit->events.waiting());   // the board has them: the unit keeps none
}

TEST(LinkEvents, AnEventLostWithTheSessionComesInTheNextOneOnceAndDatedRight) {
  // (in a socket: a soldered-in unit that falls silent is restarted, and what it held is gone)
  SwitchRig rig(unitlink::UNIT_PLUGGABLE);
  rig.boot();
  rig.powerUnit();
  rig.run(3000);
  rig.unit_to_host.cut = true;   // nothing comes back from the unit for a while
  rig.type("guard on", 4000);    // carried out there; the board takes the unit for lost
  EXPECT_TRUE(rig.board_log.entries.empty());
  EXPECT_EQ(1, rig.unit->events.waiting());
  rig.unit_to_host.cut = false;
  rig.run(6000);
  int guard_on = 0;
  for (const RecordingLog::Entry& entry : rig.board_log.entries) {
    if (entry.text == "Guard ON") {
      guard_on++;
      EXPECT_GE(entry.age_millis, 4000u);   // it happened when the command came, not when it arrived
    }
  }
  EXPECT_EQ(1, guard_on);
  EXPECT_EQ(0, rig.unit->events.waiting());
}

TEST(LinkEvents, TheBoardTakesAnEventItHasOnlyOnce) {
  RecordingLog log;
  RecordingLog other_log;
  unitlink::EventIntake intake;
  intake.attach(evlog::LOG_GUARD, log);
  intake.attach(evlog::LOG_DETECTOR, other_log);
  Frame frame;
  memset(&frame, 0, sizeof(frame));
  frame.type = unitlink::MSG_LOG_EVENT;
  const uint8_t header[14] = { 1, 0, 0, 0, 7, 0, 0, 0, 0xE8, 0x03, 0, 0, evlog::LOG_GUARD, evlog::EVENT_BEGINS };
  memcpy(frame.payload, header, sizeof(header));
  memcpy(&frame.payload[14], "WIFI ATTACK: x", 14);
  frame.len = 28;
  EXPECT_TRUE(intake.handle(frame));
  EXPECT_TRUE(intake.handle(frame));   // again: its answer was lost
  ASSERT_EQ(1u, log.entries.size());
  EXPECT_EQ("WIFI ATTACK: x", log.entries[0].text);
  EXPECT_EQ(1000u, log.entries[0].age_millis);
  frame.payload[0] = 2;   // the same number from a unit that started anew is another event
  EXPECT_TRUE(intake.handle(frame));
  EXPECT_EQ(2u, log.entries.size());
  EXPECT_TRUE(other_log.entries.empty());   // each log gets its own
  frame.payload[4] = 8;
  frame.payload[12] = evlog::LOG_DETECTOR;
  EXPECT_TRUE(intake.handle(frame));
  EXPECT_EQ(1u, other_log.entries.size());
  frame.type = unitlink::MSG_TEXT;
  EXPECT_FALSE(intake.handle(frame));
}
