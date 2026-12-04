#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "../../examples/companion_radio/cmd_channel/CommandChannel.h"
#include "../../examples/companion_radio/detector/RadioShare.h"
#include "../../examples/companion_radio/guard/GuardFrames.h"
#include "../../examples/companion_radio/guard/GuardModule.h"
#include "../../examples/companion_radio/guard/GuardStore.h"

#include <map>

namespace {

typedef std::vector<uint8_t> Bytes;

struct Address {
  uint8_t bytes[6];
};

const Address EVERYONE = { { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF } };
const Address HOME = { { 0x02, 0x47, 0x55, 0x41, 0x52, 0x44 } };
const Address OFFICE = { { 0x02, 0x47, 0x55, 0x41, 0x52, 0x45 } };
const Address PHONE = { { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 } };

Address numbered(int n) {
  Address address = { { 0x02, 0x99, 0x00, 0x00, (uint8_t)(n >> 8), (uint8_t)n } };
  return address;
}

// A deauthentication (subtype 12) or disassociation (subtype 10) frame as it is on the air.
Bytes disconnectFrame(uint8_t subtype, const Address& receiver, const Address& sender, const Address& network,
                      uint16_t reason) {
  Bytes frame;
  frame.push_back((uint8_t)(subtype << 4));
  frame.push_back(0x00);
  frame.push_back(0x3A);   // duration
  frame.push_back(0x01);
  frame.insert(frame.end(), receiver.bytes, receiver.bytes + 6);
  frame.insert(frame.end(), sender.bytes, sender.bytes + 6);
  frame.insert(frame.end(), network.bytes, network.bytes + 6);
  frame.push_back(0x10);   // sequence
  frame.push_back(0x00);
  frame.push_back((uint8_t)(reason & 0xFF));
  frame.push_back((uint8_t)(reason >> 8));
  return frame;
}

// A disconnect as the radio side hands it on, sent in the name of the network itself.
guard::Disconnect heardDisconnect(const Address& network, uint8_t kind = guard::DISCONNECT_DEAUTH,
                                  bool to_everyone = false, uint16_t reason = 7) {
  guard::Disconnect disconnect;
  memset(&disconnect, 0, sizeof(disconnect));
  disconnect.kind = kind;
  disconnect.to_everyone = to_everyone;
  disconnect.from_network = true;
  memcpy(disconnect.network, network.bytes, 6);
  memcpy(disconnect.sender, network.bytes, 6);
  disconnect.reason = reason;
  return disconnect;
}

struct Message {
  std::string text;
  bool is_alert;
};

class CaptureSink : public cmdch::Sink {
public:
  std::vector<Message> messages;

  void deliver(const char* text, bool is_alert) override { messages.push_back({ text, is_alert }); }

  std::vector<std::string> alerts() const {
    std::vector<std::string> result;
    for (const Message& message : messages) {
      if (message.is_alert) {
        result.push_back(message.text);
      }
    }
    return result;
  }
};

// A radio that counts what the test lets it "hear".
class FakeRadio : public det::ScanBackend {
public:
  bool wifi_can_start = true;
  bool wifi_on = false;
  bool ble_on = false;
  int wifi_starts = 0;
  int wifi_stops = 0;
  int ble_starts = 0;
  int ble_stops = 0;
  bool frame_queue = false;
  int frame_queue_switches = 0;
  bool guard_listening = false;
  guard::DisconnectCollector collector;

  bool startWifi() override {
    if (!wifi_can_start) {
      return false;
    }
    wifi_on = true;
    wifi_starts++;
    return true;
  }
  void stopWifi() override {
    wifi_on = false;
    wifi_stops++;
  }
  bool startBle() override {
    ble_on = true;
    ble_starts++;
    return true;
  }
  void stopBle() override {
    ble_on = false;
    ble_stops++;
  }
  const char* wifiError() const override { return wifi_can_start ? "" : "WiFi is used for the app connection"; }
  const char* bleError() const override { return ""; }
  void loop(uint32_t) override { }
  void readCounters(det::ScanCounters&) const override { }
  bool pollFrame(det::Frame&) override { return false; }
  void setFrameQueue(bool on) override {
    frame_queue = on;
    frame_queue_switches++;
  }
  void setGuardListening(bool on) override { guard_listening = on; }
  bool takeDisconnects(guard::DisconnectReport& dest) override {
    collector.take(dest);
    return true;
  }

  // 'count' disconnect frames about one network arrive, as the radio task would count them.
  void hear(const Address& network, int count, bool to_everyone = false, uint8_t subtype = 12, int8_t rssi = -50,
            uint8_t channel = 6) {
    if (!wifi_on || !guard_listening) {
      return;
    }
    Bytes frame = disconnectFrame(subtype, to_everyone ? EVERYONE : PHONE, network, network, 7);
    guard::Disconnect disconnect;
    ASSERT_TRUE(guard::readDisconnect(frame.data(), frame.size(), disconnect));
    for (int i = 0; i < count; i++) {
      collector.add(disconnect, rssi, channel);
    }
  }
};

// Settings storage that outlives a Rig, so a test can "restart" the module.
class FakeGuardStore : public guard::GuardStore {
public:
  bool has_data = false;
  bool can_save = true;
  bool damaged = false;
  int saves = 0;
  guard::GuardSettings stored;

  bool load(guard::GuardSettings& dest) override {
    if (!has_data) {
      return false;
    }
    dest = stored;
    return true;
  }
  bool save(const guard::GuardSettings& src) override {
    if (!can_save) {
      return false;
    }
    stored = src;
    has_data = true;
    saves++;
    return true;
  }
  bool damagedDataFound() const override { return damaged; }
};

struct Rig {
  CaptureSink sink;
  FakeRadio radio;
  FakeGuardStore own_store;
  FakeGuardStore& store;
  guard::GuardModule guard_module;
  cmdch::CommandChannel channel;
  uint32_t now;

  explicit Rig(uint32_t boot_time = 1000) : Rig(own_store, boot_time) { }

  // with storage shared between rigs: what one stored, the next one finds at its start
  explicit Rig(FakeGuardStore& shared_store, uint32_t boot_time = 1000)
      : store(shared_store), guard_module(radio, shared_store), channel(sink, 154), now(boot_time) {
    guard_module.begin();
    channel.addModule(&guard_module);
    channel.loop(now);
  }

