#include <gtest/gtest.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../../src/cmd_channel/CommandChannel.h"
#include "../../src/detector/RadioShare.h"
#include "../../src/guard/GuardFrames.h"
#include "../../src/guard/GuardModule.h"
#include "../../src/guard/GuardStore.h"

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

// The clock of network number n, where the tests give every network its own: far from
// every other network's.
uint64_t ownClock(int n) {
  return 1000003ull * (uint64_t)(n + 1);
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
  std::vector<guard::KnownNetwork> network_table;
  guard::NetworkCollector networks;
  guard::ToolCollector tools;
  int crowds_started = 0;

  FakeRadio() : network_table(1024) { networks.setTable(network_table.data(), (int)network_table.size()); }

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
  void setGuardListening(bool on) override {
    if (on) {
      networks.clear();
      tools.clear();
    }
    guard_listening = on;
  }
  bool takeDisconnects(guard::DisconnectReport& dest) override {
    collector.take(dest);
    return true;
  }
  bool takeNetworks(guard::NetworkReport& dest, uint32_t now_millis) override {
    networks.take(dest, now_millis);
    return true;
  }
  void newNetworkCrowd(bool was_a_flood) override {
    networks.newCrowd(was_a_flood);
    crowds_started++;
  }
  bool takeTools(guard::ToolReport& dest, uint32_t now_millis) override {
    tools.take(dest, now_millis);
    return true;
  }

  // One network announces itself once, with the given running number; both the table of
  // networks and the look-out for tools hear it. 'clock_offset': clock minus time of reception.
  void hearAnnouncement(uint32_t now, const Address& network, const char* name, uint16_t sequence,
                        uint64_t clock_offset, uint8_t channel = 6, int8_t rssi = -60) {
    if (!wifi_on || !guard_listening) {
      return;
    }
    guard::Beacon beacon;
    memcpy(beacon.network, network.bytes, 6);
    snprintf(beacon.name, sizeof(beacon.name), "%s", name);
    beacon.clock = clock_offset + (uint64_t)now * 1000;
    networks.add(beacon, rssi, channel, now, now * 1000);
    guard::Announcement announcement;
    memset(&announcement, 0, sizeof(announcement));
    memcpy(announcement.network, network.bytes, 6);
    snprintf(announcement.name, sizeof(announcement.name), "%s", name);
    announcement.sequence = sequence;
    tools.add(announcement, rssi, channel, now);
  }

  // A Pwnagotchi announces itself.
  void hearPwnagotchi(uint32_t now, const Address& unit, const char* unit_name, uint8_t channel = 6,
                      int8_t rssi = -60) {
    if (!wifi_on || !guard_listening) {
      return;
    }
    guard::Announcement announcement;
    memset(&announcement, 0, sizeof(announcement));
    memcpy(announcement.network, unit.bytes, 6);
    announcement.pwnagotchi = true;
    snprintf(announcement.unit_name, sizeof(announcement.unit_name), "%s", unit_name);
    tools.add(announcement, rssi, channel, now);
  }

  // Networks number 'first' to 'first + count - 1' announce themselves once each.
  void hearNetworks(uint32_t now, int first, int count, uint8_t channel = 6, int8_t rssi = -60) {
    if (!wifi_on || !guard_listening) {
      return;
    }
    for (int n = first; n < first + count; n++) {
      guard::Beacon beacon;
      memcpy(beacon.network, numbered(n).bytes, 6);
      snprintf(beacon.name, sizeof(beacon.name), "Net-%d", n);
      beacon.clock = ownClock(n) + (uint64_t)now * 1000;   // each has a clock of its own, and it runs
      networks.add(beacon, rssi, channel, now, now * 1000);
    }
  }

  // One address announces itself under the names "Name-<first>" and up, one after the other.
  void hearNames(uint32_t now, int address, int first, int count, uint8_t channel = 6, int8_t rssi = -60) {
    if (!wifi_on || !guard_listening) {
      return;
    }
    for (int k = first; k < first + count; k++) {
      guard::Beacon beacon;
      memcpy(beacon.network, numbered(address).bytes, 6);
      snprintf(beacon.name, sizeof(beacon.name), "Name-%d", k);
      beacon.clock = ownClock(address) + (uint64_t)now * 1000;
      networks.add(beacon, rssi, channel, now, now * 1000);
    }
  }

  // The same, but all of them are one transmitter: they carry its one clock.
  void hearOneTransmitter(uint32_t now, int first, int count, uint8_t channel = 6, int8_t rssi = -60) {
    if (!wifi_on || !guard_listening) {
      return;
    }
    for (int n = first; n < first + count; n++) {
      guard::Beacon beacon;
      memcpy(beacon.network, numbered(n).bytes, 6);
      snprintf(beacon.name, sizeof(beacon.name), "Fake-%d", n);
      beacon.clock = 5000000000ull + (uint64_t)now * 1000 + (uint64_t)(n - first) * 90;   // sent 90 us apart
      networks.add(beacon, rssi, channel, now, now * 1000 + (uint32_t)(n - first) * 90);
    }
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

  void hearNetworks(int first, int count, uint8_t channel = 6, int8_t rssi = -60) {
    radio.hearNetworks(now, first, count, channel, rssi);
  }

  void hearOneTransmitter(int first, int count, uint8_t channel = 6, int8_t rssi = -60) {
    radio.hearOneTransmitter(now, first, count, channel, rssi);
  }

  void hearNames(int address, int first, int count, uint8_t channel = 6, int8_t rssi = -60) {
    radio.hearNames(now, address, first, count, channel, rssi);
  }

  // Fake networks number 'first' and up announce themselves once each, all of one
  // transmitter and all with one running number. 'names': their names, else "Fake-<n>".
  void hearFakes(int first, int count, uint16_t sequence, const char* const* names = NULL, uint8_t channel = 6,
                 int8_t rssi = -60) {
    for (int k = 0; k < count; k++) {
      char name[40];
      if (names != NULL) {
        snprintf(name, sizeof(name), "%s", names[k]);
      } else {
        snprintf(name, sizeof(name), "Fake-%d", first + k);
      }
      radio.hearAnnouncement(now, numbered(first + k), name, sequence, 5000000000ull, channel, rssi);
    }
  }

  // Real networks number 'first' and up announce themselves once each: every one with
  // its own clock and a running number that runs.
  void hearRealNetworks(int first, int count) {
    for (int n = first; n < first + count; n++) {
      char name[40];
      snprintf(name, sizeof(name), "Net-%d", n);
      uint16_t sequence = (uint16_t)(((now / 100) * 7 + (uint32_t)n * 13) << 4);
      radio.hearAnnouncement(now, numbered(n), name, sequence, ownClock(n));
    }
  }

  // lets time pass while one transmitter announces the same networks once a second, with
  // 'around' real networks (numbers 0 and up) doing the same
  void advanceHearingOneTransmitter(uint32_t millis, int first, int count, int around = 0) {
    while (millis > 0) {
      uint32_t step = millis < 1000 ? millis : 1000;
      hearNetworks(0, around);
      hearOneTransmitter(first, count);
      advance(step);
      millis -= step;
    }
  }

  // lets time pass while the same networks announce themselves once a second
  void advanceHearing(uint32_t millis, int first, int count) {
    while (millis > 0) {
      uint32_t step = millis < 1000 ? millis : 1000;
      hearNetworks(first, count);
      advance(step);
      millis -= step;
    }
  }

  // "guard on", then the time in which the guard only takes in what is around
  void startAndLearn(int networks_around = 0) {
    run("guard on");
    advanceHearing(guard::NETWORK_LEARNING_MILLIS + 1000, 0, networks_around);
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
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 1m 05s\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 0\nattacks now: 0 | alerts: 0");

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
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 1m 08s\ndisconnect frames: 9 (0 to all devices), repeats: 0\nnetworks heard: 0\nattacks now: 0 | alerts: 0");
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
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 2s\ndisconnect frames: 14 (0 to all devices), repeats: 0\nnetworks heard: 0 (learning)\nattacks now: 1 | alerts: 1");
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
            "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 4 frames in 1 s (to all devices), from the network, reason 7, like aireplay-ng, rssi -50");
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
            "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 16 frames in 1 s, both ways, reason 7, like aireplay-ng, rssi -45");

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

/* ------------------------------- floods of fake networks ------------------------------- */

namespace {

// A beacon as it is on the air: header, the fixed fields, then the given elements.
Bytes beaconFrame(const Address& network, const Bytes& elements, uint8_t subtype = 8) {
  Bytes frame;
  frame.push_back((uint8_t)(subtype << 4));
  frame.push_back(0x00);
  frame.push_back(0x00);   // duration
  frame.push_back(0x00);
  frame.insert(frame.end(), EVERYONE.bytes, EVERYONE.bytes + 6);
  frame.insert(frame.end(), network.bytes, network.bytes + 6);
  frame.insert(frame.end(), network.bytes, network.bytes + 6);
  frame.push_back(0x10);   // sequence
  frame.push_back(0x00);
  frame.insert(frame.end(), 8, 0x11);   // timestamp
  frame.push_back(0x64);   // interval
  frame.push_back(0x00);
  frame.push_back(0x01);   // capabilities
  frame.push_back(0x04);
  frame.insert(frame.end(), elements.begin(), elements.end());
  return frame;
}

Bytes nameElement(const std::string& name) {
  Bytes element;
  element.push_back(0x00);
  element.push_back((uint8_t)name.size());
  element.insert(element.end(), name.begin(), name.end());
  return element;
}

// A network announcing itself. Its clock stands for "clock minus time of reception": the
// tests hand such beacons to the collector with a time of reception of 0.
guard::Beacon heardBeacon(int n, const char* name = "") {
  guard::Beacon beacon;
  memcpy(beacon.network, numbered(n).bytes, 6);
  snprintf(beacon.name, sizeof(beacon.name), "%s", name);
  beacon.clock = ownClock(n);
  return beacon;
}

// A collector with a table of its own.
struct NetworkTable {
  std::vector<guard::KnownNetwork> places;
  guard::NetworkCollector collector;

  explicit NetworkTable(int capacity = 1024) : places((size_t)capacity) {
    collector.setTable(places.data(), capacity);
  }

  // ('now' matters to the groups of networks with one clock only)
  guard::NetworkReport take(uint32_t now = 0) {
    guard::NetworkReport report;
    collector.take(report, now);
    return report;
  }
};

}  // namespace

TEST(GuardNetworks, ReadsABeaconWithItsName) {
  Bytes elements = nameElement("Cafe Central");
  Bytes rates = { 0x01, 0x02, 0x82, 0x84 };
  elements.insert(elements.end(), rates.begin(), rates.end());
  Bytes frame = beaconFrame(HOME, elements);

  guard::Beacon beacon;
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_EQ(memcmp(beacon.network, HOME.bytes, 6), 0);
  EXPECT_STREQ(beacon.name, "Cafe Central");

  // the name is found behind other elements too
  Bytes name_last = rates;
  Bytes name = nameElement("Behind");
  name_last.insert(name_last.end(), name.begin(), name.end());
  frame = beaconFrame(HOME, name_last);
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_STREQ(beacon.name, "Behind");
}

TEST(GuardNetworks, HiddenAndUnreadableNamesAreEmptyOrMadeSafe) {
  guard::Beacon beacon;

  Bytes frame = beaconFrame(HOME, nameElement(""));
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_STREQ(beacon.name, "");

  frame = beaconFrame(HOME, nameElement(std::string(8, '\0')));   // hidden: as many zero bytes as the name has
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_STREQ(beacon.name, "");

  frame = beaconFrame(HOME, nameElement("a\x01\x7F\xC5\x82z\n"));   // control characters, non-ASCII
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_STREQ(beacon.name, "a????z?");

  frame = beaconFrame(HOME, nameElement(std::string(32, 'x')));   // the longest name there is
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_EQ(std::string(beacon.name), std::string(32, 'x'));

  frame = beaconFrame(HOME, nameElement(std::string(33, 'x')));   // longer than a name can be
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_STREQ(beacon.name, "");

  frame = beaconFrame(HOME, nameElement("Complete"));
  frame.resize(frame.size() - 3);   // cut off in the middle of the name
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_STREQ(beacon.name, "");

  frame = beaconFrame(HOME, Bytes());   // no elements at all
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_STREQ(beacon.name, "");

  frame = beaconFrame(HOME, Bytes(1, 0x00));   // one stray byte after the fixed fields
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_STREQ(beacon.name, "");
}

TEST(GuardNetworks, OtherFramesAreNotBeacons) {
  guard::Beacon beacon;
  Bytes frame = beaconFrame(HOME, nameElement("Net"), 4);   // a search for networks, not an announcement
  EXPECT_FALSE(guard::readBeacon(frame.data(), frame.size(), beacon));

  frame = beaconFrame(HOME, nameElement("Net"));
  frame[0] = 0x88;   // a data frame with the same subtype number
  EXPECT_FALSE(guard::readBeacon(frame.data(), frame.size(), beacon));

  frame = beaconFrame(HOME, Bytes());
  frame.resize(frame.size() - 1);   // one byte short of the fixed fields
  EXPECT_FALSE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_FALSE(guard::readBeacon(frame.data(), 0, beacon));

  Bytes disconnect = disconnectFrame(12, PHONE, HOME, HOME, 7);
  EXPECT_FALSE(guard::readBeacon(disconnect.data(), disconnect.size(), beacon));
}

TEST(NetworkCollector, ANetworkIsNewOnce) {
  NetworkTable table;
  table.collector.add(heardBeacon(1, "First"), -70, 3, 1000, 0);
  table.collector.add(heardBeacon(1, "First"), -60, 3, 1100, 0);
  table.collector.add(heardBeacon(2, "Second"), -50, 11, 1200, 0);
  table.collector.add(heardBeacon(3), -40, 11, 1300, 0);   // hides its name

  guard::NetworkReport report = table.take();
  EXPECT_EQ(report.new_networks, 3);
  EXPECT_EQ(report.new_per_channel[2], 1);
  EXPECT_EQ(report.new_per_channel[10], 2);
  EXPECT_EQ(report.strongest_rssi, -40);
  EXPECT_STREQ(report.latest_name, "Second");   // the latest that showed one
  EXPECT_EQ(report.crowd_heard, 0);

  // the next round starts afresh, and the networks are known by now
  table.collector.add(heardBeacon(1, "First"), -60, 3, 5000, 0);
  table.collector.add(heardBeacon(2, "Second"), -60, 3, 5000, 0);
  report = table.take();
  EXPECT_EQ(report.new_networks, 0);
  EXPECT_EQ(report.strongest_rssi, -128);
  EXPECT_STREQ(report.latest_name, "");
}

TEST(NetworkCollector, ANetworkSilentForTenMinutesIsNewAgain) {
  NetworkTable table;
  uint32_t now = 0xFFFFFFFFu - 200000;   // the millisecond counter wraps around on the way
  table.collector.add(heardBeacon(1), -70, 6, now, 0);
  table.take();

  now += 9 * 60 * 1000;
  table.collector.add(heardBeacon(1), -70, 6, now, 0);   // nine minutes: still the same network
  EXPECT_EQ(table.take().new_networks, 0);

  now += 9 * 60 * 1000;
  table.collector.add(heardBeacon(1), -70, 6, now, 0);   // heard in between: the silence counts from there
  EXPECT_EQ(table.take().new_networks, 0);

  now += 11 * 60 * 1000;
  table.collector.add(heardBeacon(1), -70, 6, now, 0);
  EXPECT_EQ(table.take().new_networks, 1);
}

TEST(NetworkCollector, WithoutATableNothingIsCounted) {
  guard::NetworkCollector collector;
  collector.add(heardBeacon(1), -70, 6, 1000, 0);
  collector.newCrowd(false);
  collector.newCrowd(true);
  collector.clear();
  guard::NetworkReport report;
  collector.take(report, 2000);
  EXPECT_EQ(report.new_networks, 0);
  EXPECT_EQ(report.one_clock_id, 0);
}

TEST(NetworkCollector, AFloodOfEverNewAddressesDoesNotPushOutTheRealNetworks) {
  NetworkTable table;
  uint32_t now = 1000;
  for (int round = 0; round < 3; round++) {   // 150 real networks, each heard several times
    for (int n = 0; n < 150; n++) {
      table.collector.add(heardBeacon(n), -70, 6, now, 0);
    }
    now += 2000;
  }
  EXPECT_EQ(table.take().new_networks, 150);

  for (int n = 0; n < 20000; n++) {   // twenty times what the table holds, each heard once
    table.collector.add(heardBeacon(1000 + n), -40, 6, now + (uint32_t)n / 10, 0);
  }
  now += 2000;
  EXPECT_EQ(table.take().new_networks, 20000);

  for (int n = 0; n < 150; n++) {
    table.collector.add(heardBeacon(n), -70, 6, now, 0);
  }
  EXPECT_EQ(table.take().new_networks, 0);   // all of them still known
}

TEST(NetworkCollector, CountersStopAtTheirLimitInsteadOfWrapping) {
  NetworkTable table;
  for (int n = 0; n < 70000; n++) {
    table.collector.add(heardBeacon(n), -60, 6, 1000, 0);
  }
  guard::NetworkReport report = table.take();
  EXPECT_EQ(report.new_networks, 65535);
  EXPECT_EQ(report.new_per_channel[5], 255);
}

TEST(NetworkCollector, NetworksThatCameInACrowdAreReportedWhenHeardAgain) {
  NetworkTable table;
  uint32_t now = 100000;
  for (int n = 0; n < 12; n++) {   // twelve at once: a crowd, the first ones included
    table.collector.add(heardBeacon(n), -60, 6, now, 0);
  }
  guard::NetworkReport report = table.take();
  EXPECT_EQ(report.new_networks, 12);
  EXPECT_EQ(report.crowd_heard, 0);   // new ones are reported as new, not also as heard again

  now += 5000;
  for (int n = 0; n < 12; n++) {
    table.collector.add(heardBeacon(n), -60, 6, now, 0);
    table.collector.add(heardBeacon(n), -60, 6, now + 100, 0);   // twice within the same few seconds
  }
  EXPECT_EQ(table.take().crowd_heard, 12);   // each once

  now += 5000;
  for (int n = 0; n < 12; n++) {
    table.collector.add(heardBeacon(n), -60, 6, now, 0);
  }
  EXPECT_EQ(table.take().crowd_heard, 12);   // and again some seconds later

  table.collector.newCrowd(false);   // not a flood: from here on they are ordinary networks
  now += 5000;
  for (int n = 0; n < 12; n++) {
    table.collector.add(heardBeacon(n), -60, 6, now, 0);
  }
  report = table.take();
  EXPECT_EQ(report.crowd_heard, 0);
  EXPECT_EQ(report.new_networks, 0);
}

TEST(NetworkCollector, TheNetworksOfAFloodThatIsOverAreNewWhenTheyComeBack) {
  NetworkTable table;
  uint32_t now = 100000;
  table.collector.add(heardBeacon(50), -60, 6, now - 60000, 0);   // a network that was there before
  for (int n = 0; n < 12; n++) {
    table.collector.add(heardBeacon(n), -60, 6, now, 0);
  }
  table.take();
  table.collector.newCrowd(true);   // it was a flood, and it is over

  now += 60000;
  table.collector.add(heardBeacon(50), -60, 6, now, 0);
  for (int n = 0; n < 12; n++) {
    table.collector.add(heardBeacon(n), -60, 6, now, 0);
  }
  guard::NetworkReport report = table.take();
  EXPECT_EQ(report.new_networks, 12);   // those of the flood; the one from before is still known
  EXPECT_EQ(report.crowd_heard, 0);

  now += 5000;
  for (int n = 0; n < 12; n++) {   // new once, not every time
    table.collector.add(heardBeacon(n), -60, 6, now, 0);
  }
  EXPECT_EQ(table.take().new_networks, 0);
}

TEST(NetworkCollector, NetworksArrivingOneByOneAreNotACrowd) {
  NetworkTable table;
  uint32_t now = 100000;
  for (int n = 0; n < 40; n++) {   // one every two seconds
    table.collector.add(heardBeacon(n), -60, 6, now, 0);
    now += 2000;
  }
  EXPECT_EQ(table.take().new_networks, 40);
  for (int n = 0; n < 40; n++) {
    table.collector.add(heardBeacon(n), -60, 6, now, 0);
  }
  EXPECT_EQ(table.take().crowd_heard, 0);
}

TEST(NetworkCollector, AnOldCrowdIsNeverTakenForTheCurrentOne) {
  NetworkTable table;
  uint32_t now = 100000;
  for (int n = 0; n < 12; n++) {
    table.collector.add(heardBeacon(n), -60, 6, now, 0);
  }
  // the crowd number comes round again after 255 crowds, ten seconds apart here; the
  // networks keep announcing themselves all the time
  for (int crowd = 0; crowd < 255; crowd++) {
    table.collector.newCrowd(crowd % 2 == 1);
    now += 10000;
    for (int n = 0; n < 12; n++) {
      table.collector.add(heardBeacon(n), -60, 6, now, 0);
    }
  }
  guard::NetworkReport report = table.take();
  EXPECT_EQ(report.new_networks, 12);
  EXPECT_EQ(report.crowd_heard, 0);
}

TEST(GuardFlood, TheSurroundingsAtTheStartAreTakenInNotJudged) {
  Rig rig;
  rig.run("guard on");
  rig.hearNetworks(0, 60);   // a block of flats: sixty networks within the first seconds
  rig.advance(2000);
  rig.hearNetworks(60, 30);
  rig.advance(2000);
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 4s\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 90 (learning)\nattacks now: 0 | alerts: 0");

  rig.advanceHearing(120000, 0, 90);
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 2m 04s\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 90\nattacks now: 0 | alerts: 0");
}

TEST(GuardFlood, AFewNewNetworksAreNormalLife) {
  Rig rig;
  rig.startAndLearn(30);
  rig.hearNetworks(100, 10);
  rig.advance(4000);
  rig.hearNetworks(110, 9);   // nineteen within ten seconds: one short of the limit
  rig.advance(60000);
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_EQ(rig.run("guard list"), "No attacks now");
}

TEST(GuardFlood, NetworksArrivingOneByOneForAnHourAreNoAttack) {
  Rig rig;
  rig.startAndLearn(30);
  for (int n = 0; n < 1200; n++) {   // on the move, say: one every three seconds
    rig.hearNetworks(100 + n, 1);
    rig.advance(3000);
  }
  EXPECT_TRUE(rig.sink.alerts().empty());
}

TEST(GuardFlood, ManyNewNetworksWithinSecondsRaiseAnAlert) {
  Rig rig;
  rig.startAndLearn(30);
  rig.hearNetworks(100, 12, 11, -52);
  rig.advance(2000);
  EXPECT_TRUE(rig.sink.alerts().empty());
  rig.hearNetworks(112, 13, 11, -48);
  rig.advance(300);

  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: network flood, 25 new networks in 2 s, mostly ch 11, rssi -48, e.g. \"Net-124\"");
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 33s\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 55\nattacks now: 1 | alerts: 1");
  EXPECT_EQ(rig.run("guard list"), "1. network flood, 2s, 25 networks, mostly ch 11, strongest rssi -48");
}

