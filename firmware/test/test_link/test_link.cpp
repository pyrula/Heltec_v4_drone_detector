#include <gtest/gtest.h>

#include <cstring>
#include <deque>
#include <random>
#include <string>
#include <vector>

#include "../../src/unit_link/LinkFrame.h"
#include "../../src/unit_link/LinkStream.h"

using unitlink::Frame;
using unitlink::FrameDecoder;
using unitlink::Stream;

namespace {

typedef std::vector<uint8_t> Bytes;

Bytes encoded(uint8_t type, uint8_t sequence, const Bytes& payload) {
  uint8_t buffer[unitlink::MAX_ENCODED_FRAME];
  size_t len = unitlink::encodeFrame(type, sequence, payload.data(), payload.size(), buffer, sizeof(buffer));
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
    ASSERT_GE(bytes.size(), 6u);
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
    EXPECT_EQ(payload, payloadOf(frames[0]));
    sequence++;
  }
  EXPECT_EQ(0u, decoder.framesDamaged());
}

TEST(LinkFrame, ContentThatIsTooLongIsRefused) {
  uint8_t buffer[unitlink::MAX_ENCODED_FRAME];
  Bytes payload(unitlink::MAX_PAYLOAD + 1, 1);
  EXPECT_EQ(0u, unitlink::encodeFrame(0x10, 0, payload.data(), payload.size(), buffer, sizeof(buffer)));
  uint8_t small[16];
  EXPECT_EQ(0u, unitlink::encodeFrame(0x10, 0, payload.data(), 4, small, sizeof(small)));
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
  EXPECT_EQ(7, accepted);                       // 4096 bytes of queue, 515 per message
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
  pair.a.reset();
  pair.b.reset();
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

  pair.a.reset();   // a restarted and numbers anew; b still expects number 5
  pair.a.send(MUST_ARRIVE, text("after my restart").data(), 16);
  pair.run(4000);
  EXPECT_EQ(5u, pair.got_b.size());   // not taken as a repetition, not taken out of order
  EXPECT_TRUE(pair.a.stalled());      // ... which is how the session notices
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