  std::string run(const std::string& command) {
    size_t before = sink.messages.size();
    channel.submit(command.c_str(), command.size());
    channel.loop(now);
    std::string answer;
    for (size_t i = before; i < sink.messages.size(); i++) {
      if (!sink.messages[i].is_alert) {
        answer += (answer.empty() ? "" : "\n") + sink.messages[i].text;
      }
    }
    return answer;
  }

  // lets time pass, with the main loop running ten times a second
  void advance(uint32_t millis) {
    while (millis > 0) {
      uint32_t step = millis < 100 ? millis : 100;
      now += step;
      millis -= step;
      channel.loop(now);
    }
  }
};

}  // namespace

/* ------------------------------------- frames ------------------------------------- */

TEST(GuardFrames, ReadsDeauthenticationAndDisassociation) {
  guard::Disconnect disconnect;
  Bytes deauth = disconnectFrame(12, PHONE, HOME, HOME, 7);
  ASSERT_TRUE(guard::readDisconnect(deauth.data(), deauth.size(), disconnect));
  EXPECT_EQ(disconnect.kind, guard::DISCONNECT_DEAUTH);
  EXPECT_FALSE(disconnect.to_everyone);
  EXPECT_EQ(memcmp(disconnect.network, HOME.bytes, 6), 0);
  EXPECT_EQ(disconnect.reason, 7);

  // sent "by the device" to the access point: the network is still the third address
  Bytes disassoc = disconnectFrame(10, HOME, PHONE, HOME, 0x0108);
  ASSERT_TRUE(guard::readDisconnect(disassoc.data(), disassoc.size(), disconnect));
  EXPECT_EQ(disconnect.kind, guard::DISCONNECT_DISASSOC);
  EXPECT_EQ(memcmp(disconnect.network, HOME.bytes, 6), 0);
  EXPECT_EQ(disconnect.reason, 0x0108);

  Bytes to_all = disconnectFrame(12, EVERYONE, HOME, HOME, 1);
  ASSERT_TRUE(guard::readDisconnect(to_all.data(), to_all.size(), disconnect));
  EXPECT_TRUE(disconnect.to_everyone);
}

TEST(GuardFrames, OtherFramesAreNotDisconnects) {
  guard::Disconnect disconnect;
  for (int subtype = 0; subtype < 16; subtype++) {
    Bytes frame = disconnectFrame((uint8_t)subtype, PHONE, HOME, HOME, 7);
    EXPECT_EQ(guard::readDisconnect(frame.data(), frame.size(), disconnect), subtype == 10 || subtype == 12)
        << "subtype " << subtype;
  }
  Bytes data_frame = disconnectFrame(12, PHONE, HOME, HOME, 7);
  data_frame[0] |= 0x08;   // type "data": the same subtype bits mean something else there
  EXPECT_FALSE(guard::readDisconnect(data_frame.data(), data_frame.size(), disconnect));
}

TEST(GuardFrames, ShortAndEncryptedFramesAreHandled) {
  guard::Disconnect disconnect;
  Bytes frame = disconnectFrame(12, PHONE, HOME, HOME, 7);
  for (size_t len = 0; len < 24; len++) {
    EXPECT_FALSE(guard::readDisconnect(frame.data(), len, disconnect)) << "length " << len;
  }
  // header only, or one byte of the reason: counted, the reason is unknown
  ASSERT_TRUE(guard::readDisconnect(frame.data(), 24, disconnect));
  EXPECT_EQ(disconnect.reason, 0);
  ASSERT_TRUE(guard::readDisconnect(frame.data(), 25, disconnect));
  EXPECT_EQ(disconnect.reason, 0);

  frame[1] |= 0x40;   // a network that protects these frames encrypts what follows the header
  ASSERT_TRUE(guard::readDisconnect(frame.data(), frame.size(), disconnect));
  EXPECT_EQ(disconnect.reason, 0);
}

/* ------------------------------------ collector ------------------------------------ */

TEST(GuardCollector, CountsPerNetworkAndStartsAfresh) {
  guard::DisconnectCollector collector;
  guard::Disconnect to_phone = heardDisconnect(HOME);
  guard::Disconnect to_all = heardDisconnect(HOME, guard::DISCONNECT_DEAUTH, true);
  guard::Disconnect office = heardDisconnect(OFFICE, guard::DISCONNECT_DISASSOC, false, 8);

  collector.add(to_phone, -60, 1);
  collector.add(to_phone, -40, 1);
  collector.add(to_all, -70, 6);
  collector.add(office, -80, 11);

  guard::DisconnectReport report;
  collector.take(report);
  ASSERT_EQ(report.count, 2);
  EXPECT_EQ(memcmp(report.buckets[0].network, HOME.bytes, 6), 0);
  EXPECT_EQ(report.buckets[0].frames, 3);
  EXPECT_EQ(report.buckets[0].to_everyone, 1);
  EXPECT_EQ(report.buckets[0].deauth, 3);
  EXPECT_EQ(report.buckets[0].strongest_rssi, -40);
  EXPECT_EQ(report.buckets[0].channel, 1);   // where it was loudest, not where it was heard last
  EXPECT_EQ(report.buckets[1].frames, 1);
  EXPECT_EQ(report.buckets[1].deauth, 0);
  EXPECT_EQ(report.buckets[1].strongest_rssi, -80);
  EXPECT_EQ(report.other_frames, 0u);

  collector.take(report);
  EXPECT_EQ(report.count, 0);
  EXPECT_EQ(report.other_frames, 0u);
}

TEST(GuardCollector, MoreNetworksThanPlacesAreCountedTogether) {
  guard::DisconnectCollector collector;
  for (int n = 0; n < guard::DISCONNECT_BUCKETS + 5; n++) {
    guard::Disconnect frame = heardDisconnect(numbered(n));
    collector.add(frame, (int8_t)(-90 + n), 6);
    collector.add(frame, (int8_t)(-90 + n), 6);
  }
  guard::DisconnectReport report;
  collector.take(report);
  EXPECT_EQ(report.count, guard::DISCONNECT_BUCKETS);
  EXPECT_EQ(report.other_frames, 10u);
  EXPECT_EQ(report.other_strongest_rssi, -90 + guard::DISCONNECT_BUCKETS + 4);
}