TEST(GuardFlood, AFloodOfEverNewAddressesIsFollowedUntilItStops) {
  Rig rig;
  rig.startAndLearn(30);
  int next = 100;
  for (int second = 0; second < 400; second++) {   // forty new addresses a second, heard once each
    rig.hearNetworks(next, 40, 6, -45);
    next += 40;
    rig.advance(1000);
  }
  std::vector<std::string> alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 2u);   // the beginning, and one reminder after five minutes
  EXPECT_EQ(alerts[0], "WIFI ATTACK: network flood, 40 new networks in 1 s, mostly ch 6, rssi -45, e.g. \"Net-139\"");
  EXPECT_EQ(alerts[1], "WIFI ATTACK goes on: network flood, 5m 00s, 12040 networks, mostly ch 6, strongest rssi -45");

  rig.advanceHearing(40000, 0, 30);   // only the real networks are left
  alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 3u);
  EXPECT_EQ(alerts[2], "WIFI ATTACK over: network flood, lasted 6m 39s, 16000 networks, mostly ch 6, strongest rssi -45");
  EXPECT_EQ(rig.run("guard list"), "No attacks now");
}

TEST(GuardFlood, AFloodFromAFixedListGoesOnWhileItsNetworksAreOnTheAir) {
  Rig rig;
  rig.startAndLearn(30);
  rig.hearNetworks(100, 60, 1, -55);   // sixty fake networks appear at once ...
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: network flood, 60 new networks in 1 s, mostly ch 1, rssi -55, e.g. \"Net-159\"");

  rig.advanceHearing(180000, 100, 60);   // ... and keep announcing themselves: no new ones, but not over
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.run("guard list"), "1. network flood, 3m 00s, 60 networks, mostly ch 1, strongest rssi -55");

  rig.advanceHearing(45000, 0, 30);   // the fake ones are gone, the real ones go on
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  // (its end is known to within four seconds: that is how often a network heard again is counted)
  EXPECT_EQ(rig.sink.alerts()[1], "WIFI ATTACK over: network flood, lasted 2m 57s, 60 networks, mostly ch 1, strongest rssi -55");
}

TEST(GuardFlood, TheNetworksThatWereThereBeforeDoNotKeepItGoing) {
  Rig rig;
  rig.run("guard on");
  rig.hearNetworks(0, 40);   // these came "in a crowd" too: at the start, all at once
  rig.advanceHearing(guard::NETWORK_LEARNING_MILLIS + 5000, 0, 40);

  rig.hearNetworks(100, 25);   // a short flood, each fake network heard once
  rig.advanceHearing(45000, 0, 40);
  std::vector<std::string> alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 2u);
  EXPECT_EQ(alerts[1], "WIFI ATTACK over: network flood, lasted 0s, 25 networks, mostly ch 6, strongest rssi -60");
}

