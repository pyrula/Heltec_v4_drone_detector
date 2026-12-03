#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

#include "../../examples/companion_radio/cmd_channel/CommandChannel.h"
#include "../../examples/companion_radio/detector/RadioShare.h"
#include "../../examples/companion_radio/guard/GuardFrames.h"
#include "../../examples/companion_radio/guard/GuardModule.h"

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

struct Rig {
  CaptureSink sink;
  FakeRadio radio;
  guard::GuardModule guard_module;
  cmdch::CommandChannel channel;
  uint32_t now;

  explicit Rig(uint32_t boot_time = 1000) : guard_module(radio), channel(sink, 154), now(boot_time) {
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
  guard::Disconnect to_phone = { guard::DISCONNECT_DEAUTH, false, { 0 }, 7 };
  memcpy(to_phone.network, HOME.bytes, 6);
  guard::Disconnect to_all = to_phone;
  to_all.to_everyone = true;
  guard::Disconnect office = { guard::DISCONNECT_DISASSOC, false, { 0 }, 8 };
  memcpy(office.network, OFFICE.bytes, 6);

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
    guard::Disconnect frame = { guard::DISCONNECT_DEAUTH, false, { 0 }, 7 };
    memcpy(frame.network, numbered(n).bytes, 6);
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
  guard::Disconnect frame = { guard::DISCONNECT_DEAUTH, true, { 0 }, 7 };
  memcpy(frame.network, HOME.bytes, 6);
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
  EXPECT_EQ(rig.run("guard"), "guard OFF");
  EXPECT_FALSE(rig.radio.wifi_on);

  EXPECT_EQ(rig.run("guard on"), "Guard ON: watching WiFi for attacks");
  EXPECT_TRUE(rig.radio.wifi_on);
  EXPECT_TRUE(rig.radio.guard_listening);
  EXPECT_EQ(rig.run("guard on"), "Guard is already ON");

  rig.advance(65000);
  EXPECT_EQ(rig.run("guard"), "guard ON, running 1m 05s\ndisconnect frames: 0 (0 to all devices)\nattacks now: 0 | alerts: 0");

  EXPECT_EQ(rig.run("Guard OFF"), "Guard OFF");
  EXPECT_FALSE(rig.radio.wifi_on);
  EXPECT_FALSE(rig.radio.guard_listening);
  EXPECT_EQ(rig.run("guard off"), "Guard is already OFF");
}

TEST(Guard, SaysWhyItCannotStart) {
  Rig rig;
  rig.radio.wifi_can_start = false;
  EXPECT_EQ(rig.run("guard on"), "Guard NOT started: wifi unavailable (WiFi is used for the app connection)");
  EXPECT_EQ(rig.run("guard"), "guard OFF");
}

TEST(Guard, UnknownSubcommandShowsUsageAndOtherCommandsAreNotTaken) {
  Rig rig;
  EXPECT_EQ(rig.run("guard bogus"), "Usage: guard [on|off|list]");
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
  EXPECT_EQ(rig.run("guard"), "guard ON, running 1m 08s\ndisconnect frames: 9 (0 to all devices)\nattacks now: 0 | alerts: 0");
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
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 11, 14 frames in 2 s, rssi -48");
  EXPECT_EQ(rig.run("guard"), "guard ON, running 2s\ndisconnect frames: 14 (0 to all devices)\nattacks now: 1 | alerts: 1");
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
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 11, 12 frames in 1 s, rssi -40");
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
            "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 4 frames in 1 s (to all devices), rssi -50");
}

TEST(Guard, DisassociationsAreNamedAsSuch) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hear(HOME, 12, false, 10);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "WIFI ATTACK: disassociation flood on 02:47:55:41:52:44 ch 6, 12 frames in 1 s, rssi -50");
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
  EXPECT_EQ(alerts[0], "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 20 frames in 1 s, rssi -55");
  EXPECT_EQ(alerts[1],
            "WIFI ATTACK goes on: deauth flood on 02:47:55:41:52:44 ch 6, 5m 00s, 6020 frames, strongest rssi -41");
  EXPECT_EQ(rig.run("guard list"), "1. deauth flood on 02:47:55:41:52:44 ch 6, 5m 09s, 6200 frames, strongest rssi -41");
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
            "WIFI ATTACK over: deauth flood on 02:47:55:41:52:44 ch 6, lasted 1m 19s, 400 frames, strongest rssi -39");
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
            "1. deauth flood on 02:47:55:41:52:44 ch 1, 0s, 12 frames, strongest rssi -50\n"
            "2. deauth flood on 02:47:55:41:52:45 ch 11, 0s, 12 frames, strongest rssi -70");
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
            "WIFI ATTACK over: deauth flood on 02:47:55:41:52:44 ch 6, lasted 39s, 200 frames, strongest rssi -50");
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
  EXPECT_EQ(rig.run("guard list"), "1. deauth flood on 02:47:55:41:52:44 ch 6, 4s, 20 frames, strongest rssi -50");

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