TEST(GuardCollector, CountersStopAtTheirLimitInsteadOfWrapping) {
  guard::DisconnectCollector collector;
  guard::Disconnect frame = heardDisconnect(HOME, guard::DISCONNECT_DEAUTH, true);
  for (int i = 0; i < 70000; i++) {
    collector.add(frame, -50, 6);
  }
  guard::DisconnectReport report;
  collector.take(report);
  ASSERT_EQ(report.count, 1);
  EXPECT_EQ(report.buckets[0].frames, 65535);
  EXPECT_EQ(report.buckets[0].to_everyone, 65535);
  EXPECT_EQ(report.buckets[0].deauth, 65535);
}

/* --------------------------------- sharing the radio --------------------------------- */

TEST(RadioShare, TheRadioRunsWhileAnyUserWantsIt) {
  FakeRadio radio;
  det::RadioShare share(radio);
  det::RadioUser detector(share, 1, true);
  det::RadioUser guard_user(share, 2, false);

  EXPECT_TRUE(guard_user.startWifi());
  EXPECT_TRUE(radio.wifi_on);
  EXPECT_TRUE(detector.startWifi());
  EXPECT_EQ(radio.wifi_starts, 1);   // already running: not started again

  detector.stopWifi();
  EXPECT_TRUE(radio.wifi_on);        // the guard still listens
  EXPECT_EQ(radio.wifi_stops, 0);
  guard_user.stopWifi();
  EXPECT_FALSE(radio.wifi_on);
  EXPECT_EQ(radio.wifi_stops, 1);

  guard_user.stopWifi();             // stopping what is not running does nothing
  detector.stopWifi();
  EXPECT_EQ(radio.wifi_stops, 1);
}

TEST(RadioShare, BluetoothIsSharedSeparately) {
  FakeRadio radio;
  det::RadioShare share(radio);
  det::RadioUser detector(share, 1, true);
  det::RadioUser guard_user(share, 2, false);

  EXPECT_TRUE(detector.startWifi());
  EXPECT_TRUE(detector.startBle());
  EXPECT_TRUE(guard_user.startWifi());
  detector.stopWifi();
  detector.stopBle();
  EXPECT_TRUE(radio.wifi_on);
  EXPECT_FALSE(radio.ble_on);
  EXPECT_EQ(radio.ble_stops, 1);
}

TEST(RadioShare, FramesAreCollectedOnlyWhileSomebodyFetchesThem) {
  FakeRadio radio;
  det::RadioShare share(radio);
  det::RadioUser detector(share, 1, true);
  det::RadioUser guard_user(share, 2, false);

  guard_user.startWifi();
  EXPECT_FALSE(radio.frame_queue);   // the guard does not fetch frames: nothing piles up

  detector.startBle();
  EXPECT_TRUE(radio.frame_queue);
  detector.startWifi();
  EXPECT_EQ(radio.frame_queue_switches, 1);   // switched on once, not for every radio

  detector.stopBle();
  EXPECT_TRUE(radio.frame_queue);    // still listening on WiFi
  detector.stopWifi();
  EXPECT_FALSE(radio.frame_queue);   // off again: when the detector comes back, the queue starts empty
  EXPECT_TRUE(radio.wifi_on);
}

TEST(RadioShare, AStartThatFailsLeavesNoTrace) {
  FakeRadio radio;
  radio.wifi_can_start = false;
  det::RadioShare share(radio);
  det::RadioUser detector(share, 1, true);
  det::RadioUser guard_user(share, 2, false);

  EXPECT_FALSE(detector.startWifi());
  EXPECT_FALSE(radio.frame_queue);
  EXPECT_STREQ(detector.wifiError(), "WiFi is used for the app connection");

  radio.wifi_can_start = true;
  EXPECT_TRUE(guard_user.startWifi());
  detector.stopWifi();               // never started: must not stop the guard's radio
  EXPECT_TRUE(radio.wifi_on);
}

/* -------------------------------------- control -------------------------------------- */

TEST(Guard, IsOffUntilSwitchedOn) {
  Rig rig;
  EXPECT_EQ(rig.run("guard"), "guard OFF, autostart off");
  EXPECT_FALSE(rig.radio.wifi_on);

  EXPECT_EQ(rig.run("guard on"), "Guard ON: watching WiFi for attacks");
  EXPECT_TRUE(rig.radio.wifi_on);
  EXPECT_TRUE(rig.radio.guard_listening);
  EXPECT_EQ(rig.run("guard on"), "Guard is already ON");

  rig.advance(65000);
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 1m 05s\ndisconnect frames: 0 (0 to all devices), repeats: 0\nattacks now: 0 | alerts: 0");

  EXPECT_EQ(rig.run("Guard OFF"), "Guard OFF");
  EXPECT_FALSE(rig.radio.wifi_on);
  EXPECT_FALSE(rig.radio.guard_listening);
  EXPECT_EQ(rig.run("guard off"), "Guard is already OFF");
}

TEST(Guard, SaysWhyItCannotStart) {
  Rig rig;
  rig.radio.wifi_can_start = false;
  EXPECT_EQ(rig.run("guard on"), "Guard NOT started: wifi unavailable (WiFi is used for the app connection)");
  EXPECT_EQ(rig.run("guard"), "guard OFF, autostart off");
}

TEST(Guard, UnknownSubcommandShowsUsageAndOtherCommandsAreNotTaken) {
  Rig rig;
  EXPECT_EQ(rig.run("guard bogus"), "Usage: guard [on|off|list] | guard autostart on|off");
  EXPECT_EQ(rig.run("guardian"), "Unknown command 'guardian'. Send 'help'.");
  EXPECT_NE(rig.run("help").find("guard - WiFi attack watch; guard on|off"), std::string::npos);
}

/* -------------------------------------- attacks -------------------------------------- */