TEST(GuardFlood, TheSameFakeNetworksSwitchedOnAgainAreANewFlood) {
  Rig rig;
  rig.startAndLearn(30);
  rig.advanceHearing(20000, 100, 40);   // forty fake networks for twenty seconds
  rig.advanceHearing(60000, 0, 30);     // off for a minute: reported as over
  ASSERT_EQ(rig.sink.alerts().size(), 2u);

  rig.advanceHearing(20000, 100, 40);   // the same list again, long before a network is forgotten by itself
  std::vector<std::string> alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 3u);
  EXPECT_EQ(alerts[2], "WIFI ATTACK: network flood, 40 new networks in 1 s, mostly ch 6, rssi -60, e.g. \"Net-139\"");

  rig.advanceHearing(60000, 0, 30);
  ASSERT_EQ(rig.sink.alerts().size(), 4u);
}

TEST(GuardFlood, AFewNewNetworksThatCameTogetherAreNotForgottenLikeAFlood) {
  Rig rig;
  rig.startAndLearn(30);
  rig.hearNetworks(100, 15);   // fifteen at once: below the limit
  rig.advance(30000);
  rig.hearNetworks(100, 15);   // the same ones, and five more
  rig.hearNetworks(200, 5);
  rig.advance(30000);
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_EQ(rig.guard_module.networksHeard(), 50u);   // 30 around, 15, 5: none counted twice
}

TEST(GuardFlood, NetworksSpreadOverTheChannelsAreSaidToBe) {
  Rig rig;
  rig.startAndLearn(30);
  for (int channel = 1; channel <= 13; channel++) {
    rig.hearNetworks(100 + channel * 10, 3, (uint8_t)channel, (int8_t)(-80 + channel));
  }
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: network flood, 39 new networks in 1 s, on several channels, rssi -67, e.g. \"Net-232\"");
}

TEST(GuardFlood, AFloodDescribesWhatCameWithItNotWhatTrickledInBefore) {
  Rig rig;
  rig.startAndLearn(30);
  for (int n = 0; n < 40; n++) {   // two minutes of one new network every three seconds, on channel 1
    rig.hearNetworks(100 + n, 1, 1, -30);
    rig.advance(3000);
  }
  rig.hearNetworks(500, 30, 11, -70);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  // (the few that trickled in within the last seconds are part of the count)
  EXPECT_EQ(rig.sink.alerts()[0].substr(0, 27), "WIFI ATTACK: network flood,");
  EXPECT_NE(rig.sink.alerts()[0].find("mostly ch 11"), std::string::npos) << rig.sink.alerts()[0];
}

TEST(GuardFlood, SwitchingOffForgetsTheFloodAndTheNetworks) {
  Rig rig;
  rig.startAndLearn(30);
  rig.hearNetworks(100, 30);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  rig.run("guard off");
  rig.advance(60000);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);   // no summary: we stopped listening ourselves

  rig.run("guard on");
  rig.hearNetworks(100, 30);   // the same networks: around at the start, so taken in
  rig.advance(60000);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  // (the counters run on from before: 30 around, 30 of the flood, and the same 30 again)
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 1m 00s\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 90\nattacks now: 0 | alerts: 1");
}

TEST(GuardFlood, WhatWasHeardWhileTheMainLoopStoodStillAtTheStartIsStillTheStart) {
  Rig rig;
  rig.run("guard on");
  rig.advance(guard::NETWORK_LEARNING_MILLIS - 2000);
  rig.hearNetworks(0, 50);
  rig.now += 6000;   // the firmware rewrites its contact file: no pass of the main loop for six seconds
  rig.advance(60000);
  EXPECT_TRUE(rig.sink.alerts().empty());
}

TEST(GuardFlood, WorksAcrossTheWrapAroundOfTheMillisecondCounter) {
  Rig rig(0xFFFFFFFFu - 40000);
  rig.startAndLearn(30);   // the counter wraps while the surroundings are taken in
  rig.hearNetworks(100, 25);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  rig.advanceHearing(45000, 0, 30);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1], "WIFI ATTACK over: network flood, lasted 0s, 25 networks, mostly ch 6, strongest rssi -60");
}

TEST(GuardFlood, EveryTextFitsOneMessage) {
  guard::NetworkFlood flood;
  memset(&flood, 0, sizeof(flood));
  flood.networks = 0xFFFFFFFFu;
  flood.strongest_rssi = -128;
  flood.first_frame_at = 0;
  flood.last_frame_at = 0xFFFFFFFFu;
  flood.recent_new.in_this_half = 0xFFFFFFFFu;
  flood.recent_new.half_started = 0xFFFFFFF0u;
  memset(flood.example, 'W', sizeof(flood.example) - 1);

  char text[cmdch::MAX_MESSAGE_LEN];
  for (int spread = 0; spread < 2; spread++) {
    flood.per_channel[12] = 5;
    flood.per_channel[0] = spread == 1 ? 3 : 0;
    flood.per_channel[5] = spread == 1 ? 3 : 0;
    guard::describeFlood(flood, 0xFFFFFFFFu, text, sizeof(text));
    EXPECT_LE(strlen(text), 154u) << text;
    guard::describeFloodGoingOn(flood, 0xFFFFFFFFu, text, sizeof(text));
    EXPECT_LE(strlen(text), 154u) << text;
    guard::describeFloodOver(flood, text, sizeof(text));
    EXPECT_LE(strlen(text), 154u) << text;
  }
}

/* ------------------------- many networks, one clock: one transmitter ------------------------- */

namespace {

// Network number n announcing itself with the clock of one transmitter that many networks
// share. 'now' in milliseconds; the transmitter's clock runs 'drift_ppm' faster than ours.
void hearShared(NetworkTable& table, int n, uint32_t now, int drift_ppm = 0, const char* name = "") {
  guard::Beacon beacon = heardBeacon(n, name);
  int64_t elapsed_micros = (int64_t)now * 1000;
  beacon.clock = (uint64_t)(9000000000ll + elapsed_micros + elapsed_micros * drift_ppm / 1000000);
  table.collector.add(beacon, -55, 6, now, now * 1000);
}

}  // namespace

TEST(GuardNetworks, ReadsTheClockOfABeacon) {
  Bytes frame = beaconFrame(HOME, nameElement("Net"));
  for (int i = 0; i < 8; i++) {
    frame[24 + i] = (uint8_t)(0x11 * (i + 1));   // lowest byte first
  }
  guard::Beacon beacon;
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_EQ(beacon.clock, 0x8877665544332211ull);
}

TEST(OneClock, NetworksWithTheirOwnClocksAreEachAlone) {
  NetworkTable table;
  uint32_t now = 100000;
  for (int round = 0; round < 5; round++) {
    for (int n = 0; n < 60; n++) {
      table.collector.add(heardBeacon(n), -60, 6, now, 0);
    }
    now += 2000;
  }
  guard::NetworkReport report = table.take(now);
  EXPECT_EQ(report.one_clock_recent, 1);
  EXPECT_EQ(report.one_clock_now, 1);
}

TEST(OneClock, NetworksOfOneTransmitterAreCountedTogetherEachOnce) {
  NetworkTable table;
  uint32_t now = 8192 * 20;   // the start of one of the 8-second stretches the counting goes by
  for (int n = 0; n < 12; n++) {
    hearShared(table, n, now + (uint32_t)n, 0, n == 7 ? "Free WiFi" : "");
    hearShared(table, n, now + 500 + (uint32_t)n);   // again half a second later: still one network
  }
  guard::NetworkReport report = table.take(now + 1000);
  EXPECT_EQ(report.one_clock_now, 12);
  EXPECT_EQ(report.one_clock_recent, 12);
  EXPECT_EQ(report.one_clock_heard, 24);   // every announcement, for "is it still on the air"
  EXPECT_EQ(table.take(now + 1200).one_clock_heard, 0);
  EXPECT_EQ(report.one_clock_total, 12u);
  EXPECT_EQ(report.one_clock_rssi, -55);
  EXPECT_EQ(report.one_clock_channel, 6);
  EXPECT_STREQ(report.one_clock_name, "Free WiFi");
  EXPECT_NE(report.one_clock_id, 0);
  EXPECT_EQ(report.new_networks, 12);   // they are also new networks, as before
}

TEST(OneClock, OneNetworkHeardManyTimesIsStillOne) {
  NetworkTable table;
  for (uint32_t i = 0; i < 500; i++) {
    hearShared(table, 3, 100000 + i * 10);
  }
  EXPECT_EQ(table.take(105000).one_clock_recent, 1);
}

TEST(OneClock, AClockThatRunsFasterOrSlowerThanOursIsFollowed) {
  for (int drift_ppm : { -200, 200 }) {   // ten times what was measured
    NetworkTable table;
    uint32_t now = 8192 * 20;
    for (int second = 0; second < 120; second++) {   // by the end the clock is 24 ms away from where it began
      for (int n = 0; n < 15; n++) {
        hearShared(table, n, now, drift_ppm);
      }
      now += 1000;
      guard::NetworkReport report = table.take(now);
      ASSERT_EQ(report.one_clock_recent, 15) << "after " << second << " s, drift " << drift_ppm;
      ASSERT_EQ(report.one_clock_total, 15u);
    }
  }
}

TEST(OneClock, ClocksThreeMillisecondsApartAreDifferentClocks) {
  NetworkTable table;
  uint32_t now = 8192 * 20;
  for (int n = 0; n < 12; n++) {
    guard::Beacon beacon = heardBeacon(n);
    beacon.clock = 9000000000ull + (uint64_t)n * 3000;   // a router's names, each a little later than the last
    table.collector.add(beacon, -60, 6, now, 0);
  }
  EXPECT_EQ(table.take(now).one_clock_recent, 1);

  NetworkTable close;
  for (int n = 0; n < 12; n++) {
    guard::Beacon beacon = heardBeacon(n);
    beacon.clock = 9000000000ull + (uint64_t)n * 150;   // within the tolerance of each other
    close.collector.add(beacon, -60, 6, now, 0);
  }
  EXPECT_EQ(close.take(now).one_clock_recent, 12);
}

TEST(OneClock, AClockStandingStillInManyNetworksIsOneClockToo) {
  NetworkTable table;
  uint32_t now = 8192 * 20;
  for (int round = 0; round < 3; round++) {
    for (int n = 0; n < 14; n++) {
      guard::Beacon beacon = heardBeacon(n);
      beacon.clock = 0x0000000F8FF75183ull;   // the constant in the frame templates of some tools
      table.collector.add(beacon, -60, 6, now, now * 1000);   // our own time moves on
      now += 37;
    }
  }
  guard::NetworkReport report = table.take(now);
  EXPECT_EQ(report.one_clock_recent, 14);
  EXPECT_EQ(report.one_clock_total, 14u);
}

TEST(OneClock, ManyRealNetworksAroundDoNotBreakUpTheGroup) {
  NetworkTable table;
  uint32_t now = 8192 * 20;
  int real = 0;
  for (int n = 0; n < 12; n++) {   // thirty other networks between any two of the transmitter's, 150 in all
    for (int i = 0; i < 30; i++) {
      table.collector.add(heardBeacon(1000 + real % 150), -70, 1, now, 0);
      real++;
    }
    hearShared(table, n, now);
    now += 100;
  }
  EXPECT_EQ(table.take(now).one_clock_recent, 12);
}

TEST(OneClock, OnceTwoNetworksShareAClockAnyNumberOfOthersLeaveThemAlone) {
  NetworkTable table;
  uint32_t now = 8192 * 20;
  hearShared(table, 0, now);
  hearShared(table, 1, now);
  for (int n = 2; n < 12; n++) {
    for (int i = 0; i < 400; i++) {   // far more clocks than are followed at once
      table.collector.add(heardBeacon(1000 + i), -70, 1, now, 0);
    }
    hearShared(table, n, now);
    now += 100;
  }
  EXPECT_EQ(table.take(now).one_clock_recent, 12);
}

TEST(OneClock, TheCountIsAboutTheLastSecondsNotAboutEver) {
  NetworkTable table;
  uint32_t now = 8192 * 20;
  for (int n = 0; n < 12; n++) {
    hearShared(table, n, now);
  }
  EXPECT_EQ(table.take(now + 1000).one_clock_now, 12);
  EXPECT_EQ(table.take(now + 8192 + 1000).one_clock_now, 0);       // the next 8 seconds: none heard so far
  EXPECT_EQ(table.take(now + 8192 + 1000).one_clock_recent, 12);   // ... but heard just before
  EXPECT_EQ(table.take(now + 3 * 8192).one_clock_recent, 0);       // silence
  EXPECT_EQ(table.take(now + 3 * 8192).one_clock_id, 0);

  now += 3 * 8192;
  for (int n = 0; n < 4; n++) {   // a few of them come back
    hearShared(table, n, now);
  }
  guard::NetworkReport report = table.take(now + 100);
  EXPECT_EQ(report.one_clock_now, 4);
  EXPECT_EQ(report.one_clock_total, 4u);   // counted afresh: this is a new appearance of that clock
}

TEST(OneClock, ANetworkIsCountedOnceHoweverLongItsClockIsFollowed) {
  NetworkTable table;
  uint32_t now = 8192 * 20;
  for (int second = 0; second < 300; second++) {
    for (int n = 0; n < 12; n++) {
      hearShared(table, n, now);
    }
    now += 1000;
  }
  EXPECT_EQ(table.take(now).one_clock_total, 12u);
}

TEST(OneClock, WorksAcrossTheWrapAroundOfBothCounters) {
  NetworkTable table;
  uint32_t now = 0xFFFFFFFFu - 3000;   // milliseconds wrap on the way; so do the microseconds of reception
  for (int round = 0; round < 8; round++) {
    for (int n = 0; n < 11; n++) {
      hearShared(table, n, now);
    }
    now += 1000;
  }
  guard::NetworkReport report = table.take(now);
  EXPECT_EQ(report.one_clock_recent, 11);
  EXPECT_EQ(report.one_clock_total, 11u);
}

TEST(GuardOneClock, TenNetworksOfOneTransmitterAreAFloodThoughFewerThanTheLimitForNewOnes) {
  Rig rig;
  rig.startAndLearn(30);
  rig.hearOneTransmitter(100, 12, 11, -43);
  rig.advance(300);

  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: network flood, 12 networks from one transmitter, ch 11, rssi -43, e.g. \"Fake-111\"");
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 31s\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 42, most sharing a clock: 12\nattacks now: 1 | alerts: 1");
  EXPECT_EQ(rig.run("guard list"), "1. network flood, 0s, 12 networks from one transmitter, ch 11, strongest rssi -43");
}

TEST(GuardOneClock, NineNetworksWithOneClockCanBeARouterWithManyNames) {
  Rig rig;
  rig.startAndLearn(30);
  rig.advanceHearingOneTransmitter(120000, 100, 9, 30);
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 2m 31s\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 39, most sharing a clock: 9\nattacks now: 0 | alerts: 0");
}

TEST(GuardOneClock, AFloodThatWasThereBeforeTheGuardStartedIsRecognised) {
  Rig rig;
  rig.run("guard on");
  rig.advanceHearingOneTransmitter(3000, 100, 40, 30);   // the fake networks are simply part of what is around
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: network flood, 40 networks from one transmitter, ch 6, rssi -60, e.g. \"Fake-139\"");
  EXPECT_NE(rig.run("guard").find("networks heard: 70 (learning), most sharing a clock: 40"), std::string::npos);
}

TEST(GuardOneClock, ItGoesOnWhileTheTransmitterIsOnTheAirAndEndsWithASummary) {
  Rig rig;
  rig.startAndLearn(30);
  rig.advanceHearingOneTransmitter(400000, 100, 15, 30);   // no new networks after the first second
  std::vector<std::string> alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 2u);   // the beginning, and one reminder after five minutes
  EXPECT_EQ(alerts[1], "WIFI ATTACK goes on: network flood, 5m 00s, 15 networks from one transmitter, ch 6, strongest rssi -60");

  rig.advanceHearing(60000, 0, 30);   // the transmitter is gone, the real networks stay
  alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 3u);
  EXPECT_EQ(alerts[2], "WIFI ATTACK over: network flood, lasted 6m 39s, 15 networks from one transmitter, ch 6, strongest rssi -60");
  EXPECT_EQ(rig.run("guard list"), "No attacks now");
}

TEST(GuardOneClock, AFloodOfEverNewAddressesFromOneTransmitterSaysSo) {
  Rig rig;
  rig.startAndLearn(30);
  int next = 100;
  for (int second = 0; second < 20; second++) {   // forty new addresses a second, all with one clock
    rig.hearOneTransmitter(next, 40, 1, -50);
    next += 40;
    rig.advance(1000);
  }
  rig.advanceHearing(60000, 0, 30);
  std::vector<std::string> alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 2u);
  EXPECT_EQ(alerts[0], "WIFI ATTACK: network flood, 40 networks from one transmitter, ch 1, rssi -50, e.g. \"Fake-139\"");
  EXPECT_EQ(alerts[1], "WIFI ATTACK over: network flood, lasted 19s, 800 networks from one transmitter, ch 1, strongest rssi -50");
}

TEST(GuardOneClock, ManyNewNetworksWithTheirOwnClocksAreNotSaidToBeOneTransmitter) {
  Rig rig;
  rig.startAndLearn(30);
  rig.hearNetworks(100, 25, 11, -48);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: network flood, 25 new networks in 1 s, mostly ch 11, rssi -48, e.g. \"Net-124\"");
}

TEST(GuardOneClock, TheSameTransmitterSwitchedOnAgainIsReportedAgain) {
  Rig rig;
  rig.startAndLearn(30);
  rig.advanceHearingOneTransmitter(20000, 100, 12, 30);
  rig.advanceHearing(60000, 0, 30);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  rig.advanceHearingOneTransmitter(20000, 100, 12, 30);
  ASSERT_EQ(rig.sink.alerts().size(), 3u);
  EXPECT_EQ(rig.sink.alerts()[2].substr(0, 67), "WIFI ATTACK: network flood, 12 networks from one transmitter, ch 6,");
}

TEST(GuardOneClock, SwitchingOffForgetsIt) {
  Rig rig;
  rig.startAndLearn(30);
  rig.hearOneTransmitter(100, 12);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  rig.run("guard off");
  rig.run("guard on");
  rig.advanceHearing(40000, 0, 30);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 40s\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 72\nattacks now: 0 | alerts: 1");
}

TEST(GuardOneClock, EveryTextFitsOneMessage) {
  guard::NetworkFlood flood;
  memset(&flood, 0, sizeof(flood));
  flood.one_transmitter = true;
  flood.clock_networks = 0xFFFFFFFFu;
  flood.networks = 0xFFFFFFFFu;
  flood.clock_rssi = -128;
  flood.strongest_rssi = -128;
  flood.clock_channel = 13;
  flood.first_frame_at = 0;
  flood.last_frame_at = 0xFFFFFFFFu;
  memset(flood.example, 'W', sizeof(flood.example) - 1);

  char text[cmdch::MAX_MESSAGE_LEN];
  guard::describeFlood(flood, 0xFFFFFFFFu, text, sizeof(text));
  EXPECT_LE(strlen(text), 154u) << text;
  guard::describeFloodGoingOn(flood, 0xFFFFFFFFu, text, sizeof(text));
  EXPECT_LE(strlen(text), 154u) << text;
  guard::describeFloodOver(flood, text, sizeof(text));
  EXPECT_LE(strlen(text), 154u) << text;
}

/* --------------------------- one address, many names ("karma") --------------------------- */

namespace {

// Network number n giving a name, with its own clock.
void hearName(NetworkTable& table, int n, const char* name, uint32_t now, int8_t rssi = -60, uint8_t channel = 6) {
  table.collector.add(heardBeacon(n, name), rssi, channel, now, 0);
}

}  // namespace

TEST(GuardNetworks, AnAnswerToASearchIsReadLikeABeacon) {
  Bytes frame = beaconFrame(HOME, nameElement("Free Airport WiFi"), 5);
  frame[24] = 0x40;   // its clock
  guard::Beacon beacon;
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_EQ(memcmp(beacon.network, HOME.bytes, 6), 0);
  EXPECT_STREQ(beacon.name, "Free Airport WiFi");
  EXPECT_EQ(beacon.clock & 0xFF, 0x40u);
}

TEST(ManyNames, ANetworkThatKeepsItsNameIsNobody) {
  NetworkTable table;
  uint32_t now = 100000;
  for (int i = 0; i < 200; i++) {
    hearName(table, 1, "Home", now);
    hearName(table, 2, "", now);        // hides its name in the beacons ...
    hearName(table, 2, "Office", now);  // ... and gives it when asked: still one name
    now += 500;
  }
  guard::NetworkReport report = table.take(now);
  EXPECT_EQ(report.names_id, 0);
  EXPECT_EQ(report.names_recent, 0);
}

TEST(ManyNames, AnAddressGivingSeveralNamesIsCountedByDifferentNames) {
  NetworkTable table;
  uint32_t now = 100000;
  const char* asked_for[] = { "Home", "Cafe", "Home", "Airport", "Cafe", "Hotel", "Home" };
  for (const char* name : asked_for) {
    hearName(table, 7, name, now, -47, 11);
    now += 300;
  }
  hearName(table, 1, "Bystander", now);   // an ordinary network next to it
  guard::NetworkReport report = table.take(now);
  EXPECT_NE(report.names_id, 0);
  EXPECT_EQ(memcmp(report.names_address, numbered(7).bytes, 6), 0);
  EXPECT_EQ(report.names_recent, 4);   // Home, Cafe, Airport, Hotel
  EXPECT_EQ(report.names_total, 4u);
  EXPECT_EQ(report.names_heard, 6);    // every change of name
  EXPECT_EQ(report.names_rssi, -47);
  EXPECT_EQ(report.names_channel, 11);
  EXPECT_STREQ(report.names_examples[0], "Hotel");     // the latest new name first
  EXPECT_STREQ(report.names_examples[1], "Airport");
  EXPECT_EQ(table.take(now).names_heard, 0);
}

TEST(ManyNames, ANetworkRenamedOnceIsNotAnAttacker) {
  NetworkTable table;
  uint32_t now = 100000;
  for (int i = 0; i < 20; i++) {
    hearName(table, 3, "OldName", now);
    now += 1000;
  }
  for (int i = 0; i < 200; i++) {
    hearName(table, 3, "NewName", now);
    now += 1000;
  }
  guard::NetworkReport report = table.take(now);
  EXPECT_EQ(report.names_recent, 0);   // two names once, long ago
  EXPECT_EQ(report.names_heard, 0);
}

TEST(ManyNames, OnlyNamesOfTheLastMinuteCount) {
  NetworkTable table;
  uint32_t now = 100000;
  hearName(table, 7, "A", now);
  hearName(table, 7, "B", now);
  hearName(table, 7, "C", now);
  EXPECT_EQ(table.take(now).names_recent, 3);
  now += 50000;
  hearName(table, 7, "D", now);
  EXPECT_EQ(table.take(now).names_recent, 4);
  now += 30000;   // A, B and C are older than a minute by now
  EXPECT_EQ(table.take(now).names_recent, 0);   // one name alone is nothing to report
  hearName(table, 7, "E", now);
  guard::NetworkReport report = table.take(now);
  EXPECT_EQ(report.names_recent, 2);   // D and E
  EXPECT_EQ(report.names_total, 5u);
}

TEST(ManyNames, AfterAMinuteOfQuietItIsCountedAndDescribedAfresh) {
  NetworkTable table;
  uint32_t now = 100000;
  for (const char* name : { "A", "B", "C", "D", "E" }) {
    hearName(table, 7, name, now, -37, 6);
  }
  guard::NetworkReport first = table.take(now);
  EXPECT_EQ(first.names_total, 5u);

  now += 90000;
  for (const char* name : { "E", "F", "G" }) {   // back, weaker and on another channel
    hearName(table, 7, name, now, -60, 11);
  }
  guard::NetworkReport second = table.take(now);
  EXPECT_NE(second.names_id, first.names_id);
  EXPECT_EQ(second.names_recent, 3);   // E (the name it still had), F and G
  EXPECT_EQ(second.names_total, 3u);   // not eight: the five from before are another story
  EXPECT_EQ(second.names_rssi, -60);
  EXPECT_EQ(second.names_channel, 11);
  EXPECT_STREQ(second.names_examples[0], "G");
}

TEST(ManyNames, MoreNamesThanAreRememberedStillCount) {
  NetworkTable table;
  uint32_t now = 100000;
  char name[16];
  for (int k = 0; k < 500; k++) {
    snprintf(name, sizeof(name), "Name-%d", k);
    hearName(table, 7, name, now);
    now += 50;
  }
  guard::NetworkReport report = table.take(now);
  EXPECT_EQ(report.names_recent, guard::NAMES_FOLLOWED);
  EXPECT_EQ(report.names_total, 500u);
}

TEST(ManyNames, TheBusiestOfSeveralAddressesIsReportedAndOthersDoNotPushItOut) {
  NetworkTable table;
  uint32_t now = 100000;
  char name[16];
  for (int k = 0; k < 6; k++) {
    snprintf(name, sizeof(name), "Lure-%d", k);
    hearName(table, 7, name, now);
  }
  for (int n = 100; n < 140; n++) {   // forty networks that each changed their name once
    hearName(table, n, "Before", now);
    hearName(table, n, "After", now);
    now += 100;
  }
  guard::NetworkReport report = table.take(now);
  EXPECT_EQ(memcmp(report.names_address, numbered(7).bytes, 6), 0);
  EXPECT_EQ(report.names_recent, 6);
}

TEST(GuardNames, FourNamesFromOneAddressRaiseAnAlert) {
  Rig rig;
  rig.startAndLearn(30);
  rig.hearNames(900, 0, 3, 6, -52);
  rig.advance(2000);
  EXPECT_TRUE(rig.sink.alerts().empty());   // three names: one short of the limit
  rig.hearNames(900, 3, 2, 6, -48);
  rig.advance(300);

  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: karma, 02:99:00:00:03:84 gives 5 network names, ch 6, rssi -48, e.g. \"Name-4\", \"Name-3\"");
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 33s\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 31\nattacks now: 1 | alerts: 1");
  EXPECT_EQ(rig.run("guard list"), "1. karma, 02:99:00:00:03:84, 0s, 5 network names, ch 6, strongest rssi -48");
}