TEST(Guard, AFewDisconnectsAreNormalLife) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hear(HOME, 3);
  rig.advance(4000);
  rig.radio.hear(HOME, 3);
  rig.advance(4000);
  rig.radio.hear(HOME, 3);   // nine within ten seconds: one short of the limit
  rig.advance(60000);
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 1m 08s\ndisconnect frames: 9 (0 to all devices), repeats: 0\nattacks now: 0 | alerts: 0");
  EXPECT_EQ(rig.run("guard list"), "No attacks now");
}

TEST(Guard, AFloodOnOneNetworkRaisesAnAlert) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hear(HOME, 6, false, 12, -52, 11);
  rig.advance(2000);
  EXPECT_TRUE(rig.sink.alerts().empty());
  rig.radio.hear(HOME, 8, false, 12, -48, 11);
  rig.advance(300);

  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 11, 14 frames in 2 s, from the network, reason 7, rssi -48");
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 2s\ndisconnect frames: 14 (0 to all devices), repeats: 0\nattacks now: 1 | alerts: 1");
}

TEST(Guard, TheChannelReportedIsWhereTheFramesAreLoudest) {
  Rig rig;
  rig.run("guard on");
  // an attack on channel 11 is also heard, weaker, while the radio is on 10 and 12
  rig.radio.hear(HOME, 4, false, 12, -75, 10);
  rig.advance(300);
  rig.radio.hear(HOME, 4, false, 12, -40, 11);
  rig.advance(300);
  rig.radio.hear(HOME, 4, false, 12, -70, 12);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 11, 12 frames in 1 s, from the network, reason 7, rssi -40");
  rig.radio.hear(HOME, 30, false, 12, -72, 12);
  rig.advance(300);
  EXPECT_NE(rig.run("guard list").find(" ch 11, "), std::string::npos);
}

TEST(Guard, FramesToAllDevicesAreReportedSooner) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hear(HOME, 3, true);
  rig.advance(300);
  EXPECT_TRUE(rig.sink.alerts().empty());
  rig.radio.hear(HOME, 1, true);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 4 frames in 1 s (to all devices), from the network, reason 7, rssi -50");
}

TEST(Guard, DisassociationsAreNamedAsSuch) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hear(HOME, 12, false, 10);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "WIFI ATTACK: disassociation flood on 02:47:55:41:52:44 ch 6, 12 frames in 1 s, from the network, reason 7, rssi -50");
}

TEST(Guard, AnAttackThatGoesOnIsNotRepeatedButRemindedOf) {
  Rig rig;
  rig.run("guard on");
  for (int second = 0; second < 310; second++) {   // 20 frames heard every second for over five minutes
    rig.radio.hear(HOME, 20, false, 12, (int8_t)(second == 100 ? -41 : -55));
    rig.advance(1000);
  }
  std::vector<std::string> alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 2u);
  EXPECT_EQ(alerts[0], "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 20 frames in 1 s, from the network, reason 7, rssi -55");
  EXPECT_EQ(alerts[1],
            "WIFI ATTACK goes on: deauth flood on 02:47:55:41:52:44 ch 6, 5m 00s, 6020 frames, from the network, reason 7, strongest rssi -41");
  EXPECT_EQ(rig.run("guard list"), "1. deauth flood on 02:47:55:41:52:44 ch 6, 5m 09s, 6200 frames, from the network, reason 7, strongest rssi -41");
}

TEST(Guard, TheEndOfAnAttackIsReportedWithASummary) {
  Rig rig;
  rig.run("guard on");
  for (int second = 0; second < 80; second++) {
    rig.radio.hear(HOME, 5, false, 12, (int8_t)(second == 40 ? -39 : -60));
    rig.advance(1000);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);

  rig.advance(guard::ATTACK_OVER_MILLIS - 1500);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);   // not yet: it may only be a gap
  rig.advance(2000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1],
            "WIFI ATTACK over: deauth flood on 02:47:55:41:52:44 ch 6, lasted 1m 19s, 400 frames, from the network, reason 7, strongest rssi -39");
  EXPECT_EQ(rig.run("guard list"), "No attacks now");

  // the same network attacked again later is a new attack
  rig.radio.hear(HOME, 15);
  rig.advance(300);
  EXPECT_EQ(rig.sink.alerts().size(), 3u);
}

TEST(Guard, AGapShorterThanTheLimitDoesNotEndTheAttack) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hear(HOME, 15);
  rig.advance(guard::ATTACK_OVER_MILLIS - 2000);
  rig.radio.hear(HOME, 15);
  rig.advance(guard::ATTACK_OVER_MILLIS - 2000);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  rig.advance(3000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_NE(rig.sink.alerts()[1].find("30 frames"), std::string::npos);
}

TEST(Guard, TwoNetworksAreFollowedSeparately) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hear(HOME, 12, false, 12, -50, 1);
  rig.radio.hear(OFFICE, 12, false, 12, -70, 11);
  rig.advance(300);
  std::vector<std::string> alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 2u);
  EXPECT_NE(alerts[0].find("02:47:55:41:52:44 ch 1,"), std::string::npos);
  EXPECT_NE(alerts[1].find("02:47:55:41:52:45 ch 11,"), std::string::npos);
  EXPECT_EQ(rig.run("guard list"),
            "1. deauth flood on 02:47:55:41:52:44 ch 1, 0s, 12 frames, from the network, reason 7, strongest rssi -50\n"
            "2. deauth flood on 02:47:55:41:52:45 ch 11, 0s, 12 frames, from the network, reason 7, strongest rssi -70");
}

TEST(Guard, FramesSpreadThinlyOverManyNetworksAreAnAttackToo) {
  Rig rig;
  rig.run("guard on");
  // three frames each about 12 networks: none reaches its own limit
  for (int n = 0; n < 12; n++) {
    rig.radio.hear(numbered(n), 3, false, 12, (int8_t)(-70 + n));
    rig.advance(300);
  }
  std::vector<std::string> alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 1u);
  EXPECT_EQ(alerts[0], "WIFI ATTACK: disconnect flood on many networks, 30 frames in 3 s, rssi -61");
}