TEST(GuardNames, ItWorksFromTheFirstSecondAfterTheStart) {
  Rig rig;
  rig.run("guard on");
  rig.hearNames(900, 0, 8);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0].substr(0, 62), "WIFI ATTACK: karma, 02:99:00:00:03:84 gives 8 network names, c");
}

TEST(GuardNames, ItGoesOnWhileNamesKeepChangingAndEndsWithASummary) {
  Rig rig;
  rig.startAndLearn(30);
  int next = 0;
  for (int second = 0; second < 400; second++) {   // a new name every second, as devices around ask for theirs
    rig.hearNames(900, next++, 1, 1, -55);
    rig.hearNetworks(0, 30);
    rig.advance(1000);
  }
  std::vector<std::string> alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 2u);   // the beginning, and one reminder after five minutes
  EXPECT_EQ(alerts[0], "WIFI ATTACK: karma, 02:99:00:00:03:84 gives 4 network names, ch 1, rssi -55, e.g. \"Name-3\", \"Name-2\"");
  EXPECT_EQ(alerts[1], "WIFI ATTACK goes on: karma, 02:99:00:00:03:84, 5m 00s, 304 network names, ch 1, strongest rssi -55");

  rig.advanceHearing(60000, 0, 30);
  alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 3u);
  EXPECT_EQ(alerts[2], "WIFI ATTACK over: karma, 02:99:00:00:03:84, lasted 6m 36s, 400 network names, ch 1, strongest rssi -55");
  EXPECT_EQ(rig.run("guard list"), "No attacks now");
}

TEST(GuardNames, TheSameFewNamesGivenInTurnAreAnAttackThatGoesOn) {
  Rig rig;
  rig.startAndLearn(30);
  for (int second = 0; second < 120; second++) {   // five names round and round
    rig.hearNames(900, second % 5, 1);
    rig.advance(1000);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.run("guard list"), "1. karma, 02:99:00:00:03:84, 1m 56s, 5 network names, ch 6, strongest rssi -60");
}

TEST(GuardNames, AnAddressWithOneNameAmongAFloodIsNotKarma) {
  Rig rig;
  rig.startAndLearn(30);
  rig.hearOneTransmitter(100, 40);   // a flood: forty addresses, one name each
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0].substr(0, 27), "WIFI ATTACK: network flood,");
}

TEST(GuardNames, SwitchingOffForgetsIt) {
  Rig rig;
  rig.startAndLearn(30);
  rig.hearNames(900, 0, 6);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  rig.run("guard off");
  rig.run("guard on");
  rig.advanceHearing(120000, 0, 30);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.run("guard list"), "No attacks now");
}

TEST(GuardNames, EveryTextFitsOneMessage) {
  guard::ManyNames names;
  memset(&names, 0, sizeof(names));
  memset(names.address, 0xFF, 6);
  names.names = 0xFFFFFFFFu;
  names.strongest_rssi = -128;
  names.channel = 13;
  names.first_frame_at = 0;
  names.last_frame_at = 0xFFFFFFFFu;
  memset(names.examples[0], 'W', guard::NETWORK_NAME_SIZE - 1);

  char text[cmdch::MAX_MESSAGE_LEN];
  for (int second_example = 0; second_example < 3; second_example++) {
    memset(names.examples[1], 0, guard::NETWORK_NAME_SIZE);
    memset(names.examples[1], 'M', second_example == 0 ? 0 : second_example == 1 ? 5 : guard::NETWORK_NAME_SIZE - 1);
    guard::describeNames(names, text, sizeof(text));
    EXPECT_LE(strlen(text), 154u) << text;
    EXPECT_EQ(text[strlen(text) - 1], '"') << text;   // never cut in the middle of a name
  }
  guard::describeNamesGoingOn(names, 0xFFFFFFFFu, text, sizeof(text));
  EXPECT_LE(strlen(text), 154u) << text;
  guard::describeNamesOver(names, text, sizeof(text));
  EXPECT_LE(strlen(text), 154u) << text;
}

/* --------------------------------- known attack tools --------------------------------- */

namespace {

const Address PWNAGOTCHI_SENDER = { { 0xDE, 0xAD, 0xBE, 0xEF, 0xDE, 0xAD } };
const Address UNIT = { { 0xB8, 0x27, 0xEB, 0x12, 0x34, 0x56 } };
const uint16_t MARAUDER_BEACON_NUMBER = 0x6CC0;   // bytes c0 6c
const uint16_t MARAUDER_DISCONNECT_NUMBER = 0xFFF0;   // bytes f0 ff

const char* const RICK_ROLL[8] = {
  "01 Never gonna give you up", "02 Never gonna let you down", "03 Never gonna run around", "04 and desert you",
  "05 Never gonna make you cry", "06 Never gonna say goodbye", "07 Never gonna tell a lie", "08 and hurt you",
};

Bytes element(uint8_t type, const std::string& content) {
  Bytes bytes;
  bytes.push_back(type);
  bytes.push_back((uint8_t)content.size());
  bytes.insert(bytes.end(), content.begin(), content.end());
  return bytes;
}

Bytes joined(const Bytes& first, const Bytes& second) {
  Bytes all = first;
  all.insert(all.end(), second.begin(), second.end());
  return all;
}

// A beacon as a Pwnagotchi sends it: its fixed address as the sender, the unit's own as the third.
Bytes pwnagotchiFrame(const Address& unit, const Bytes& elements, const Address& sender = PWNAGOTCHI_SENDER) {
  Bytes frame = beaconFrame(unit, elements);
  memcpy(&frame[10], sender.bytes, 6);
  return frame;
}

guard::Announcement announcementOf(const Bytes& frame) {
  guard::Beacon beacon;
  EXPECT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  guard::Announcement announcement;
  memset(&announcement, 0xEE, sizeof(announcement));
  guard::readAnnouncement(frame.data(), frame.size(), beacon, announcement);
  return announcement;
}

guard::Announcement heardAnnouncement(int n, const char* name, uint16_t sequence) {
  guard::Announcement announcement;
  memset(&announcement, 0, sizeof(announcement));
  memcpy(announcement.network, numbered(n).bytes, 6);
  snprintf(announcement.name, sizeof(announcement.name), "%s", name);
  announcement.sequence = sequence;
  return announcement;
}

guard::DisconnectTraits traits(uint16_t reason, bool deauth, bool disassoc, bool from_network, bool from_devices,
                               bool to_everyone = false) {
  guard::DisconnectTraits result;
  memset(&result, 0, sizeof(result));
  result.reason = reason;
  result.deauth = deauth;
  result.disassoc = disassoc;
  result.from_network = from_network;
  result.from_devices = from_devices;
  result.to_everyone = to_everyone;
  return result;
}

}  // namespace

TEST(ToolPatterns, EveryToolHasAName) {
  for (int tool = guard::TOOL_NONE + 1; tool < guard::TOOL_COUNT; tool++) {
    EXPECT_GT(strlen(guard::toolName((uint8_t)tool)), 3u) << tool;
  }
  EXPECT_STREQ("", guard::toolName(guard::TOOL_NONE));
  EXPECT_STREQ("", guard::toolName(guard::TOOL_COUNT));
  EXPECT_STREQ("", guard::toolName(255));
  EXPECT_STREQ("ESP32 Marauder", guard::toolName(guard::TOOL_MARAUDER));
}

TEST(ToolPatterns, ThePwnagotchisAddressAndElements) {
  EXPECT_TRUE(guard::isPwnagotchiSender(PWNAGOTCHI_SENDER.bytes));
  EXPECT_FALSE(guard::isPwnagotchiSender(HOME.bytes));
  for (int type = 0; type < 256; type++) {
    EXPECT_EQ(type >= 222 && type <= 226, guard::isPwnagotchiElement((uint8_t)type)) << type;
  }
}

TEST(ToolPatterns, TheNumberMarauderWritesIntoItsFakeNetworks) {
  EXPECT_EQ(guard::TOOL_MARAUDER, guard::toolOfBeaconNumber(MARAUDER_BEACON_NUMBER));
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfBeaconNumber(0));
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfBeaconNumber(0x6CC1));
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfBeaconNumber(MARAUDER_DISCONNECT_NUMBER));
}

TEST(ToolPatterns, DisconnectsOfMarauderAreKnownByTheirStandingNumber) {
  guard::DisconnectTraits marauder = traits(2, true, false, true, false);
  marauder.number_stands = true;
  marauder.sequence = MARAUDER_DISCONNECT_NUMBER;
  EXPECT_EQ(guard::TOOL_MARAUDER, guard::toolOfDisconnects(marauder));

  marauder.number_stands = false;   // a few frames that happen to carry it
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfDisconnects(marauder));
  marauder.number_stands = true;
  marauder.sequence = 0x0010;
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfDisconnects(marauder));
}

TEST(ToolPatterns, DisconnectsOfTheOtherToolsAreKnownByReasonAndDirection) {
  // ESP8266 Deauther: both kinds of frame, reason 1
  EXPECT_EQ(guard::TOOL_DEAUTHER, guard::toolOfDisconnects(traits(1, true, true, true, true)));
  EXPECT_EQ(guard::TOOL_DEAUTHER, guard::toolOfDisconnects(traits(1, true, true, true, false, true)));
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfDisconnects(traits(1, true, false, true, true)));
  // aireplay-ng: deauthentications with reason 7, both ways or to everyone
  EXPECT_EQ(guard::TOOL_AIREPLAY, guard::toolOfDisconnects(traits(7, true, false, true, true)));
  EXPECT_EQ(guard::TOOL_AIREPLAY, guard::toolOfDisconnects(traits(7, true, false, true, false, true)));
  // bettercap: the same with reason 6
  EXPECT_EQ(guard::TOOL_BETTERCAP, guard::toolOfDisconnects(traits(6, true, false, true, true)));
}

TEST(ToolPatterns, AnAccessPointSpeakingForItselfLooksLikeNoTool) {
  // reasons 6 and 7 are what access points give themselves: to one device, in their own name
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfDisconnects(traits(7, true, false, true, false)));
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfDisconnects(traits(6, true, false, true, false)));
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfDisconnects(traits(7, false, true, true, true)));   // disassociations
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfDisconnects(traits(0, true, false, true, true)));   // no reason readable
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfDisconnects(traits(3, true, false, true, true)));
}

TEST(ToolPatterns, NamesOfTheListsAreFoundExactly) {
  guard::ListedName found;
  ASSERT_TRUE(guard::findListedName("01 Never gonna give you up", found));
  EXPECT_EQ(guard::TOOL_MARAUDER, found.tool);
  EXPECT_EQ(guard::LIST_RICK_ROLL, found.list);
  EXPECT_EQ(0, found.index);
  ASSERT_TRUE(guard::findListedName("08 and hurt you", found));
  EXPECT_EQ(7, found.index);
  ASSERT_TRUE(guard::findListedName("Winternet is Coming", found));
  EXPECT_EQ(guard::LIST_FUNNY, found.list);
  EXPECT_EQ(11, found.index);

  EXPECT_FALSE(guard::findListedName("", found));
  EXPECT_FALSE(guard::findListedName("01 Never gonna give you u", found));
  EXPECT_FALSE(guard::findListedName("01 never gonna give you up", found));
  EXPECT_FALSE(guard::findListedName("Home WiFi", found));

  EXPECT_STREQ("rick roll", guard::listName(guard::LIST_RICK_ROLL));
  EXPECT_STREQ("funny", guard::listName(guard::LIST_FUNNY));
  EXPECT_STREQ("", guard::listName(guard::LIST_NONE));
  EXPECT_EQ(guard::TOOL_MARAUDER, guard::toolOfList(guard::LIST_FUNNY));
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfList(guard::LIST_NONE));
}

TEST(ToolPatterns, EveryListedNameFitsANetworkNameAndIsFoundOnce) {
  int found_names = 0;
  for (uint8_t list = 1; list < guard::LIST_COUNT; list++) {
    EXPECT_GT(strlen(guard::listName(list)), 0u);
  }
  for (const char* name : RICK_ROLL) {
    guard::ListedName found;
    ASSERT_TRUE(guard::findListedName(name, found)) << name;
    EXPECT_LT(strlen(name), guard::NETWORK_NAME_SIZE);
    EXPECT_LT(found.index, guard::LIST_MAX_NAMES);
    found_names++;
  }
  EXPECT_EQ(8, found_names);
}

TEST(ToolPatterns, TheToolsOwnNetworksAreKnownByTheirDefaultNames) {
  EXPECT_EQ(guard::TOOL_DEAUTHER, guard::toolOfOwnNetwork("pwned"));
  EXPECT_EQ(guard::TOOL_MARAUDER, guard::toolOfOwnNetwork("MarauderOTA"));
  EXPECT_EQ(guard::TOOL_PENTEST_ESP32, guard::toolOfOwnNetwork("ManagementAP"));
  EXPECT_EQ(guard::TOOL_GHOST_ESP, guard::toolOfOwnNetwork("GhostNet"));
  EXPECT_EQ(guard::TOOL_BRUCE, guard::toolOfOwnNetwork("BruceNet"));
  EXPECT_EQ(guard::TOOL_NEMO, guard::toolOfOwnNetwork("NEMO Free WiFi"));
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfOwnNetwork("pwned2"));
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfOwnNetwork("Pwned"));
  EXPECT_EQ(guard::TOOL_NONE, guard::toolOfOwnNetwork(""));
}

/* ------------------------------ reading an announcement ------------------------------ */

TEST(GuardTools, ReadsTheRunningNumberAndTheRepeatMark) {
  Bytes frame = beaconFrame(HOME, nameElement("Home"));
  frame[22] = 0xC0;
  frame[23] = 0x6C;
  guard::Announcement announcement = announcementOf(frame);
  EXPECT_EQ(0x6CC0, announcement.sequence);
  EXPECT_FALSE(announcement.marked_repeat);
  EXPECT_FALSE(announcement.pwnagotchi);
  EXPECT_STREQ("Home", announcement.name);
  EXPECT_EQ(0, memcmp(announcement.network, HOME.bytes, 6));
  EXPECT_STREQ("", announcement.unit_name);

  frame[1] |= 0x08;
  EXPECT_TRUE(announcementOf(frame).marked_repeat);
}

TEST(GuardTools, RecognisesAPwnagotchiAndReadsTheNameItGivesItself) {
  Bytes elements = joined(element(224, "0123456789abcdef"),
                          element(222, "{\"name\":\"pwny\",\"version\":\"1.5.5\",\"pwnd_tot\":42}"));
  guard::Announcement announcement = announcementOf(pwnagotchiFrame(UNIT, elements));
  EXPECT_TRUE(announcement.pwnagotchi);
  EXPECT_STREQ("pwny", announcement.unit_name);
  EXPECT_EQ(0, memcmp(announcement.network, UNIT.bytes, 6));
  EXPECT_STREQ("", announcement.name);

  // the same text as another program writes it, with spaces
  elements = element(222, "{\"epoch\": 3, \"name\" : \"second one\", \"x\": 1}");
  EXPECT_STREQ("second one", announcementOf(pwnagotchiFrame(UNIT, elements)).unit_name);
}

TEST(GuardTools, ThePwnagotchisAddressAloneIsNotEnough) {
  // somebody's access point with that address as a joke: a network like any other
  guard::Announcement announcement = announcementOf(pwnagotchiFrame(UNIT, nameElement("dead beef")));
  EXPECT_FALSE(announcement.pwnagotchi);
  EXPECT_STREQ("dead beef", announcement.name);

  // its elements from another sender: not one either
  Bytes elements = element(222, "{\"name\":\"pwny\"}");
  EXPECT_FALSE(announcementOf(pwnagotchiFrame(UNIT, elements, HOME)).pwnagotchi);

  // and it announces itself in beacons, not in answers
  Bytes answer = pwnagotchiFrame(UNIT, elements);
  answer[0] = 0x50;
  EXPECT_FALSE(announcementOf(answer).pwnagotchi);
}

TEST(GuardTools, APwnagotchiWhoseNameCannotBeReadIsStillOne) {
  // compressed description
  Bytes elements = joined(element(223, "\x01"), element(222, "x\x9c\"name\":\"zzz\""));
  guard::Announcement announcement = announcementOf(pwnagotchiFrame(UNIT, elements));
  EXPECT_TRUE(announcement.pwnagotchi);
  EXPECT_STREQ("", announcement.unit_name);

  // no description at all, only its identity
  announcement = announcementOf(pwnagotchiFrame(UNIT, element(224, "0123456789abcdef")));
  EXPECT_TRUE(announcement.pwnagotchi);
  EXPECT_STREQ("", announcement.unit_name);

  // a description without a name, with a name that is not text, with the word inside other text
  EXPECT_STREQ("", announcementOf(pwnagotchiFrame(UNIT, element(222, "{\"version\":\"1\"}"))).unit_name);
  EXPECT_STREQ("", announcementOf(pwnagotchiFrame(UNIT, element(222, "{\"name\":17}"))).unit_name);
  EXPECT_STREQ("", announcementOf(pwnagotchiFrame(UNIT, element(222, "{\"x\":\"a \\\"name\\\" b\"}"))).unit_name);
  EXPECT_STREQ("", announcementOf(pwnagotchiFrame(UNIT, element(222, "{\"nickname\":\"nick\"}"))).unit_name);
  EXPECT_STREQ("", announcementOf(pwnagotchiFrame(UNIT, element(222, "{\"name\""))).unit_name);
  EXPECT_STREQ("", announcementOf(pwnagotchiFrame(UNIT, element(222, ""))).unit_name);
}

TEST(GuardTools, AHostileUnitNameIsMadeSafe) {
  // unprintable bytes, a backslash, and no end
  std::string text = "{\"name\":\"a";
  text += '\x01';
  text += "b\\c";
  text += '\xFF';
  guard::Announcement announcement = announcementOf(pwnagotchiFrame(UNIT, element(222, text)));
  EXPECT_STREQ("a?b?c?", announcement.unit_name);

  // longer than a network name: cut
  std::string long_text = "{\"name\":\"" + std::string(200, 'n') + "\"}";
  announcement = announcementOf(pwnagotchiFrame(UNIT, element(222, long_text)));
  EXPECT_EQ(std::string(32, 'n'), announcement.unit_name);

  // only the first piece of the description is looked at
  Bytes two_pieces = joined(element(222, "{\"version\":\"1\","), element(222, "\"name\":\"late\"}"));
  EXPECT_STREQ("", announcementOf(pwnagotchiFrame(UNIT, two_pieces)).unit_name);
}

TEST(GuardTools, ElementsCutShortAreNotReadBeyondTheFrame) {
  Bytes elements = element(222, "{\"name\":\"pwny\"}");
  Bytes frame = pwnagotchiFrame(UNIT, elements);
  for (size_t len = 36; len <= frame.size(); len++) {
    Bytes exact(frame.begin(), frame.begin() + (long)len);   // its own block: reading beyond it is caught
    guard::Beacon beacon;
    ASSERT_TRUE(guard::readBeacon(exact.data(), exact.size(), beacon));
    guard::Announcement announcement;
    guard::readAnnouncement(exact.data(), exact.size(), beacon, announcement);
    EXPECT_EQ(len == frame.size(), announcement.pwnagotchi) << len;
  }
  // an element that claims more than is there
  Bytes lying = pwnagotchiFrame(UNIT, Bytes{ 222, 200, '{', '"' });
  EXPECT_FALSE(announcementOf(lying).pwnagotchi);
}

/* --------------------------------- counting the traces --------------------------------- */

TEST(ToolCollector, ANetworkWhoseNumberStandsStillIsNoticed) {
  guard::ToolCollector collector;
  guard::ToolReport report;

  collector.add(heardAnnouncement(1, "Fake", 0x1230), -60, 6, 1000);
  collector.take(report, 1100);
  EXPECT_EQ(0, report.standing_now);   // one announcement says nothing yet

  collector.add(heardAnnouncement(1, "Fake", 0x1230), -55, 3, 1200);
  collector.take(report, 1300);
  EXPECT_EQ(1, report.standing_now);
  EXPECT_EQ(1, report.standing_heard);
  EXPECT_EQ(guard::TOOL_NONE, report.standing_tool);
  EXPECT_EQ(-55, report.standing_rssi);
  EXPECT_EQ(3, report.standing_channel);
  EXPECT_STREQ("Fake", report.standing_name);

  collector.take(report, 1500);   // nothing new heard, but it is still there
  EXPECT_EQ(1, report.standing_now);
  EXPECT_EQ(0, report.standing_heard);
}

TEST(ToolCollector, ANumberThatRunsIsARealTransmitter) {
  guard::ToolCollector collector;
  guard::ToolReport report;
  for (int i = 0; i < 50; i++) {
    collector.add(heardAnnouncement(1, "Home", (uint16_t)(i << 4)), -60, 6, 1000 + (uint32_t)i * 100);
  }
  collector.take(report, 7000);
  EXPECT_EQ(0, report.standing_now);
  EXPECT_EQ(0, report.standing_heard);

  // one that stood still and then runs again is no longer counted
  collector.add(heardAnnouncement(2, "Odd", 0x0500), -60, 6, 7000);
  collector.add(heardAnnouncement(2, "Odd", 0x0500), -60, 6, 7100);
  collector.take(report, 7200);
  EXPECT_EQ(1, report.standing_now);
  collector.add(heardAnnouncement(2, "Odd", 0x0510), -60, 6, 7300);
  collector.take(report, 7400);
  EXPECT_EQ(0, report.standing_now);
}

TEST(ToolCollector, AFrameSentAgainCarriesItsNumberAgainAndRightlySo) {
  guard::ToolCollector collector;
  guard::ToolReport report;
  collector.add(heardAnnouncement(1, "Home", 0x0500), -60, 6, 1000);
  guard::Announcement again = heardAnnouncement(1, "Home", 0x0500);
  again.marked_repeat = true;
  for (int i = 0; i < 5; i++) {
    collector.add(again, -60, 6, 1001 + (uint32_t)i);
  }
  collector.take(report, 1100);
  EXPECT_EQ(0, report.standing_now);
}

TEST(ToolCollector, StandingNetworksAreCountedAndForgottenWhenTheyGoQuiet) {
  guard::ToolCollector collector;
  guard::ToolReport report;
  for (int pass = 0; pass < 2; pass++) {
    for (int n = 0; n < 5; n++) {
      collector.add(heardAnnouncement(n, "Fake", 0x0770), -60, 6, 1000 + (uint32_t)pass * 500);
    }
  }
  collector.take(report, 2000);
  EXPECT_EQ(5, report.standing_now);
  EXPECT_EQ(5, report.standing_heard);

  // two of them keep going, the others stop
  for (uint32_t at = 3000; at <= 20000; at += 1000) {
    collector.add(heardAnnouncement(0, "Fake", 0x0770), -60, 6, at);
    collector.add(heardAnnouncement(1, "Fake", 0x0770), -60, 6, at);
  }
  collector.take(report, 20000);
  EXPECT_EQ(2, report.standing_now);

  collector.take(report, 20000 + (guard::TOOL_RECENT_SECONDS + 2) * 1024);
  EXPECT_EQ(0, report.standing_now);

  // one that comes back has to show its number twice again
  collector.add(heardAnnouncement(0, "Fake", 0x0770), -60, 6, 60000);
  collector.take(report, 60100);
  EXPECT_EQ(0, report.standing_now);
  collector.add(heardAnnouncement(0, "Fake", 0x0770), -60, 6, 60200);
  collector.take(report, 60300);
  EXPECT_EQ(1, report.standing_now);
}

TEST(ToolCollector, TheNumberOfAKnownToolNamesIt) {
  guard::ToolCollector collector;
  guard::ToolReport report;
  collector.add(heardAnnouncement(1, "x", MARAUDER_BEACON_NUMBER), -60, 6, 1000);
  collector.take(report, 1100);
  EXPECT_EQ(1, report.numbered_heard);   // counted whichever network it was of
  EXPECT_EQ(guard::TOOL_MARAUDER, report.numbered_tool);
  EXPECT_EQ(0, report.standing_now);

  collector.add(heardAnnouncement(1, "x", MARAUDER_BEACON_NUMBER), -60, 6, 1200);
  collector.take(report, 1300);
  EXPECT_EQ(1, report.standing_now);
  EXPECT_EQ(guard::TOOL_MARAUDER, report.standing_tool);

  collector.take(report, 1400);
  EXPECT_EQ(0, report.numbered_heard);
  EXPECT_EQ(guard::TOOL_NONE, report.numbered_tool);
}

TEST(ToolCollector, ManyRealNetworksNeverLookLikeATool) {
  guard::ToolCollector collector;
  guard::ToolReport report;
  // far more networks than places, heard over and over, each counting its number up
  for (int pass = 0; pass < 40; pass++) {
    for (int n = 0; n < 500; n++) {
      collector.add(heardAnnouncement(n, "Net", (uint16_t)((pass * 3 + n) << 4)), -60, 6, 1000 + (uint32_t)pass * 100);
    }
    collector.take(report, 1050 + (uint32_t)pass * 100);
    ASSERT_EQ(0, report.standing_now) << pass;
    ASSERT_EQ(0, report.standing_heard) << pass;
  }
}