TEST(Guard, AFloodOnOneNetworkIsNotAlsoReportedAsManyNetworks) {
  Rig rig;
  rig.run("guard on");
  for (int second = 0; second < 20; second++) {
    rig.radio.hear(HOME, 40);
    rig.advance(1000);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_NE(rig.sink.alerts()[0].find("02:47:55:41:52:44"), std::string::npos);
}

TEST(Guard, MoreNetworksThanItCanFollowStillCount) {
  Rig rig;
  rig.run("guard on");
  for (int n = 0; n < 40; n++) {   // far more than the table of networks holds
    rig.radio.hear(numbered(n), 1);
  }
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_NE(rig.sink.alerts()[0].find("many networks, 40 frames"), std::string::npos);
  EXPECT_NE(rig.run("guard").find("disconnect frames: 40 "), std::string::npos);
}

TEST(Guard, SwitchingOffDuringAnAttackSendsNoSummary) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hear(HOME, 20);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  rig.run("guard off");
  rig.advance(120000);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);

  // and what was counted before does not come back when it is switched on again
  rig.run("guard on");
  rig.advance(1000);
  EXPECT_EQ(rig.run("guard list"), "No attacks now");
}

TEST(Guard, WorksAcrossTheWrapAroundOfTheMillisecondCounter) {
  Rig rig(0xFFFFFFFFu - 20000);
  rig.run("guard on");
  for (int second = 0; second < 40; second++) {   // the counter wraps in the middle of the attack
    rig.radio.hear(HOME, 5);
    rig.advance(1000);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  rig.advance(guard::ATTACK_OVER_MILLIS + 1000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1],
            "WIFI ATTACK over: deauth flood on 02:47:55:41:52:44 ch 6, lasted 39s, 200 frames, from the network, reason 7, strongest rssi -50");
}

/* ------------------------- repetitions, directions, reasons ------------------------- */

TEST(GuardFrames, ReadsSenderDirectionRepeatMarkAndRunningNumber) {
  guard::Disconnect disconnect;
  Bytes from_network = disconnectFrame(12, PHONE, HOME, HOME, 7);
  from_network[22] = 0x34;
  from_network[23] = 0x12;
  ASSERT_TRUE(guard::readDisconnect(from_network.data(), from_network.size(), disconnect));
  EXPECT_TRUE(disconnect.from_network);
  EXPECT_FALSE(disconnect.marked_repeat);
  EXPECT_EQ(disconnect.sequence, 0x1234);
  EXPECT_EQ(memcmp(disconnect.sender, HOME.bytes, 6), 0);

  Bytes from_device = disconnectFrame(12, HOME, PHONE, HOME, 3);
  from_device[1] |= 0x08;   // marked as a repetition
  ASSERT_TRUE(guard::readDisconnect(from_device.data(), from_device.size(), disconnect));
  EXPECT_FALSE(disconnect.from_network);
  EXPECT_TRUE(disconnect.marked_repeat);
  EXPECT_EQ(memcmp(disconnect.sender, PHONE.bytes, 6), 0);
}

TEST(GuardCollector, ARepeatedFrameIsCountedApart) {
  guard::DisconnectCollector collector;
  guard::Disconnect frame = heardDisconnect(HOME);
  frame.sequence = 100;
  collector.add(frame, -50, 6);          // the frame itself
  frame.marked_repeat = true;
  for (int i = 0; i < 7; i++) {
    collector.add(frame, -50, 6);        // sent again and again: nobody answered
  }
  guard::DisconnectReport report;
  collector.take(report);
  ASSERT_EQ(report.count, 1);
  EXPECT_EQ(report.buckets[0].frames, 1);
  EXPECT_EQ(report.buckets[0].repeats, 7);

  // more repetitions after the main loop has fetched the counts are still repetitions
  collector.add(frame, -50, 6);
  collector.take(report);
  ASSERT_EQ(report.count, 1);
  EXPECT_EQ(report.buckets[0].frames, 0);
  EXPECT_EQ(report.buckets[0].repeats, 1);
}

TEST(GuardCollector, ARepetitionWhoseOriginalWasMissedCountsOnce) {
  // the radio was on another channel when the frame went out first
  guard::DisconnectCollector collector;
  guard::Disconnect frame = heardDisconnect(HOME);
  frame.sequence = 100;
  frame.marked_repeat = true;
  for (int i = 0; i < 5; i++) {
    collector.add(frame, -50, 6);
  }
  guard::DisconnectReport report;
  collector.take(report);
  ASSERT_EQ(report.count, 1);
  EXPECT_EQ(report.buckets[0].frames, 1);
  EXPECT_EQ(report.buckets[0].repeats, 4);
}

TEST(GuardCollector, MarkingFreshFramesAsRepetitionsDoesNotHideThem) {
  // an attacker sets the mark on every frame; devices still act on each one,
  // because the running numbers differ
  guard::DisconnectCollector collector;
  guard::Disconnect frame = heardDisconnect(HOME);
  frame.marked_repeat = true;
  for (int i = 0; i < 20; i++) {
    frame.sequence = (uint16_t)(i * 16);
    collector.add(frame, -50, 6);
  }
  guard::DisconnectReport report;
  collector.take(report);
  ASSERT_EQ(report.count, 1);
  EXPECT_EQ(report.buckets[0].frames, 20);
  EXPECT_EQ(report.buckets[0].repeats, 0);
}

TEST(GuardCollector, UnmarkedFramesWithOneRunningNumberAllCount) {
  // simple attack tools never change the number, and do not mark anything
  guard::DisconnectCollector collector;
  guard::Disconnect frame = heardDisconnect(HOME);
  frame.sequence = 0;
  for (int i = 0; i < 20; i++) {
    collector.add(frame, -50, 6);
  }
  guard::DisconnectReport report;
  collector.take(report);
  EXPECT_EQ(report.buckets[0].frames, 20);
  EXPECT_EQ(report.buckets[0].repeats, 0);
}