TEST(ToolCollector, NamesOfAToolsListAreCountedPerListAndForgotten) {
  guard::ToolCollector collector;
  guard::ToolReport report;
  collector.add(heardAnnouncement(1, RICK_ROLL[0], 0x0010), -60, 6, 1000);
  collector.add(heardAnnouncement(2, RICK_ROLL[1], 0x0020), -50, 11, 1000);
  collector.add(heardAnnouncement(1, RICK_ROLL[0], 0x0030), -60, 6, 1100);   // the same name again
  collector.add(heardAnnouncement(3, "FBI Surveillance Van 4", 0x0040), -70, 1, 1100);
  collector.add(heardAnnouncement(4, "Home", 0x0050), -40, 6, 1100);
  collector.take(report, 1200);
  EXPECT_EQ(2, report.listed_now);
  EXPECT_EQ(guard::LIST_RICK_ROLL, report.listed_list);
  EXPECT_EQ(guard::TOOL_MARAUDER, report.listed_tool);
  EXPECT_EQ(4, report.listed_heard);
  EXPECT_EQ(-50, report.listed_rssi);
  EXPECT_EQ(11, report.listed_channel);
  EXPECT_STREQ("FBI Surveillance Van 4", report.listed_name);

  collector.add(heardAnnouncement(5, RICK_ROLL[7], 0x0060), -60, 6, 5000);
  collector.take(report, 5100);
  EXPECT_EQ(3, report.listed_now);
  EXPECT_EQ(1, report.listed_heard);

  // the first two were last heard 15 s ago and more: only the third is left, then none
  collector.take(report, 1100 + (guard::TOOL_RECENT_SECONDS + 2) * 1024);
  EXPECT_EQ(1, report.listed_now);
  collector.take(report, 5000 + (guard::TOOL_RECENT_SECONDS + 2) * 1024);
  EXPECT_EQ(0, report.listed_now);
  EXPECT_EQ(guard::LIST_NONE, report.listed_list);
}

TEST(ToolCollector, AToolsOwnNetworkAndAPwnagotchiAreHandedOn) {
  guard::ToolCollector collector;
  guard::ToolReport report;
  collector.take(report, 1000);
  EXPECT_EQ(0, report.own_heard);
  EXPECT_EQ(0, report.pwnagotchi_heard);

  collector.add(heardAnnouncement(7, "pwned", 0x0010), -70, 1, 1000);
  collector.add(heardAnnouncement(7, "pwned", 0x0020), -62, 2, 1100);
  guard::Announcement unit;
  memset(&unit, 0, sizeof(unit));
  memcpy(unit.network, UNIT.bytes, 6);
  unit.pwnagotchi = true;
  snprintf(unit.unit_name, sizeof(unit.unit_name), "pwny");
  collector.add(unit, -80, 4, 1000);
  unit.unit_name[0] = 0;   // the next one's name could not be read: the one known stays
  collector.add(unit, -75, 5, 1100);
  collector.take(report, 1200);

  EXPECT_EQ(2, report.own_heard);
  EXPECT_EQ(guard::TOOL_DEAUTHER, report.own_tool);
  EXPECT_EQ(0, memcmp(report.own_address, numbered(7).bytes, 6));
  EXPECT_STREQ("pwned", report.own_name);
  EXPECT_EQ(-62, report.own_rssi);
  EXPECT_EQ(2, report.own_channel);

  EXPECT_EQ(2, report.pwnagotchi_heard);
  EXPECT_EQ(0, memcmp(report.pwnagotchi_unit, UNIT.bytes, 6));
  EXPECT_STREQ("pwny", report.pwnagotchi_name);
  EXPECT_EQ(-75, report.pwnagotchi_rssi);
  EXPECT_EQ(5, report.pwnagotchi_channel);
  EXPECT_EQ(0, report.standing_now);   // a Pwnagotchi's frames are not looked at as a network's

  collector.take(report, 1300);
  EXPECT_EQ(0, report.own_heard);
  EXPECT_EQ(0, report.pwnagotchi_heard);
}

TEST(ToolCollector, ClearForgetsEverything) {
  guard::ToolCollector collector;
  guard::ToolReport report;
  for (int pass = 0; pass < 2; pass++) {
    for (int n = 0; n < 3; n++) {
      collector.add(heardAnnouncement(n, RICK_ROLL[n], 0x0770), -60, 6, 1000);
    }
  }
  collector.clear();
  collector.take(report, 1100);
  EXPECT_EQ(0, report.standing_now);
  EXPECT_EQ(0, report.listed_now);
  EXPECT_EQ(0, report.numbered_heard);
}

TEST(ToolCollector, CountersStopAtTheirLimitAndTimeMayWrapAround) {
  guard::ToolCollector collector;
  guard::ToolReport report;
  for (int i = 0; i < 70000; i++) {
    collector.add(heardAnnouncement(1, RICK_ROLL[0], MARAUDER_BEACON_NUMBER), -60, 6, 1000);
  }
  collector.take(report, 1100);
  EXPECT_EQ(65535, report.standing_heard);
  EXPECT_EQ(65535, report.numbered_heard);
  EXPECT_EQ(65535, report.listed_heard);

  // across the wrap of the millisecond counter
  guard::ToolCollector late;
  late.add(heardAnnouncement(1, "x", 0x0100), -60, 6, 0xFFFFFF00u);
  late.add(heardAnnouncement(1, "x", 0x0100), -60, 6, 0x00000100u);
  late.take(report, 0x00000200u);
  EXPECT_EQ(1, report.standing_now);
}

/* ------------------------------- what the guard makes of it ------------------------------- */

TEST(GuardTools, APwnagotchiNearbyIsToldAtOnce) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hearPwnagotchi(rig.now, UNIT, "pwny", 4, -63);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI TOOL: Pwnagotchi nearby, name \"pwny\", ch 4, rssi -63");
  EXPECT_EQ(1, rig.guard_module.toolsNearby());
  EXPECT_EQ(0, rig.guard_module.attacksNow());

  // heard again and again: nothing more to say
  for (int i = 0; i < 20; i++) {
    rig.radio.hearPwnagotchi(rig.now, UNIT, "pwny", 4, -63);
    rig.advance(5000);
  }
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
}

TEST(GuardTools, APwnagotchiWithoutAReadableNameIsToldToo) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hearPwnagotchi(rig.now, UNIT, "", 11, -70);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI TOOL: Pwnagotchi nearby, ch 11, rssi -70");
}

TEST(GuardTools, AToolThatStaysIsMentionedAgainRarelyAndThatItIsGone) {
  Rig rig;
  rig.run("guard on");
  uint32_t until = rig.now + guard::TOOL_REMINDER_MILLIS + 20000;
  while (rig.now < until) {
    rig.radio.hearPwnagotchi(rig.now, UNIT, "pwny", 4, rig.now < 600000 ? -63 : -51);
    rig.advance(10000);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1], "WIFI TOOL still here: Pwnagotchi \"pwny\", 30m 00s, ch 4, strongest rssi -51");

  // silence shorter than the limit: both sides hop through the channels
  rig.advance(guard::TOOL_GONE_MILLIS - 20000);
  EXPECT_EQ(rig.sink.alerts().size(), 2u);
  rig.radio.hearPwnagotchi(rig.now, UNIT, "pwny", 4, -70);
  rig.advance(guard::TOOL_GONE_MILLIS - 20000);
  EXPECT_EQ(rig.sink.alerts().size(), 2u);

  rig.advance(30000);
  ASSERT_EQ(rig.sink.alerts().size(), 3u);
  EXPECT_EQ(rig.sink.alerts()[2].find("WIFI TOOL gone: Pwnagotchi \"pwny\", seen for "), 0u) << rig.sink.alerts()[2];
  EXPECT_NE(rig.sink.alerts()[2].find(", strongest rssi -51"), std::string::npos);
  EXPECT_EQ(0, rig.guard_module.toolsNearby());

  // when it comes back, it is new again
  rig.radio.hearPwnagotchi(rig.now, UNIT, "pwny", 4, -63);
  rig.advance(300);
  EXPECT_EQ(rig.sink.alerts().size(), 4u);
}

TEST(GuardTools, AToolsOwnNetworkIsToldWithItsDefaultName) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hearAnnouncement(rig.now, numbered(7), "pwned", 0x0010, ownClock(7), 1, -58);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "WIFI TOOL: network \"pwned\" 02:99:00:00:00:07 ch 1, rssi -58, the default name of ESP8266 Deauther");

  std::string list = rig.run("guard list");
  EXPECT_NE(list.find("1. network \"pwned\" (ESP8266 Deauther), "), std::string::npos) << list;
  std::string status = rig.run("guard");
  EXPECT_NE(status.find("attacks now: 0 | tools nearby: 1 | alerts: 1"), std::string::npos) << status;
}

TEST(GuardTools, SeveralToolsAreFollowedSeparatelyAndTheSameOneOnce) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hearAnnouncement(rig.now, numbered(7), "pwned", 0x0010, ownClock(7));
  rig.advance(300);
  rig.radio.hearAnnouncement(rig.now, numbered(8), "MarauderOTA", 0x0010, ownClock(8));
  rig.advance(300);
  rig.radio.hearPwnagotchi(rig.now, UNIT, "pwny");
  rig.advance(300);
  rig.radio.hearAnnouncement(rig.now, numbered(7), "pwned", 0x0020, ownClock(7));
  rig.advance(300);
  EXPECT_EQ(rig.sink.alerts().size(), 3u);
  EXPECT_EQ(3, rig.guard_module.toolsNearby());

  // more of them than can be followed: the extra ones are told once a place is free
  rig.radio.hearAnnouncement(rig.now, numbered(9), "GhostNet", 0x0010, ownClock(9));
  rig.advance(300);
  rig.radio.hearAnnouncement(rig.now, numbered(10), "BruceNet", 0x0010, ownClock(10));
  rig.advance(300);
  EXPECT_EQ(guard::TOOL_CAPACITY, rig.guard_module.toolsNearby());
  EXPECT_EQ(rig.sink.alerts().size(), 4u);
}

TEST(GuardTools, AnOrdinaryNetworkIsNoTool) {
  Rig rig;
  rig.run("guard on");
  for (int i = 0; i < 100; i++) {
    rig.hearRealNetworks(0, 30);
    rig.advance(500);
  }
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_EQ(0, rig.guard_module.toolsNearby());
}

TEST(GuardTools, AFewFakeNetworksAreFoundByTheirStandingNumber) {
  Rig rig;
  rig.startAndLearn(10);
  for (int i = 0; i < 9; i++) {
    rig.hearRealNetworks(0, 10);
    rig.hearFakes(100, 3, 0x1230);
    rig.advance(500);
  }
  EXPECT_TRUE(rig.sink.alerts().empty());   // a flood would be told by the flood rules by now

  for (int i = 0; i < 6; i++) {
    rig.hearRealNetworks(0, 10);
    rig.hearFakes(100, 3, 0x1230);
    rig.advance(500);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "WIFI ATTACK: fake networks from a tool (frames numbered alike), 3 networks, ch 6, rssi -60, e.g. \"Fake-102\"");
  EXPECT_EQ(1, rig.guard_module.attacksNow());
}

TEST(GuardTools, TwoNetworksWithAStandingNumberAreNotEnough) {
  Rig rig;
  rig.startAndLearn(10);
  for (int i = 0; i < 60; i++) {
    rig.hearRealNetworks(0, 10);
    rig.hearFakes(100, 2, 0x1230);
    rig.advance(500);
  }
  EXPECT_TRUE(rig.sink.alerts().empty());
}

TEST(GuardTools, TheNumberOfAKnownToolIsNamed) {
  Rig rig;
  rig.run("guard on");   // needs no knowledge of the surroundings
  for (int i = 0; i < 15; i++) {
    rig.hearFakes(100, 5, MARAUDER_BEACON_NUMBER, NULL, 3, -48);
    rig.advance(500);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "WIFI ATTACK: fake networks, like ESP32 Marauder, 5 networks, ch 3, rssi -48, e.g. \"Fake-104\"");
}

TEST(GuardTools, TheRickRollListIsFoundAlthoughItIsTooShortForAFlood) {
  Rig rig;
  rig.startAndLearn(10);
  for (int i = 0; i < 15; i++) {
    rig.hearRealNetworks(0, 10);
    rig.hearFakes(100, 8, MARAUDER_BEACON_NUMBER, RICK_ROLL, 1, -50);
    rig.advance(500);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: fake networks, like ESP32 Marauder (\"rick roll\" list), 8 networks, "
                                  "ch 1, rssi -50, e.g. \"08 and hurt you\"");
}

TEST(GuardTools, NamesOfAListAreEnoughWithoutAStandingNumber) {
  Rig rig;
  rig.run("guard on");
  for (int i = 0; i < 15; i++) {
    for (int k = 0; k < 4; k++) {   // sent by something that numbers its frames properly
      uint16_t sequence = (uint16_t)((i * 4 + k) << 4);
      rig.radio.hearAnnouncement(rig.now, numbered(100 + k), RICK_ROLL[k], sequence, ownClock(100 + k));
    }
    rig.advance(500);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0].find("WIFI ATTACK: fake networks, like ESP32 Marauder (\"rick roll\" list), 4 networks"),
            0u)
      << rig.sink.alerts()[0];
}