TEST(GuardCollector, RepetitionsAreToldApartPerSender) {
  // frames in the name of the access point and of the device, interleaved, as tools send them
  guard::DisconnectCollector collector;
  guard::Disconnect from_network = heardDisconnect(HOME);
  from_network.sequence = 100;
  guard::Disconnect from_device = heardDisconnect(HOME);
  memcpy(from_device.sender, PHONE.bytes, 6);
  from_device.from_network = false;
  from_device.sequence = 100;   // by coincidence the same number
  from_device.reason = 3;

  collector.add(from_network, -50, 6);
  collector.add(from_device, -50, 6);
  from_network.marked_repeat = true;
  from_device.marked_repeat = true;
  collector.add(from_network, -50, 6);
  collector.add(from_device, -50, 6);

  guard::DisconnectReport report;
  collector.take(report);
  ASSERT_EQ(report.count, 1);
  EXPECT_EQ(report.buckets[0].frames, 2);
  EXPECT_EQ(report.buckets[0].repeats, 2);
  EXPECT_EQ(report.buckets[0].from_network, 1);
  EXPECT_TRUE(report.buckets[0].reasons_differ);
}

TEST(GuardCollector, ManySendersDoNotConfuseTheRepetitionCheck) {
  guard::DisconnectCollector collector;
  guard::DisconnectReport report;
  // far more senders than it remembers: each new frame must still count once
  for (int n = 0; n < 200; n++) {
    guard::Disconnect frame = heardDisconnect(HOME);
    memcpy(frame.sender, numbered(n).bytes, 6);
    frame.from_network = false;
    frame.sequence = 7;
    frame.marked_repeat = true;
    collector.add(frame, -50, 6);
    collector.add(frame, -50, 6);
  }
  collector.take(report);
  ASSERT_EQ(report.count, 1);
  EXPECT_EQ(report.buckets[0].frames, 200);
  EXPECT_EQ(report.buckets[0].repeats, 200);
}

namespace {

// What a router does when a device does not answer: 'count' disconnects, each sent once
// and then repeated 'repeats' times with the same running number.
void hearRouterGivingUp(FakeRadio& radio, const Address& network, int count, int repeats, uint16_t first_number) {
  for (int i = 0; i < count; i++) {
    guard::Disconnect frame = heardDisconnect(network);
    frame.sequence = (uint16_t)(first_number + i * 16);
    radio.collector.add(frame, -59, 11);
    frame.marked_repeat = true;
    for (int r = 0; r < repeats; r++) {
      radio.collector.add(frame, -59, 11);
    }
  }
}

}  // namespace

TEST(Guard, ARouterRepeatingAFewDisconnectsIsNotAnAttack) {
  // the night of 2026-12-03: twelve frames within a tenth of a second, then nothing
  Rig rig;
  rig.run("guard on");
  hearRouterGivingUp(rig.radio, HOME, 2, 5, 1600);   // 2 disconnects, 12 frames on the air
  rig.advance(60000);
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_NE(rig.run("guard").find("disconnect frames: 2 (0 to all devices), repeats: 10"), std::string::npos);
}

TEST(Guard, TwelveDifferentFramesInOneBurstStillAreAnAttack) {
  // the other reading of that night: a slice of a tool's one-second burst
  Rig rig;
  rig.run("guard on");
  hearRouterGivingUp(rig.radio, HOME, 12, 0, 1600);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 11, 12 frames in 1 s, from the network, reason 7, rssi -59");
}

TEST(Guard, RepetitionsAreShownButDoNotCountTowardsTheLimit) {
  Rig rig;
  rig.run("guard on");
  hearRouterGivingUp(rig.radio, HOME, 9, 7, 1600);   // 72 frames on the air, 9 disconnects
  rig.advance(300);
  EXPECT_TRUE(rig.sink.alerts().empty());
  hearRouterGivingUp(rig.radio, HOME, 3, 7, 3200);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  rig.advance(guard::ATTACK_OVER_MILLIS + 1000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1],
            "WIFI ATTACK over: deauth flood on 02:47:55:41:52:44 ch 11, lasted 0s, 12 frames (+84 repeats), "
            "from the network, reason 7, strongest rssi -59");
}

TEST(Guard, FramesInBothDirectionsAndDifferentReasonsAreSaid) {
  Rig rig;
  rig.run("guard on");
  for (int i = 0; i < 8; i++) {
    guard::Disconnect from_network = heardDisconnect(HOME);
    from_network.sequence = (uint16_t)(i * 16);
    rig.radio.collector.add(from_network, -45, 6);
    guard::Disconnect from_device = heardDisconnect(HOME);
    memcpy(from_device.sender, PHONE.bytes, 6);
    from_device.from_network = false;
    from_device.sequence = (uint16_t)(i * 16);
    rig.radio.collector.add(from_device, -45, 6);
  }
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 16 frames in 1 s, both ways, reason 7, rssi -45");

  guard::Disconnect other_reason = heardDisconnect(HOME, guard::DISCONNECT_DEAUTH, false, 1);
  other_reason.sequence = 999;
  rig.radio.collector.add(other_reason, -45, 6);
  rig.advance(300);
  EXPECT_NE(rig.run("guard list").find("17 frames, both ways, reasons vary, strongest rssi -45"), std::string::npos);
}

TEST(Guard, FramesInTheNameOfDevicesOnlyAreSaid) {
  Rig rig;
  rig.run("guard on");
  for (int i = 0; i < 12; i++) {
    guard::Disconnect from_device = heardDisconnect(HOME, guard::DISCONNECT_DEAUTH, false, 0);
    memcpy(from_device.sender, PHONE.bytes, 6);
    from_device.from_network = false;
    from_device.sequence = (uint16_t)(i * 16);
    rig.radio.collector.add(from_device, -45, 6);
  }
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  // no readable reason (encrypted frames): none is named
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 12 frames in 1 s, from devices, rssi -45");
}

/* ------------------------------------- autostart ------------------------------------- */

TEST(GuardAutostart, IsOffByDefaultAndStoredWhenSet) {
  FakeGuardStore store;
  Rig rig(store);
  EXPECT_EQ(rig.run("guard"), "guard OFF, autostart off");

  EXPECT_EQ(rig.run("guard autostart on"), "Guard autostart on");
  EXPECT_TRUE(store.stored.autostart);
  EXPECT_EQ(store.saves, 1);
  EXPECT_EQ(rig.run("guard"), "guard OFF, autostart on");   // the setting is for the next start, not for now
  EXPECT_FALSE(rig.radio.wifi_on);

  EXPECT_EQ(rig.run("GUARD AUTOSTART OFF"), "Guard autostart off");
  EXPECT_FALSE(store.stored.autostart);
  EXPECT_EQ(rig.run("guard autostart"), "Usage: guard autostart on|off");
  EXPECT_EQ(rig.run("guard autostart maybe"), "Usage: guard autostart on|off");
  EXPECT_EQ(store.saves, 2);
}