TEST(GuardTools, OneOrTwoFunnyNamesMayBeSomebodysRealNetworks) {
  Rig rig;
  rig.run("guard on");
  const char* const two_names[2] = { "FBI Surveillance Van 4", "Get Off My LAN" };
  for (int i = 0; i < 120; i++) {
    for (int k = 0; k < 2; k++) {
      uint16_t sequence = (uint16_t)((i * 2 + k) << 4);
      rig.radio.hearAnnouncement(rig.now, numbered(100 + k), two_names[k], sequence, ownClock(100 + k));
    }
    rig.advance(500);
  }
  EXPECT_TRUE(rig.sink.alerts().empty());
}

TEST(GuardTools, FakeNetworksGoOnWhileTwoAreHeardAndEndWithASummary) {
  Rig rig;
  rig.run("guard on");
  for (int i = 0; i < 15; i++) {
    rig.hearFakes(100, 6, MARAUDER_BEACON_NUMBER);
    rig.advance(500);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);

  // four of them stop; the two that are left keep it going, quietly
  for (int i = 0; i < 120; i++) {
    rig.hearFakes(100, 2, MARAUDER_BEACON_NUMBER);
    rig.advance(500);
  }
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  std::string list = rig.run("guard list");
  EXPECT_NE(list.find("1. fake networks, like ESP32 Marauder, "), std::string::npos) << list;
  EXPECT_NE(list.find(", 6 networks, ch 6, strongest rssi -60"), std::string::npos) << list;

  rig.advance(guard::ATTACK_OVER_MILLIS + 20000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1].find("WIFI ATTACK over: fake networks, like ESP32 Marauder, lasted 1m "), 0u)
      << rig.sink.alerts()[1];
  EXPECT_NE(rig.sink.alerts()[1].find(", 6 networks, ch 6, strongest rssi -60"), std::string::npos);
  EXPECT_EQ(0, rig.guard_module.attacksNow());
}

TEST(GuardTools, FakeNetworksThatLastAreRemindedOf) {
  Rig rig;
  rig.run("guard on");
  uint32_t until = rig.now + guard::REMINDER_MILLIS + 20000;
  while (rig.now < until) {
    rig.hearFakes(100, 4, 0x0AA0);
    rig.advance(1000);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1].find("WIFI ATTACK goes on: fake networks from a tool (frames numbered alike), 5m "), 0u)
      << rig.sink.alerts()[1];
}

TEST(GuardTools, AFloodTakesWhatIsKnownOfTheToolAsItsHint) {
  Rig rig;
  rig.run("guard on");
  for (int i = 0; i < 20; i++) {
    rig.hearFakes(100, 12, MARAUDER_BEACON_NUMBER, NULL, 11, -40);
    rig.advance(500);
  }
  // one alert, by the flood rule, which says more; no second one about "fake networks"
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0].find("WIFI ATTACK: network flood, 12 networks from one transmitter, like ESP32 Marauder, "
                                      "ch 11, rssi -40"),
            0u)
      << rig.sink.alerts()[0];
  EXPECT_EQ(1, rig.guard_module.attacksNow());

  rig.advance(guard::ATTACK_OVER_MILLIS + 20000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_NE(rig.sink.alerts()[1].find("12 networks from one transmitter, like ESP32 Marauder, ch 11"), std::string::npos)
      << rig.sink.alerts()[1];
}

TEST(GuardTools, AFloodOfAToolsListSaysWhichList) {
  Rig rig;
  rig.run("guard on");
  const char* names[12];
  for (int k = 0; k < 12; k++) {
    names[k] = RICK_ROLL[k % 8];   // twelve networks, the eight names among them
  }
  for (int i = 0; i < 6; i++) {
    rig.hearFakes(100, 12, MARAUDER_BEACON_NUMBER, names);
    rig.advance(500);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_NE(rig.sink.alerts()[0].find("12 networks from one transmitter, like ESP32 Marauder (\"rick roll\" list), ch 6"),
            std::string::npos)
      << rig.sink.alerts()[0];
}

TEST(GuardTools, AFloodWithNumbersThatRunGetsNoHint) {
  Rig rig;
  rig.run("guard on");
  for (int i = 0; i < 6; i++) {
    rig.hearOneTransmitter(100, 12);
    for (int k = 0; k < 12; k++) {
      guard::Announcement announcement = heardAnnouncement(100 + k, "Fake", (uint16_t)((i * 12 + k) << 4));
      rig.radio.tools.add(announcement, -60, 6, rig.now);
    }
    rig.advance(500);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0].find("like"), std::string::npos) << rig.sink.alerts()[0];
}

TEST(GuardTools, DisconnectsWithMaraudersStandingNumberSayWhatTheyLookLike) {
  Rig rig;
  rig.run("guard on");
  for (int i = 0; i < 12; i++) {
    guard::Disconnect frame = heardDisconnect(HOME, guard::DISCONNECT_DEAUTH, true, 2);
    frame.sequence = MARAUDER_DISCONNECT_NUMBER;
    rig.radio.collector.add(frame, -47, 6);
  }
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 12 frames in 1 s (to all devices), "
                                  "from the network, reason 2, like ESP32 Marauder, rssi -47");
}

TEST(GuardTools, DisconnectsInPairsWithReasonOneLookLikeTheDeauther) {
  Rig rig;
  rig.run("guard on");
  for (int i = 0; i < 6; i++) {
    rig.radio.collector.add(heardDisconnect(HOME, guard::DISCONNECT_DEAUTH, true, 1), -47, 6);
    rig.radio.collector.add(heardDisconnect(HOME, guard::DISCONNECT_DISASSOC, true, 1), -47, 6);
  }
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_NE(rig.sink.alerts()[0].find(", reason 1, like ESP8266 Deauther, rssi -47"), std::string::npos)
      << rig.sink.alerts()[0];
}

TEST(GuardTools, ARouterSendingManyDisconnectsItselfGetsNoToolsName) {
  Rig rig;
  rig.run("guard on");
  for (int i = 0; i < 12; i++) {   // to one device, in its own name, numbers running
    guard::Disconnect frame = heardDisconnect(HOME, guard::DISCONNECT_DEAUTH, false, 7);
    frame.sequence = (uint16_t)(i << 4);
    rig.radio.collector.add(frame, -47, 6);
  }
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0].find("like"), std::string::npos) << rig.sink.alerts()[0];
}

TEST(GuardTools, SwitchingOffForgetsToolsAndFakeNetworksWithoutSummaries) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hearPwnagotchi(rig.now, UNIT, "pwny");
  for (int i = 0; i < 15; i++) {
    rig.hearFakes(100, 5, MARAUDER_BEACON_NUMBER);
    rig.advance(500);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  rig.run("guard off");
  rig.advance(guard::TOOL_GONE_MILLIS + 60000);
  EXPECT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(0, rig.guard_module.toolsNearby());
  EXPECT_EQ(0, rig.guard_module.attacksNow());

  // switched on again, it starts from nothing: one announcement with that number says nothing
  rig.run("guard on");
  rig.hearFakes(100, 5, MARAUDER_BEACON_NUMBER);
  rig.advance(10000);
  EXPECT_EQ(rig.sink.alerts().size(), 2u);
}

TEST(GuardTools, EveryTextAboutToolsFitsOneMessage) {
  char text[cmdch::MAX_MESSAGE_LEN];
  const std::string longest_name(32, 'W');

  for (int tool = guard::TOOL_NONE; tool < guard::TOOL_COUNT; tool++) {
    for (int own = 0; own < 2; own++) {
      guard::ToolNearby nearby;
      memset(&nearby, 0, sizeof(nearby));
      nearby.tool = (uint8_t)tool;
      nearby.own_network = own == 1;
      memset(nearby.address, 0xFF, 6);
      snprintf(nearby.name, sizeof(nearby.name), "%s", longest_name.c_str());
      nearby.strongest_rssi = -128;
      nearby.channel = 13;
      nearby.last_frame_at = 0xFFFFFFFFu;
      guard::describeTool(nearby, text, sizeof(text));
      EXPECT_LE(strlen(text), 154u) << text;
      guard::describeToolStillHere(nearby, 0xFFFFFFFFu, text, sizeof(text));
      EXPECT_LE(strlen(text), 154u) << text;
      guard::describeToolGone(nearby, text, sizeof(text));
      EXPECT_LE(strlen(text), 154u) << text;
    }

    for (int list = guard::LIST_NONE; list < guard::LIST_COUNT; list++) {
      guard::FakeNetworks fakes;
      memset(&fakes, 0, sizeof(fakes));
      fakes.tool = (uint8_t)tool;
      fakes.list = (uint8_t)list;
      fakes.networks = 0xFFFFFFFFu;
      fakes.strongest_rssi = -128;
      fakes.channel = 13;
      fakes.last_frame_at = 0xFFFFFFFFu;
      snprintf(fakes.example, sizeof(fakes.example), "%s", longest_name.c_str());
      guard::describeFakes(fakes, text, sizeof(text));
      EXPECT_LE(strlen(text), 154u) << text;
      guard::describeFakesGoingOn(fakes, 0xFFFFFFFFu, text, sizeof(text));
      EXPECT_LE(strlen(text), 154u) << text;
      guard::describeFakesOver(fakes, text, sizeof(text));
      EXPECT_LE(strlen(text), 154u) << text;

      for (int one = 0; one < 2; one++) {
        guard::NetworkFlood flood;
        memset(&flood, 0, sizeof(flood));
        flood.tool = (uint8_t)tool;
        flood.list = (uint8_t)list;
        flood.networks = 0xFFFFFFFFu;
        flood.clock_networks = 0xFFFFFFFFu;
        flood.one_transmitter = one == 1;
        flood.clock_channel = 13;
        flood.clock_rssi = -128;
        flood.strongest_rssi = -128;
        flood.last_frame_at = 0xFFFFFFFFu;
        flood.recent_new.in_this_half = 0xFFFFFFFFu;
        flood.recent_new.half_started = 0xFFFFFFF0u;
        snprintf(flood.example, sizeof(flood.example), "%s", longest_name.c_str());
        guard::describeFlood(flood, 0xFFFFFFFFu, text, sizeof(text));
        EXPECT_LE(strlen(text), 154u) << text;
        guard::describeFloodGoingOn(flood, 0xFFFFFFFFu, text, sizeof(text));
        EXPECT_LE(strlen(text), 154u) << text;
        guard::describeFloodOver(flood, text, sizeof(text));
        EXPECT_LE(strlen(text), 154u) << text;
      }
    }
  }

  // disconnects: the longest wording of everything, with a tool's name
  guard::Incident incident;
  memset(&incident, 0, sizeof(incident));
  memset(incident.network, 0xFF, 6);
  incident.channel = 13;
  incident.strongest_rssi = -128;
  incident.frames = 0xFFFFFFFFu;
  incident.to_everyone = 0xFFFFFFFFu;
  incident.deauth = 0x7FFFFFFFu;   // both kinds
  incident.from_network = 0xFFFFFFFFu;
  incident.reason = 1;
  incident.repeats = 0xFFFFFFFFu;
  incident.last_frame_at = 0xFFFFFFFFu;
  incident.recent_frames.in_this_half = 0xFFFFFFFFu;
  incident.recent_frames.half_started = 0xFFFFFFF0u;
  guard::describeAttack(incident, false, 0xFFFFFFFFu, text, sizeof(text));
  EXPECT_LE(strlen(text), 154u) << text;
  guard::describeAttackGoingOn(incident, false, 0xFFFFFFFFu, text, sizeof(text));
  EXPECT_LE(strlen(text), 154u) << text;
  guard::describeAttackOver(incident, false, text, sizeof(text));
  EXPECT_LE(strlen(text), 154u) << text;
}

// The firmware gives the guard the radio through a RadioShare (the detector uses the same
// radio): everything the guard asks the radio for has to get through it.
TEST(GuardTools, TheGuardHearsOfToolsThroughTheSharedRadioToo) {
  CaptureSink sink;
  FakeRadio radio;
  det::RadioShare share(radio);
  det::RadioUser guard_user(share, 2, false);
  FakeGuardStore store;
  guard::GuardModule guard_module(guard_user, store);
  cmdch::CommandChannel channel(sink, 154);
  guard_module.begin();
  channel.addModule(&guard_module);
  uint32_t now = 1000;
  channel.loop(now);
  channel.submit("guard on", 8);
  channel.loop(now);

  for (int i = 0; i < 20; i++) {
    radio.hearPwnagotchi(now, UNIT, "pwny");
    for (int k = 0; k < 4; k++) {   // fake networks too few for a flood, with a standing number
      radio.hearAnnouncement(now, numbered(100 + k), RICK_ROLL[k], MARAUDER_BEACON_NUMBER, 5000000000ull);
    }
    for (int step = 0; step < 5; step++) {
      now += 100;
      channel.loop(now);
    }
  }
  std::vector<std::string> alerts = sink.alerts();
  ASSERT_EQ(alerts.size(), 2u);
  EXPECT_EQ(alerts[0], "WIFI TOOL: Pwnagotchi nearby, name \"pwny\", ch 6, rssi -60");
  EXPECT_EQ(alerts[1].find("WIFI ATTACK: fake networks, like ESP32 Marauder (\"rick roll\" list), 4 networks"), 0u)
      << alerts[1];
}