TEST(GuardAutostart, StartsByItselfAfterARestartAndSaysSo) {
  FakeGuardStore store;
  {
    Rig rig(store);
    rig.run("guard autostart on");
  }
  Rig rig(store);   // the restart
  EXPECT_FALSE(rig.radio.wifi_on);   // not at once: the rest of the firmware starts first
  rig.advance(guard::GUARD_AUTOSTART_DELAY_MILLIS - 200);
  EXPECT_FALSE(rig.radio.wifi_on);
  rig.advance(300);
  EXPECT_TRUE(rig.radio.wifi_on);
  EXPECT_TRUE(rig.radio.guard_listening);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "Guard started after reboot");
  EXPECT_EQ(rig.run("guard").substr(0, 33), "guard ON, autostart on, running 0");

  // and it works: an attack is reported
  rig.radio.hear(HOME, 20);
  rig.advance(300);
  EXPECT_EQ(rig.sink.alerts().size(), 2u);
}

TEST(GuardAutostart, DoesNothingWhenOff) {
  FakeGuardStore store;
  Rig rig(store);
  rig.advance(60000);
  EXPECT_FALSE(rig.radio.wifi_on);
  EXPECT_TRUE(rig.sink.alerts().empty());
}

TEST(GuardAutostart, ACommandBeforeTheDelayDecides) {
  FakeGuardStore store;
  store.has_data = true;
  store.stored.autostart = true;
  {
    Rig rig(store);
    rig.advance(2000);
    EXPECT_EQ(rig.run("guard off"), "Guard is already OFF");   // "do not start"
    rig.advance(60000);
    EXPECT_FALSE(rig.radio.wifi_on);
    EXPECT_TRUE(rig.sink.alerts().empty());
  }
  {
    Rig rig(store);
    rig.advance(2000);
    rig.run("guard on");   // started by hand: no "started after reboot" on top
    rig.advance(60000);
    EXPECT_TRUE(rig.radio.wifi_on);
    EXPECT_EQ(rig.radio.wifi_starts, 1);
    EXPECT_TRUE(rig.sink.alerts().empty());
  }
}

TEST(GuardAutostart, AFailedStartIsReportedOnce) {
  FakeGuardStore store;
  store.has_data = true;
  store.stored.autostart = true;
  Rig rig(store);
  rig.radio.wifi_can_start = false;
  rig.advance(60000);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "Guard autostart FAILED: wifi unavailable (WiFi is used for the app connection)");
  EXPECT_EQ(rig.run("guard"), "guard OFF, autostart on");
}

TEST(GuardAutostart, WorksAcrossTheWrapAroundOfTheMillisecondCounter) {
  FakeGuardStore store;
  store.has_data = true;
  store.stored.autostart = true;
  Rig rig(store, 0xFFFFFFFFu - 3000);
  rig.advance(guard::GUARD_AUTOSTART_DELAY_MILLIS - 500);
  EXPECT_FALSE(rig.radio.wifi_on);
  rig.advance(1000);
  EXPECT_TRUE(rig.radio.wifi_on);
}

TEST(GuardAutostart, StorageProblemsAreVisible) {
  FakeGuardStore store;
  Rig rig(store);
  store.can_save = false;
  EXPECT_EQ(rig.run("guard autostart on"), "Guard autostart on (NOT saved: storage error)");

  store.damaged = true;
  EXPECT_EQ(rig.run("guard"), "guard OFF, autostart on\nstorage: a damaged file was ignored");
  rig.run("guard on");
  EXPECT_NE(rig.run("guard").find("\nstorage: a damaged file was ignored"), std::string::npos);
}

/* ------------------------------- the guard's stored data ------------------------------- */

namespace {

// Files in memory; a write can be cut short, as by a power failure.
class MemoryFiles : public det::BlobFiles {
public:
  std::map<std::string, Bytes> files;
  int cut_write_after = -1;   // bytes of the next write that reach storage; -1 = all

  size_t read(const char* path, uint8_t* dest, size_t max_len) override {
    auto found = files.find(path);
    if (found == files.end()) {
      return 0;
    }
    size_t len = found->second.size() < max_len ? found->second.size() : max_len;
    if (len > 0) {
      memcpy(dest, found->second.data(), len);
    }
    return len;
  }
  bool write(const char* path, const uint8_t* src, size_t len) override {
    if (cut_write_after >= 0) {
      size_t kept = (size_t)cut_write_after < len ? (size_t)cut_write_after : len;
      Bytes& file = files[path];
      if (file.size() < kept) {
        file.resize(kept);
      }
      if (kept > 0) {
        memcpy(file.data(), src, kept);   // in place: the rest of the old file stays
      }
      cut_write_after = -1;
      return false;
    }
    files[path] = Bytes(src, src + len);
    return true;
  }
  bool remove(const char* path) override { return files.erase(path) > 0; }
};

struct StoreBoot {
  uint8_t work[guard::GUARD_STORE_WORK_SIZE];
  guard::SealedGuardStore store;

  explicit StoreBoot(MemoryFiles& files) : store(files, work, sizeof(work)) { }
};

}  // namespace

TEST(GuardStore, SettingsRoundTripAndDamagedDataIsRejected) {
  guard::GuardSettings settings;
  settings.autostart = true;
  uint8_t blob[guard::GUARD_SETTINGS_BLOB_SIZE];
  guard::encodeGuardSettings(settings, blob);

  guard::GuardSettings decoded;
  ASSERT_TRUE(guard::decodeGuardSettings(blob, sizeof(blob), decoded));
  EXPECT_TRUE(decoded.autostart);

  guard::GuardSettings untouched;
  EXPECT_FALSE(guard::decodeGuardSettings(blob, sizeof(blob) - 1, untouched));
  for (size_t i = 0; i < 4; i++) {   // magic, version, and flags this version does not know
    uint8_t damaged[guard::GUARD_SETTINGS_BLOB_SIZE];
    memcpy(damaged, blob, sizeof(blob));
    damaged[i] ^= 0x80;
    EXPECT_FALSE(guard::decodeGuardSettings(damaged, sizeof(damaged), untouched)) << "byte " << i;
  }
  EXPECT_FALSE(untouched.autostart);
}

TEST(GuardStore, KeepsTheSettingAcrossARestart) {
  MemoryFiles files;
  {
    StoreBoot boot(files);
    guard::GuardSettings settings;
    EXPECT_FALSE(boot.store.load(settings));   // a first start: nothing stored, defaults
    EXPECT_FALSE(settings.autostart);
    settings.autostart = true;
    ASSERT_TRUE(boot.store.save(settings));
  }
  StoreBoot boot(files);
  guard::GuardSettings settings;
  ASSERT_TRUE(boot.store.load(settings));
  EXPECT_TRUE(settings.autostart);
  EXPECT_FALSE(boot.store.damagedDataFound());
  // its own two files, nothing of the detector's
  ASSERT_EQ(files.files.size(), 2u);
  EXPECT_EQ(files.files.count(guard::SealedGuardStore::SLOT_PATHS[0]), 1u);
  EXPECT_EQ(files.files.count(guard::SealedGuardStore::SLOT_PATHS[1]), 1u);
}

TEST(GuardStore, APowerCutDuringASaveLeavesTheSettingBeforeOrAfter) {
  size_t record_size = det::SEALED_HEADER_SIZE + guard::GUARD_CONTENT_SIZE;
  for (int earlier_saves = 0; earlier_saves < 3; earlier_saves++) {
    for (size_t cut = 0; cut <= record_size; cut++) {
      MemoryFiles files;
      {
        StoreBoot boot(files);
        guard::GuardSettings settings;
        boot.store.load(settings);
        for (int i = 0; i < earlier_saves; i++) {
          settings.autostart = false;
          ASSERT_TRUE(boot.store.save(settings));
        }
        settings.autostart = true;
        files.cut_write_after = (int)cut;
        EXPECT_FALSE(boot.store.save(settings));
      }
      StoreBoot boot(files);
      guard::GuardSettings settings;
      bool found = boot.store.load(settings);
      std::string where = std::to_string(earlier_saves) + " earlier saves, cut after " + std::to_string(cut) + " bytes";
      EXPECT_FALSE(boot.store.damagedDataFound()) << where;
      if (cut == record_size) {
        EXPECT_TRUE(found && settings.autostart) << where;   // everything got out: the new setting
      } else if (settings.autostart) {
        // the bytes that differ were out already (overwriting in place): also the new setting
        EXPECT_TRUE(found) << where;
      } else {
        EXPECT_EQ(found, earlier_saves > 0) << where;        // the state before the save
      }
      // and saving works again
      settings.autostart = true;
      ASSERT_TRUE(boot.store.save(settings)) << where;
      StoreBoot again(files);
      guard::GuardSettings reloaded;
      ASSERT_TRUE(again.store.load(reloaded)) << where;
      EXPECT_TRUE(reloaded.autostart) << where;
    }
  }
}

TEST(GuardStore, DamagedFilesMeanDefaultsAndAWarning) {
  MemoryFiles files;
  {
    StoreBoot boot(files);
    guard::GuardSettings settings;
    settings.autostart = true;
    ASSERT_TRUE(boot.store.save(settings));
    ASSERT_TRUE(boot.store.save(settings));
  }
  for (auto& entry : files.files) {
    entry.second[entry.second.size() - 1] ^= 0x01;
  }
  StoreBoot boot(files);
  guard::GuardSettings settings;
  EXPECT_FALSE(boot.store.load(settings));
  EXPECT_FALSE(settings.autostart);
  EXPECT_TRUE(boot.store.damagedDataFound());
}

/* ---------------------------------- the alert limit ---------------------------------- */

TEST(Guard, AlertsBeyondTheSharedLimitWaitInsteadOfGettingLost) {
  Rig rig;
  cmdch::AlertBudget shared;
  rig.guard_module.shareAlertBudget(shared);
  for (int i = 0; i < cmdch::ALERTS_PER_MINUTE; i++) {   // another module has used up this minute
    ASSERT_TRUE(shared.allow(rig.now));
  }
  rig.run("guard on");
  rig.radio.hear(HOME, 20);
  rig.advance(5000);
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_EQ(rig.run("guard list"), "1. deauth flood on 02:47:55:41:52:44 ch 6, 4s, 20 frames, from the network, reason 7, strongest rssi -50");

  rig.advance(cmdch::ALERT_WINDOW_MILLIS);
  // by now the attack is over: one message tells it all
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_NE(rig.sink.alerts()[0].find("WIFI ATTACK over: deauth flood on 02:47:55:41:52:44"), std::string::npos);
}

TEST(Guard, EveryTextFitsOneMessage) {
  guard::Incident incident;
  memset(&incident, 0, sizeof(incident));
  memset(incident.network, 0xFF, 6);
  incident.channel = 13;
  incident.strongest_rssi = -128;
  incident.frames = 0xFFFFFFFFu;
  incident.to_everyone = 0xFFFFFFFFu;
  incident.first_frame_at = 0;
  incident.last_frame_at = 0xFFFFFFFFu;
  incident.recent_frames.in_this_half = 0xFFFFFFFFu;
  incident.repeats = 0xFFFFFFFFu;
  incident.from_network = 1;
  incident.reason = 65535;
  incident.recent_frames.half_started = 0xFFFFFFF0u;

  char text[cmdch::MAX_MESSAGE_LEN];
  for (int many = 0; many < 2; many++) {
    guard::describeAttack(incident, many == 1, 0xFFFFFFFFu, text, sizeof(text));
    EXPECT_LE(strlen(text), 154u) << text;
    guard::describeAttackGoingOn(incident, many == 1, 0xFFFFFFFFu, text, sizeof(text));
    EXPECT_LE(strlen(text), 154u) << text;
    guard::describeAttackOver(incident, many == 1, text, sizeof(text));
    EXPECT_LE(strlen(text), 154u) << text;
  }
}
