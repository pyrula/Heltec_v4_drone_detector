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
#include "../../src/unit_link/LinkRadio.h"

#include <deque>
#include <memory>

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
  guard::WatchCollector watch;
  std::vector<guard::ScanEntry> scan_table;
  int crowds_started = 0;
  bool scan_closes = true;            // false: a part of the list is still on its way
  bool surroundings_changed = false;  // told once: this radio began to listen somewhere new
  bool left_24 = false;               // another radio has the 2.4 GHz band
  int guard_switched_on = 0;

  FakeRadio() : network_table(1024), scan_table(48) {
    networks.setTable(network_table.data(), (int)network_table.size());
    watch.setScanTable(scan_table.data(), (int)scan_table.size());
  }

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
      watch.clear();
      guard_switched_on++;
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
  void setWatchList(const guard::WatchList& list) override { watch.setWatchList(list); }
  bool startNetworkScan() override {
    watch.startScan();
    return true;
  }
  bool closeNetworkScan() override { return scan_closes; }
  void finishNetworkScan(guard::ScanList& dest) override { watch.finishScan(dest); }
  bool surroundingsChanged() override {
    bool changed = surroundings_changed;
    surroundings_changed = false;
    return changed;
  }
  void leave24GhzToAnother(bool on) override { left_24 = on; }
  guard::NetworkNames names;   // what the radio side knows of the networks' names and channels
  bool findNetworkName(const uint8_t* address, guard::NetworkName& dest) override {
    return names.find(address, dest);
  }
  // A network announced itself with this name, saying it is on 'own_channel' (0: says nothing).
  void knowName(const Address& network, const char* name, uint8_t own_channel, uint8_t heard_on = 6) {
    guard::Beacon beacon;
    memset(&beacon, 0, sizeof(beacon));
    memcpy(beacon.network, network.bytes, 6);
    snprintf(beacon.name, sizeof(beacon.name), "%s", name);
    beacon.channel = own_channel;
    names.note(beacon, heard_on);
  }
  bool takeWatch(guard::WatchReport& dest) override {
    watch.take(dest);
    return true;
  }

  // A transmitter announces a network once, for the watch of networks. 'clock_offset':
  // its clock minus our time of reception, which is what tells one transmitter from another.
  void hearSighting(uint32_t now, const Address& transmitter, const char* name, uint8_t security,
                    uint64_t clock_offset, uint8_t channel = 6, int8_t rssi = -60) {
    if (!wifi_on || !guard_listening) {
      return;
    }
    guard::Sighting sighting;
    memset(&sighting, 0, sizeof(sighting));
    memcpy(sighting.network, transmitter.bytes, 6);
    snprintf(sighting.name, sizeof(sighting.name), "%s", name);
    sighting.security = security;
    sighting.received_micros = now * 1000;
    sighting.clock = clock_offset + (uint64_t)now * 1000;
    watch.add(sighting, rssi, channel, now);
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
  bool has_watch_list = false;
  int watch_saves = 0;
  guard::WatchList stored_watch_list;

  bool loadWatchList(guard::WatchList& dest) override {
    memset(&dest, 0, sizeof(dest));
    if (!has_watch_list) {
      return false;
    }
    dest = stored_watch_list;
    return true;
  }
  bool saveWatchList(const guard::WatchList& src) override {
    if (!can_save) {
      return false;
    }
    stored_watch_list = src;
    has_watch_list = true;
    watch_saves++;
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
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 1m 05s\ncounting for 1m 05s (clock not set), watching 1m 05s, attacks 0\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 0\nattacks now: 0 | alerts: 0");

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
  EXPECT_EQ(rig.run("guard bogus"), "Usage: guard [on|off|list|scan|stats|log] | guard watch [n] | guard unwatch n | guard learn n | "
                                    "guard autostart on|off");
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
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 1m 08s\ncounting for 1m 08s (clock not set), watching 1m 08s, attacks 0\ndisconnect frames: 9 (0 to all devices), repeats: 0\nnetworks heard: 0\nattacks now: 0 | alerts: 0");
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
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 2s\ncounting for 2s (clock not set), watching 2s, attacks 1\ndisconnect frames: 14 (0 to all devices), repeats: 0\nnetworks heard: 0 (learning)\nattacks now: 1 | alerts: 1");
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

// A router that throws a device off again and again (measured on 2026-12-14: a burst of
// disconnect frames every 50 s for 76 minutes) is one attack, not 92 of them.
TEST(Guard, BurstsWithPausesAreOneAttack) {
  Rig rig;
  rig.run("guard on");
  rig.advance(guard::NETWORK_LEARNING_MILLIS);
  const int bursts = 92;
  for (int burst = 0; burst < bursts; burst++) {
    rig.radio.hear(HOME, 15, false, 12, -80, 6);
    rig.advance(50000);
  }
  std::vector<std::string> alerts = rig.sink.alerts();
  ASSERT_GE(alerts.size(), 2u);
  EXPECT_EQ(alerts[0].rfind("WIFI ATTACK: deauth flood on 02:47:55:41:52:44", 0), 0u) << alerts[0];
  for (size_t i = 1; i < alerts.size(); i++) {   // the rest are reminders, every 5 minutes at most
    EXPECT_EQ(alerts[i].rfind("WIFI ATTACK goes on: ", 0), 0u) << alerts[i];
  }
  EXPECT_LE(alerts.size(), 1u + 76 / 5 + 1);
  EXPECT_NE(alerts.back().find(" bursts"), std::string::npos) << alerts.back();
  EXPECT_EQ(rig.run("guard list").rfind("No attacks now", 0), 0u);   // between two bursts: quiet

  // the summary waits for a long silence, and counts the bursts
  size_t before = alerts.size();
  rig.advance(guard::ATTACK_MERGE_MILLIS - 60000);
  EXPECT_EQ(rig.sink.alerts().size(), before);
  rig.advance(60000);
  ASSERT_EQ(rig.sink.alerts().size(), before + 1);
  std::string summary = rig.sink.alerts().back();
  EXPECT_EQ(summary.rfind("WIFI ATTACK over: deauth flood on 02:47:55:41:52:44 ch 6, lasted 1h 15m in 92 bursts, ", 0), 0u)
      << summary;
  EXPECT_LE(summary.size(), 150u);
}

// An attack that goes on without a pause looks as before: no bursts in its texts.
// On the bench on 2026-12-15 the summary with the network's name had no room left for the
// bursts: they go into the duration and stay, the clues go first.
TEST(Guard, BurstsAreKeptWhenTheSummaryIsLong) {
  Rig rig;
  rig.radio.knowName(HOME, "TEST-GUARD-NET", 6);
  rig.run("guard on");
  for (int burst = 0; burst < 4; burst++) {
    for (int second = 0; second < 3; second++) {
      rig.radio.hear(HOME, 25, false, 12, -36, 6);
      rig.advance(1000);
    }
    rig.advance(43000);
  }
  rig.advance(guard::ATTACK_MERGE_MILLIS);
  std::vector<std::string> alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 2u);
  EXPECT_NE(alerts[1].find("\"TEST-GUARD-NET\" 02:47:55:41:52:44 ch 6, lasted 2m "), std::string::npos) << alerts[1];
  EXPECT_NE(alerts[1].find("s in 4 bursts, 300 frames"), std::string::npos) << alerts[1];
  EXPECT_LE(alerts[1].size(), 150u) << alerts[1];
}

TEST(Guard, AnAttackWithoutPausesHasNoBursts) {
  Rig rig;
  rig.run("guard on");
  for (int second = 0; second < 40; second++) {
    rig.radio.hear(HOME, 5);
    rig.advance(1000);
  }
  rig.advance(guard::ATTACK_MERGE_MILLIS + 1000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1].find("bursts"), std::string::npos) << rig.sink.alerts()[1];
}

// The alert names the network and gives the channel it announces, not the one next to it
// on which its frames happened to be heard loudest.
TEST(Guard, AnAlertNamesTheNetworkAndItsOwnChannel) {
  Rig rig;
  rig.radio.knowName(HOME, "Kowalski Home", 6);
  rig.run("guard on");
  rig.radio.hear(HOME, 12, false, 12, -60, 7);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "WIFI ATTACK: deauth flood on \"Kowalski Home\" 02:47:55:41:52:44 ch 6, 12 frames in 1 s, "
            "from the network, reason 7, rssi -60");
  EXPECT_NE(rig.run("guard list").find("\"Kowalski Home\" 02:47:55:41:52:44 ch 6"), std::string::npos);
}

TEST(Guard, AnUnknownOrHiddenNetworkIsGivenByItsAddress) {
  Rig rig;
  rig.radio.knowName(OFFICE, "", 0, 11);   // hidden name; heard on channel 11
  rig.run("guard on");
  rig.radio.hear(HOME, 12, false, 12, -50, 1);
  rig.radio.hear(OFFICE, 12, false, 12, -50, 10);
  rig.advance(300);
  std::vector<std::string> alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 2u);
  EXPECT_NE(alerts[0].find("on 02:47:55:41:52:44 ch 1,"), std::string::npos) << alerts[0];
  EXPECT_NE(alerts[1].find("on 02:47:55:41:52:45 ch 11,"), std::string::npos) << alerts[1];
}

TEST(Guard, ANameThatComesLaterIsUsedInTheNextAlerts) {
  Rig rig;
  rig.run("guard on");
  rig.radio.hear(HOME, 12);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0].find("Late"), std::string::npos);
  rig.radio.knowName(HOME, "Late Name", 6);   // told a moment later (by the other board)
  for (int second = 0; second < 310; second++) {
    rig.radio.hear(HOME, 5);
    rig.advance(1000);
  }
  ASSERT_GE(rig.sink.alerts().size(), 2u);
  EXPECT_NE(rig.sink.alerts()[1].find("\"Late Name\" 02:47:55:41:52:44"), std::string::npos) << rig.sink.alerts()[1];
}

TEST(Guard, ALongNameIsShortenedAndTheAlertStaysInOnePiece) {
  Rig rig;
  rig.radio.knowName(HOME, "ABCDEFGHIJKLMNOPQRSTUVWXYZ012345", 13);
  // (the bursts of a long summary are kept: see BurstsAreKeptWhenTheSummaryIsLong)
  rig.run("guard on");
  rig.radio.hear(HOME, 30, true, 10, -100, 13);   // disassociations to all devices: the longest wording
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  std::string alert = rig.sink.alerts()[0];
  EXPECT_LE(alert.size(), 150u) << alert;
  EXPECT_NE(alert.find("\"ABCDEFGHIJKLMNOPQRSTUVWX..\" 02:47:55:41:52:44 ch 13"), std::string::npos) << alert;
}

TEST(Guard, TheEndOfAnAttackIsReportedWithASummary) {
  Rig rig;
  rig.run("guard on");
  for (int second = 0; second < 80; second++) {
    rig.radio.hear(HOME, 5, false, 12, (int8_t)(second == 40 ? -39 : -60));
    rig.advance(1000);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);

  rig.advance(guard::ATTACK_OVER_MILLIS + 1000);
  EXPECT_EQ(rig.run("guard list"), "No attacks now");   // quiet now ...
  rig.advance(guard::ATTACK_MERGE_MILLIS - guard::ATTACK_OVER_MILLIS - 2500);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);   // ... but no summary yet: another burst may follow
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
  rig.advance(guard::ATTACK_MERGE_MILLIS);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_NE(rig.sink.alerts()[1].find("30 frames"), std::string::npos);
  EXPECT_EQ(rig.sink.alerts()[1].find("bursts"), std::string::npos);   // a gap below the limit is no pause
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
  rig.advance(guard::ATTACK_MERGE_MILLIS + 1000);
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
  rig.advance(guard::ATTACK_MERGE_MILLIS + 1000);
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

TEST(GuardNetworks, TheChannelANetworkAnnouncesIsRead) {
  Bytes elements = nameElement("Cafe");
  Bytes rates = { 0x01, 0x02, 0x82, 0x84 };
  elements.insert(elements.end(), rates.begin(), rates.end());
  Bytes channel = { 0x03, 0x01, 0x0B };   // channel 11
  elements.insert(elements.end(), channel.begin(), channel.end());
  guard::Beacon beacon;
  Bytes frame = beaconFrame(HOME, elements);
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_STREQ(beacon.name, "Cafe");
  EXPECT_EQ(beacon.channel, 11);

  // in the 5 GHz band only the high-throughput element says it: its first byte
  Bytes five = nameElement("Cafe 5G");
  Bytes ht = { 61, 22, 149 };
  ht.insert(ht.end(), 21, 0x00);
  five.insert(five.end(), ht.begin(), ht.end());
  frame = beaconFrame(HOME, five);
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_EQ(beacon.channel, 149);

  frame = beaconFrame(HOME, nameElement("Silent"));
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_EQ(beacon.channel, 0);   // not said

  Bytes cut = nameElement("Cut");
  cut.push_back(0x03);
  cut.push_back(0x05);   // claims 5 bytes, has none
  frame = beaconFrame(HOME, cut);
  ASSERT_TRUE(guard::readBeacon(frame.data(), frame.size(), beacon));
  EXPECT_STREQ(beacon.name, "Cut");
  EXPECT_EQ(beacon.channel, 0);
}

TEST(GuardNetworks, NamesAreKeptAndAFloodDoesNotPushThemOut) {
  std::unique_ptr<guard::NetworkNames> names(new guard::NetworkNames());
  guard::Beacon beacon;
  memset(&beacon, 0, sizeof(beacon));
  memcpy(beacon.network, HOME.bytes, 6);
  snprintf(beacon.name, sizeof(beacon.name), "Home");
  beacon.channel = 6;
  names->note(beacon, 7);
  names->note(beacon, 7);   // heard more than once
  guard::NetworkName known;
  ASSERT_TRUE(names->find(HOME.bytes, known));
  EXPECT_STREQ(known.name, "Home");
  EXPECT_EQ(known.channel, 6);
  EXPECT_FALSE(names->find(OFFICE.bytes, known));

  beacon.name[0] = 0;   // hidden now: the name it gave stays
  beacon.channel = 0;   // and says no channel: the one it is heard on
  names->note(beacon, 1);
  ASSERT_TRUE(names->find(HOME.bytes, known));
  EXPECT_STREQ(known.name, "Home");
  EXPECT_EQ(known.channel, 1);

  for (int n = 0; n < 20000; n++) {   // a flood of ever-new addresses, each heard once
    guard::Beacon fake;
    memset(&fake, 0, sizeof(fake));
    memcpy(fake.network, numbered(1000 + n).bytes, 6);
    snprintf(fake.name, sizeof(fake.name), "Fake-%d", n);
    names->note(fake, 6);
  }
  ASSERT_TRUE(names->find(HOME.bytes, known));
  EXPECT_STREQ(known.name, "Home");

  guard::NetworkName told;   // what another radio told
  memset(&told, 0, sizeof(told));
  memcpy(told.address, OFFICE.bytes, 6);
  snprintf(told.name, sizeof(told.name), "Office");
  told.channel = 36;
  names->put(told);
  ASSERT_TRUE(names->find(OFFICE.bytes, known));
  EXPECT_STREQ(known.name, "Office");
  EXPECT_EQ(known.channel, 36);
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
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 4s\ncounting for 4s (clock not set), watching 4s, attacks 0\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 90 (learning)\nattacks now: 0 | alerts: 0");

  rig.advanceHearing(120000, 0, 90);
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 2m 04s\ncounting for 2m 04s (clock not set), watching 2m 04s, attacks 0\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 90\nattacks now: 0 | alerts: 0");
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
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 33s\ncounting for 33s (clock not set), watching 33s, attacks 1\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 55\nattacks now: 1 | alerts: 1");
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
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 1m 00s\ncounting for 2m 31s (clock not set), watching 1m 31s, attacks 1\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 90\nattacks now: 0 | alerts: 1");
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
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 31s\ncounting for 31s (clock not set), watching 31s, attacks 1\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 42, most sharing a clock: 12\nattacks now: 1 | alerts: 1");
  EXPECT_EQ(rig.run("guard list"), "1. network flood, 0s, 12 networks from one transmitter, ch 11, strongest rssi -43");
}

TEST(GuardOneClock, NineNetworksWithOneClockCanBeARouterWithManyNames) {
  Rig rig;
  rig.startAndLearn(30);
  rig.advanceHearingOneTransmitter(120000, 100, 9, 30);
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 2m 31s\ncounting for 2m 31s (clock not set), watching 2m 31s, attacks 0\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 39, most sharing a clock: 9\nattacks now: 0 | alerts: 0");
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
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 40s\ncounting for 1m 11s (clock not set), watching 1m 11s, attacks 1\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 72\nattacks now: 0 | alerts: 1");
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
  EXPECT_EQ(rig.run("guard"), "guard ON, autostart off, running 33s\ncounting for 33s (clock not set), watching 33s, attacks 1\ndisconnect frames: 0 (0 to all devices), repeats: 0\nnetworks heard: 31\nattacks now: 1 | alerts: 1");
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


/* ---------------------------------- watched networks ---------------------------------- */

namespace {

const Address REPEATER = { { 0x02, 0x47, 0x55, 0x41, 0x52, 0x46 } };
const Address STRANGER = { { 0x02, 0xBA, 0xD0, 0x00, 0x00, 0x01 } };
const uint64_t HOME_CLOCK = 7000000000ull;       // the clock of the router of "Home", minus our time
const uint64_t REPEATER_CLOCK = 1234567890ull;
const uint64_t OTHER_CLOCK = 42000000ull;        // somebody else's clock

// The element that says how a WPA2/WPA3 network lets devices in: 'ways' are the kinds of
// key management it lists (2: a password, 8: WPA3's SAE, 18: "enhanced open", ...).
Bytes rsnElement(const std::vector<uint8_t>& ways) {
  Bytes content = { 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04 };
  content.push_back((uint8_t)ways.size());
  content.push_back(0x00);
  for (uint8_t way : ways) {
    content.push_back(0x00);
    content.push_back(0x0F);
    content.push_back(0xAC);
    content.push_back(way);
  }
  content.push_back(0x00);   // capabilities
  content.push_back(0x00);
  Bytes all = { 48, (uint8_t)content.size() };
  all.insert(all.end(), content.begin(), content.end());
  return all;
}

Bytes wpaElement() {
  return Bytes{ 221, 22, 0x00, 0x50, 0xF2, 0x01, 0x01, 0x00, 0x00, 0x50, 0xF2, 0x02, 0x01, 0x00,
                0x00, 0x50, 0xF2, 0x02, 0x01, 0x00, 0x00, 0x50, 0xF2, 0x02 };
}

// A beacon of "Net" with the given elements after its name; 'encrypted': its capabilities say so.
Bytes securityFrame(const Bytes& elements, bool encrypted) {
  Bytes frame = beaconFrame(HOME, joined(nameElement("Net"), elements));
  if (encrypted) {
    frame[34] |= 0x10;
  }
  return frame;
}

uint8_t securityOf(const Bytes& frame) {
  Bytes exact(frame);   // its own block: reading beyond it is caught
  return guard::readSecurity(exact.data(), exact.size());
}

guard::Sighting sighting(const Address& transmitter, const char* name, uint8_t security, uint64_t clock_offset,
                         uint32_t now) {
  guard::Sighting heard;
  memset(&heard, 0, sizeof(heard));
  memcpy(heard.network, transmitter.bytes, 6);
  snprintf(heard.name, sizeof(heard.name), "%s", name);
  heard.security = security;
  heard.received_micros = now * 1000;
  heard.clock = clock_offset + (uint64_t)now * 1000;
  return heard;
}

// "Home": a router and a repeater, WPA2.
guard::WatchList homeList() {
  guard::WatchList list;
  memset(&list, 0, sizeof(list));
  list.count = 1;
  snprintf(list.networks[0].name, sizeof(list.networks[0].name), "Home");
  list.networks[0].security = guard::SECURITY_WPA2;
  list.networks[0].transmitter_count = 2;
  memcpy(list.networks[0].transmitters[0], HOME.bytes, 6);
  memcpy(list.networks[0].transmitters[1], REPEATER.bytes, 6);
  return list;
}

// A rig in which "Home" is on the air (router and repeater) and can be scanned and watched.
struct WatchRig : Rig {
  WatchRig() { run("guard on"); }

  // the real network announces itself once
  void hearHome(uint8_t router_security = guard::SECURITY_WPA2) {
    radio.hearSighting(now, HOME, "Home", router_security, HOME_CLOCK, 6, -48);
    radio.hearSighting(now, REPEATER, "Home", guard::SECURITY_WPA2, REPEATER_CLOCK, 11, -70);
  }

  // lets time pass with the real network on the air, announcing itself twice a second
  void advanceWithHome(uint32_t millis) {
    while (millis > 0) {
      uint32_t step = millis < 500 ? millis : 500;
      hearHome();
      advance(step);
      millis -= step;
    }
  }

  // everything said since message number 'from' that is not an alert, one text
  std::string saidSince(size_t from) {
    std::string all;
    for (size_t i = from; i < sink.messages.size(); i++) {
      if (!sink.messages[i].is_alert) {
        all += (all.empty() ? "" : "\n") + sink.messages[i].text;
      }
    }
    return all;
  }

  // "guard scan", the ten seconds, and the list that follows
  std::string scan() {
    run("guard scan");
    size_t before = sink.messages.size();
    advanceWithHome(guard::SCAN_MILLIS + 500);
    return saidSince(before);
  }

  void watchHome() {
    scan();
    run("guard watch 1");
  }
};

}  // namespace

TEST(GuardSecurity, ReadsHowANetworkIsProtected) {
  EXPECT_EQ(guard::SECURITY_OPEN, securityOf(securityFrame(Bytes(), false)));
  EXPECT_EQ(guard::SECURITY_WEP, securityOf(securityFrame(Bytes(), true)));
  EXPECT_EQ(guard::SECURITY_WPA, securityOf(securityFrame(wpaElement(), true)));
  EXPECT_EQ(guard::SECURITY_WPA2, securityOf(securityFrame(rsnElement({ 2 }), true)));
  EXPECT_EQ(guard::SECURITY_WPA2, securityOf(securityFrame(joined(wpaElement(), rsnElement({ 2 })), true)));
  EXPECT_EQ(guard::SECURITY_WPA2, securityOf(securityFrame(rsnElement({ 1 }), true)));   // a login per user
  EXPECT_EQ(guard::SECURITY_WPA3, securityOf(securityFrame(rsnElement({ 8 }), true)));
  EXPECT_EQ(guard::SECURITY_WPA3, securityOf(securityFrame(rsnElement({ 8, 9 }), true)));

  EXPECT_STREQ("open", guard::securityName(guard::SECURITY_OPEN));
  EXPECT_STREQ("WEP", guard::securityName(guard::SECURITY_WEP));
  EXPECT_STREQ("WPA", guard::securityName(guard::SECURITY_WPA));
  EXPECT_STREQ("WPA2", guard::securityName(guard::SECURITY_WPA2));
  EXPECT_STREQ("WPA3", guard::securityName(guard::SECURITY_WPA3));
  EXPECT_STREQ("?", guard::securityName(200));
}

TEST(GuardSecurity, ANetworkIsAsStrongAsItsWeakestWayIn) {
  EXPECT_EQ(guard::SECURITY_WPA2, securityOf(securityFrame(rsnElement({ 2, 8 }), true)));   // WPA2 and WPA3 mixed
  EXPECT_EQ(guard::SECURITY_WPA2, securityOf(securityFrame(rsnElement({ 8, 200 }), true)));   // a way in nobody knows
  EXPECT_EQ(guard::SECURITY_OPEN, securityOf(securityFrame(rsnElement({ 18 }), true)));   // encrypted, but open to all
  // a maker's own key management
  Bytes own_way = rsnElement({ 8 });
  own_way[own_way.size() - 4] = 0x50;   // the last byte of its three-byte prefix
  EXPECT_EQ(guard::SECURITY_WPA2, securityOf(securityFrame(own_way, true)));
}

TEST(GuardSecurity, DamagedFramesAreReadAsFarAsTheyGo) {
  // an RSN element that ends early: it is there, so the network is not open; how strong, nobody can tell
  Bytes rsn = rsnElement({ 8 });
  for (uint8_t content_len = 0; content_len < rsn[1]; content_len++) {
    Bytes cut(rsn.begin(), rsn.begin() + 2 + content_len);
    cut[1] = content_len;
    // (from 18 bytes on the ways in are all there; only what follows them is missing)
    uint8_t expected = content_len < 18 ? guard::SECURITY_WPA2 : guard::SECURITY_WPA3;
    EXPECT_EQ(expected, securityOf(securityFrame(cut, true))) << (int)content_len;
  }
  // an element that claims more than the frame holds: what came before it counts
  Bytes lying = { 48, 60, 0x01, 0x00 };
  EXPECT_EQ(guard::SECURITY_WEP, securityOf(securityFrame(lying, true)));
  EXPECT_EQ(guard::SECURITY_OPEN, securityOf(securityFrame(lying, false)));

  // a frame too short, and one that is no management frame
  Bytes frame = securityFrame(rsnElement({ 2 }), true);
  for (size_t len = 0; len < 36; len++) {
    Bytes cut(frame.begin(), frame.begin() + (long)len);
    EXPECT_EQ(guard::SECURITY_OPEN, guard::readSecurity(cut.data(), cut.size())) << len;
  }
  frame[0] = 0x08;   // a data frame
  EXPECT_EQ(guard::SECURITY_OPEN, securityOf(frame));

  // absurd counts inside the element
  Bytes many = { 48, 10, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04, 0xFF, 0xFF, 0x00, 0x00 };
  EXPECT_EQ(guard::SECURITY_WPA2, securityOf(securityFrame(many, true)));
}

TEST(WatchList, IsStoredAndReadBack) {
  guard::WatchList list = homeList();
  list.count = 2;
  snprintf(list.networks[1].name, sizeof(list.networks[1].name), "%s", std::string(32, 'x').c_str());
  list.networks[1].security = guard::SECURITY_OPEN;
  list.networks[1].transmitter_count = guard::WATCH_TRANSMITTERS;
  for (int t = 0; t < guard::WATCH_TRANSMITTERS; t++) {
    memcpy(list.networks[1].transmitters[t], numbered(t).bytes, 6);
  }

  uint8_t blob[guard::WATCH_BLOB_SIZE];
  guard::encodeWatchList(list, blob);
  guard::WatchList back;
  ASSERT_TRUE(guard::decodeWatchList(blob, sizeof(blob), back));
  EXPECT_EQ(2, back.count);
  EXPECT_STREQ("Home", back.networks[0].name);
  EXPECT_EQ(guard::SECURITY_WPA2, back.networks[0].security);
  EXPECT_EQ(2, back.networks[0].transmitter_count);
  EXPECT_EQ(0, memcmp(back.networks[0].transmitters[1], REPEATER.bytes, 6));
  EXPECT_EQ(std::string(32, 'x'), back.networks[1].name);
  EXPECT_EQ(guard::WATCH_TRANSMITTERS, back.networks[1].transmitter_count);
  EXPECT_EQ(0, memcmp(back.networks[1].transmitters[7], numbered(7).bytes, 6));

  // an empty list is a list too
  guard::WatchList empty;
  memset(&empty, 0, sizeof(empty));
  guard::encodeWatchList(empty, blob);
  ASSERT_TRUE(guard::decodeWatchList(blob, sizeof(blob), back));
  EXPECT_EQ(0, back.count);
}

TEST(WatchList, WhatIsNotAListIsRefused) {
  uint8_t good[guard::WATCH_BLOB_SIZE];
  guard::encodeWatchList(homeList(), good);
  guard::WatchList back;

  EXPECT_FALSE(guard::decodeWatchList(good, sizeof(good) - 1, back));
  struct Damage {
    size_t at;
    uint8_t value;
  };
  const size_t entry = 4;
  const Damage damages[] = {
    { 0, 'X' },                                  // not this kind of record
    { 2, 9 },                                    // a version this code does not know
    { 3, guard::WATCH_CAPACITY + 1 },            // more networks than there is room for
    { entry, 0 },                                // a network without a name
    { entry + 1, 0x07 },                         // a name with a character that cannot be shown
    { entry + guard::NETWORK_NAME_SIZE, 5 },     // a protection that does not exist
    { entry + guard::NETWORK_NAME_SIZE + 1, 0 }, // no transmitter
    { entry + guard::NETWORK_NAME_SIZE + 1, guard::WATCH_TRANSMITTERS + 1 },
  };
  for (const Damage& damage : damages) {
    uint8_t blob[guard::WATCH_BLOB_SIZE];
    memcpy(blob, good, sizeof(blob));
    blob[damage.at] = damage.value;
    memset(&back, 0xEE, sizeof(back));
    EXPECT_FALSE(guard::decodeWatchList(blob, sizeof(blob), back)) << damage.at;
    EXPECT_EQ(0, back.count) << damage.at;
  }
  // a name that fills its place without an end
  uint8_t blob[guard::WATCH_BLOB_SIZE];
  memcpy(blob, good, sizeof(blob));
  memset(&blob[entry], 'n', guard::NETWORK_NAME_SIZE);
  EXPECT_FALSE(guard::decodeWatchList(blob, sizeof(blob), back));
}

TEST(WatchCollector, AScanHandsOverTheNetworksLoudestFirst) {
  std::vector<guard::ScanEntry> table(48);
  guard::WatchCollector collector;
  collector.setScanTable(table.data(), (int)table.size());
  guard::ScanList list;

  // nothing is noted before a scan is started
  collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, HOME_CLOCK, 1000), -48, 6, 1000);
  collector.finishScan(list);
  EXPECT_EQ(0, list.count);

  collector.startScan();
  collector.add(sighting(numbered(1), "Cafe", guard::SECURITY_OPEN, 1, 1000), -80, 1, 1000);
  collector.add(sighting(REPEATER, "Home", guard::SECURITY_WPA2, REPEATER_CLOCK, 1000), -70, 11, 1000);
  collector.add(sighting(HOME, "Home", guard::SECURITY_WPA3, HOME_CLOCK, 1000), -60, 5, 1000);   // heard next to its channel
  collector.add(sighting(HOME, "Home", guard::SECURITY_WPA3, HOME_CLOCK, 1100), -48, 6, 1100);
  collector.add(sighting(HOME, "Home", guard::SECURITY_WPA3, HOME_CLOCK, 1200), -55, 7, 1200);
  collector.add(sighting(numbered(2), "", guard::SECURITY_WPA2, 2, 1000), -30, 3, 1000);   // hides its name
  collector.finishScan(list);

  ASSERT_EQ(2, list.count);
  EXPECT_STREQ("Home", list.networks[0].name);
  EXPECT_EQ(-48, list.networks[0].rssi);
  EXPECT_EQ(6, list.networks[0].channel);
  EXPECT_EQ(guard::SECURITY_WPA2, list.networks[0].security);   // the weakest of its transmitters
  ASSERT_EQ(2, list.networks[0].transmitter_count);
  EXPECT_EQ(0, memcmp(list.networks[0].transmitters[0], HOME.bytes, 6));       // the loudest first
  EXPECT_EQ(0, memcmp(list.networks[0].transmitters[1], REPEATER.bytes, 6));
  EXPECT_STREQ("Cafe", list.networks[1].name);
  EXPECT_EQ(guard::SECURITY_OPEN, list.networks[1].security);
  EXPECT_EQ(1, list.networks[1].transmitter_count);

  // the scan is over: nothing more is noted, and a new one starts from nothing
  collector.add(sighting(numbered(3), "Late", guard::SECURITY_OPEN, 3, 2000), -40, 1, 2000);
  collector.startScan();
  collector.finishScan(list);
  EXPECT_EQ(0, list.count);
}

TEST(WatchCollector, AScanKeepsTheStrongestWhenThereIsMoreThanItHolds) {
  std::vector<guard::ScanEntry> table(48);
  guard::WatchCollector collector;
  collector.setScanTable(table.data(), (int)table.size());
  collector.startScan();
  for (int n = 0; n < 40; n++) {   // forty networks of one transmitter each, the later the louder
    char name[16];
    snprintf(name, sizeof(name), "Net-%02d", n);
    collector.add(sighting(numbered(n), name, guard::SECURITY_WPA2, (uint64_t)n, 1000), (int8_t)(-90 + n), 1, 1000);
  }
  for (int t = 0; t < 12; t++) {   // and one with twelve transmitters; the table is full after eight of them
    collector.add(sighting(numbered(100 + t), "Mesh", guard::SECURITY_WPA2, (uint64_t)t, 1000), (int8_t)(-40 + t), 6, 1000);
  }
  guard::ScanList list;
  collector.finishScan(list);

  ASSERT_EQ(guard::SCAN_NETWORKS, list.count);
  EXPECT_STREQ("Mesh", list.networks[0].name);
  EXPECT_EQ(8, list.networks[0].transmitter_count);
  EXPECT_EQ(0, memcmp(list.networks[0].transmitters[0], numbered(107).bytes, 6));
  EXPECT_STREQ("Net-39", list.networks[1].name);
  EXPECT_STREQ("Net-25", list.networks[15].name);

  // a network with more transmitters than are remembered says how many it has
  collector.startScan();
  for (int t = 0; t < 12; t++) {
    collector.add(sighting(numbered(100 + t), "Mesh", guard::SECURITY_WPA2, (uint64_t)t, 1000), (int8_t)(-40 + t), 6, 1000);
  }
  collector.finishScan(list);
  ASSERT_EQ(1, list.count);
  EXPECT_EQ(12, list.networks[0].transmitter_count);
  EXPECT_EQ(0, memcmp(list.networks[0].transmitters[7], numbered(104).bytes, 6));   // the eight loudest are kept
}

TEST(WatchCollector, WithoutATableAScanFindsNothing) {
  guard::WatchCollector collector;
  collector.startScan();
  collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, HOME_CLOCK, 1000), -48, 6, 1000);
  guard::ScanList list;
  collector.finishScan(list);
  EXPECT_EQ(0, list.count);
}

TEST(WatchCollector, AWatchedNameFromAnUnknownTransmitterIsNoticed) {
  guard::WatchCollector collector;
  collector.setWatchList(homeList());
  guard::WatchReport report;

  collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, HOME_CLOCK, 1000), -48, 6, 1000);
  collector.add(sighting(REPEATER, "Home", guard::SECURITY_WPA2, REPEATER_CLOCK, 1000), -70, 11, 1000);
  collector.add(sighting(STRANGER, "Homer", guard::SECURITY_OPEN, OTHER_CLOCK, 1000), -40, 6, 1000);   // another name
  collector.add(sighting(STRANGER, "home", guard::SECURITY_OPEN, OTHER_CLOCK, 1000), -40, 6, 1000);
  collector.add(sighting(STRANGER, "", guard::SECURITY_OPEN, OTHER_CLOCK, 1000), -40, 6, 1000);
  collector.take(report);
  EXPECT_EQ(0, report.stranger[0].heard);
  EXPECT_EQ(0, report.weaker[0].heard);
  EXPECT_EQ(0, report.copied[0].heard);

  collector.add(sighting(STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, 2000), -45, 5, 2000);
  collector.add(sighting(STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, 2100), -38, 6, 2100);
  collector.take(report);
  EXPECT_EQ(2, report.stranger[0].heard);
  EXPECT_EQ(0, memcmp(report.stranger[0].address, STRANGER.bytes, 6));
  EXPECT_EQ(guard::SECURITY_OPEN, report.stranger[0].security);
  EXPECT_EQ(-38, report.stranger[0].rssi);
  EXPECT_EQ(6, report.stranger[0].channel);

  collector.take(report);   // handed over once
  EXPECT_EQ(0, report.stranger[0].heard);
}

TEST(WatchCollector, AKnownTransmitterWithWeakerProtectionIsNoticed) {
  guard::WatchCollector collector;
  collector.setWatchList(homeList());
  guard::WatchReport report;

  collector.add(sighting(HOME, "Home", guard::SECURITY_WPA3, HOME_CLOCK, 1000), -48, 6, 1000);   // stronger: fine
  collector.take(report);
  EXPECT_EQ(0, report.weaker[0].heard);

  collector.add(sighting(HOME, "Home", guard::SECURITY_OPEN, HOME_CLOCK, 2000), -48, 6, 2000);
  collector.take(report);
  EXPECT_EQ(1, report.weaker[0].heard);
  EXPECT_EQ(0, memcmp(report.weaker[0].address, HOME.bytes, 6));
  EXPECT_EQ(guard::SECURITY_OPEN, report.weaker[0].security);
  EXPECT_EQ(0, report.stranger[0].heard);
}

TEST(WatchCollector, ARouterThatRestartsHasANewClockOnce) {
  guard::WatchCollector collector;
  collector.setWatchList(homeList());
  guard::WatchReport report;
  uint32_t now = 1000;
  for (int i = 0; i < 50; i++, now += 500) {
    collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, HOME_CLOCK, now), -48, 6, now);
  }
  for (int i = 0; i < 200; i++, now += 500) {   // it restarted: its clock began anew
    collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, 3000000, now), -48, 6, now);
  }
  collector.take(report);
  EXPECT_EQ(0, report.copied[0].heard);
  EXPECT_EQ(1, report.restarted[0].heard);   // told as a restart, once
  EXPECT_EQ(0, memcmp(report.restarted[0].address, HOME.bytes, 6));
}

// Found on the air (2026-12-16, 4:09): a router that came up with several new clocks within
// seconds - it restarted its radio more than once - was taken for a copy of itself.
TEST(WatchCollector, ARouterThatComesUpWithSeveralNewClocksIsNoCopy) {
  guard::WatchCollector collector;
  collector.setWatchList(homeList());
  guard::WatchReport report;
  uint32_t now = 1000;
  for (int i = 0; i < 50; i++, now += 500) {
    collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, HOME_CLOCK, now), -48, 6, now);
  }
  for (int restart = 0; restart < 5; restart++) {   // five new clocks, a few seconds apart, each from zero
    uint64_t offset = 1000000ull * (uint64_t)(restart + 1) - (uint64_t)now * 1000;   // the clock reads ~1 s now
    for (int i = 0; i < 8; i++, now += 500) {
      collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, offset, now), -48, 6, now);
    }
  }
  collector.take(report);
  EXPECT_EQ(0, report.copied[0].heard);
  EXPECT_GE(report.restarted[0].heard, 1);
}

TEST(WatchCollector, ATransmitterHeardWithTwoClocksInTurnsIsACopy) {
  guard::WatchCollector collector;
  collector.setWatchList(homeList());
  guard::WatchReport report;
  uint32_t now = 1000;
  for (int i = 0; i < 20; i++, now += 500) {
    collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, HOME_CLOCK, now), -48, 6, now);
  }
  // a copy of its address appears next to it: the two take turns
  int heard_as_copy = 0;
  for (int i = 0; i < 6; i++, now += 500) {
    collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, OTHER_CLOCK, now), -35, 6, now);
    collector.take(report);
    heard_as_copy += report.copied[0].heard;
    collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, HOME_CLOCK, now + 100), -48, 6, now + 100);
    collector.take(report);
    heard_as_copy += report.copied[0].heard;
  }
  EXPECT_EQ(9, heard_as_copy);   // from the third return to a clock heard before on
  EXPECT_EQ(0, memcmp(report.copied[0].address, HOME.bytes, 6));
  EXPECT_EQ(0, report.stranger[0].heard);

  // the copy goes away: half a minute later that is over, and a restart of the router still is one change
  for (int i = 0; i < 100; i++, now += 500) {
    collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, HOME_CLOCK, now), -48, 6, now);
  }
  collector.take(report);
  for (int i = 0; i < 100; i++, now += 500) {
    collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, 3000000, now), -48, 6, now);
  }
  collector.take(report);
  EXPECT_EQ(0, report.copied[0].heard);
}

TEST(WatchCollector, AClockThatRunsALittleFastOrIsLostForAWhileIsNoCopy) {
  guard::WatchCollector collector;
  collector.setWatchList(homeList());
  guard::WatchReport report;
  uint32_t now = 1000;
  uint64_t clock = HOME_CLOCK;
  for (int i = 0; i < 400; i++, now += 500) {   // 200 millionths fast: 0.1 ms more with every announcement
    clock += 100;
    collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, clock, now), -48, 6, now);
  }
  // not heard for ten minutes, three times over: each time its clock has run away by more than the tolerance
  for (int gap = 0; gap < 3; gap++) {
    now += 600000;
    clock += 120000;
    for (int i = 0; i < 10; i++, now += 500) {
      collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, clock, now), -48, 6, now);
    }
  }
  collector.take(report);
  EXPECT_EQ(0, report.copied[0].heard);
}

TEST(WatchCollector, EachTransmitterHasItsOwnClockAndANewListStartsAfresh) {
  guard::WatchCollector collector;
  collector.setWatchList(homeList());
  guard::WatchReport report;
  uint32_t now = 1000;
  for (int i = 0; i < 40; i++, now += 250) {   // router and repeater in turns: two transmitters, two clocks, no copy
    collector.add(sighting(HOME, "Home", guard::SECURITY_WPA2, HOME_CLOCK, now), -48, 6, now);
    collector.add(sighting(REPEATER, "Home", guard::SECURITY_WPA2, REPEATER_CLOCK, now), -70, 11, now);
  }
  collector.add(sighting(STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, now), -40, 6, now);
  collector.setWatchList(homeList());   // the list was changed: what was noticed belonged to the old one
  collector.take(report);
  EXPECT_EQ(0, report.copied[0].heard);
  EXPECT_EQ(0, report.stranger[0].heard);

  // clear() forgets what was noticed, not the list
  collector.add(sighting(STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, now), -40, 6, now);
  collector.clear();
  collector.take(report);
  EXPECT_EQ(0, report.stranger[0].heard);
  collector.add(sighting(STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, now), -40, 6, now);
  collector.take(report);
  EXPECT_EQ(1, report.stranger[0].heard);
}

TEST(GuardStore, TheWatchedNetworksSurviveARestart) {
  MemoryFiles files;
  {
    StoreBoot boot(files);
    guard::WatchList nothing;
    EXPECT_FALSE(boot.store.loadWatchList(nothing));
    EXPECT_EQ(0, nothing.count);
    guard::GuardSettings settings;
    settings.autostart = true;
    ASSERT_TRUE(boot.store.save(settings));
    ASSERT_TRUE(boot.store.saveWatchList(homeList()));
  }
  StoreBoot boot(files);
  guard::WatchList back;
  ASSERT_TRUE(boot.store.loadWatchList(back));
  ASSERT_EQ(1, back.count);
  EXPECT_STREQ("Home", back.networks[0].name);
  EXPECT_EQ(2, back.networks[0].transmitter_count);
  guard::GuardSettings settings;
  ASSERT_TRUE(boot.store.load(settings));   // the settings next to it are untouched
  EXPECT_TRUE(settings.autostart);
  EXPECT_FALSE(boot.store.damagedDataFound());
}

TEST(GuardStore, ARecordOfEarlierFirmwareIsReadWithNoWatchedNetworks) {
  // what version 0.3.0 wrote: the parts and the settings, nothing after them
  MemoryFiles files;
  const size_t old_content = 2 + guard::GUARD_SETTINGS_BLOB_SIZE;
  {
    std::vector<uint8_t> work(det::SealedRecord::workSize(old_content));
    det::SealedRecord old_record(files, guard::SealedGuardStore::SLOT_PATHS[0], guard::SealedGuardStore::SLOT_PATHS[1],
                                 work.data(), work.size(), old_content);
    old_record.load();
    guard::GuardSettings settings;
    settings.autostart = true;
    old_record.content()[0] = 0x01;   // the settings are there
    guard::encodeGuardSettings(settings, &old_record.content()[2]);
    ASSERT_TRUE(old_record.commit());
  }
  StoreBoot boot(files);
  guard::GuardSettings settings;
  ASSERT_TRUE(boot.store.load(settings));
  EXPECT_TRUE(settings.autostart);
  guard::WatchList list;
  EXPECT_FALSE(boot.store.loadWatchList(list));
  EXPECT_EQ(0, list.count);
  EXPECT_FALSE(boot.store.damagedDataFound());

  // and it takes a list from now on
  ASSERT_TRUE(boot.store.saveWatchList(homeList()));
  StoreBoot again(files);
  ASSERT_TRUE(again.store.loadWatchList(list));
  EXPECT_EQ(1, list.count);
  ASSERT_TRUE(again.store.load(settings));
  EXPECT_TRUE(settings.autostart);
}

/* --------------------------- the guard and its watched networks --------------------------- */

TEST(GuardWatch, AScanListsTheNetworksAfterTenSeconds) {
  WatchRig rig;
  EXPECT_EQ(rig.run("guard scan"), "Scanning for 10 s: the list follows");
  EXPECT_EQ(rig.run("guard scan"), "A scan is running: its result comes in a moment");
  size_t before = rig.sink.messages.size();
  rig.radio.hearSighting(rig.now, numbered(1), "Cafe", guard::SECURITY_OPEN, 1, 1, -80);
  rig.advanceWithHome(guard::SCAN_MILLIS - 1000);
  EXPECT_EQ(rig.saidSince(before), "");
  rig.advanceWithHome(1500);
  EXPECT_EQ(rig.saidSince(before), "1. \"Home\" ch 6, -48, WPA2, 2 transmitters\n"
                                   "2. \"Cafe\" ch 1, -80, open\n"
                                   "guard watch <number> to watch one");
  EXPECT_TRUE(rig.sink.alerts().empty());   // an answer that comes late, not an alert
}

TEST(GuardWatch, AScanNeedsTheGuardSwitchedOnAndSaysWhenNothingIsHeard) {
  Rig rig;
  EXPECT_EQ(rig.run("guard scan"), "Guard is OFF: guard on first");
  rig.run("guard on");
  rig.run("guard scan");
  size_t before = rig.sink.messages.size();
  rig.advance(guard::SCAN_MILLIS + 500);
  ASSERT_EQ(rig.sink.messages.size(), before + 1);
  EXPECT_EQ(rig.sink.messages[before].text, "Scan: no network heard");
}

TEST(GuardWatch, ANetworkOfTheScanIsWatchedAndTheListIsStored) {
  WatchRig rig;
  EXPECT_EQ(rig.run("guard watch"), "No watched networks: guard scan, then guard watch <number>");
  EXPECT_EQ(rig.run("guard watch 1"), "No scan to choose from: guard scan first");
  rig.scan();
  EXPECT_EQ(rig.run("guard watch 2"), "No such number in the last scan");
  EXPECT_EQ(rig.run("guard watch 0"), "No such number in the last scan");
  EXPECT_EQ(rig.run("guard watch x"), "No such number in the last scan");
  EXPECT_EQ(rig.run("guard watch 1"), "Watching \"Home\": WPA2, 2 transmitters");
  EXPECT_EQ(rig.run("guard watch"), "1. \"Home\" WPA2, 2 transmitters");
  EXPECT_EQ(1, rig.store.watch_saves);
  ASSERT_EQ(1, rig.store.stored_watch_list.count);
  EXPECT_STREQ("Home", rig.store.stored_watch_list.networks[0].name);

  // the real network goes on as before: nothing to report
  rig.advanceWithHome(120000);
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_EQ(0, rig.guard_module.attacksNow());
}

TEST(GuardWatch, WatchingTheSameNetworkAgainTakesItInAnewAndTheListHasALimit) {
  WatchRig rig;
  rig.watchHome();
  rig.scan();
  EXPECT_EQ(rig.run("guard watch 1"), "Watching \"Home\": WPA2, 2 transmitters");
  EXPECT_EQ(1, rig.guard_module.watched().count);

  // four is all it holds
  for (int n = 0; n < 4; n++) {
    rig.run("guard scan");
    char name[16];
    snprintf(name, sizeof(name), "Other-%d", n);
    rig.radio.hearSighting(rig.now, numbered(n), name, guard::SECURITY_WPA2, (uint64_t)n, 1, -30);   // louder than Home
    rig.advanceWithHome(guard::SCAN_MILLIS + 500);
    std::string answer = rig.run("guard watch 1");
    if (n < 3) {
      EXPECT_EQ(answer, std::string("Watching \"") + name + "\": WPA2, 1 transmitter");
    } else {
      EXPECT_EQ(answer, "The watch list is full (4): guard unwatch <number> first");
    }
  }
  EXPECT_EQ(rig.run("guard watch"), "1. \"Home\" WPA2, 2 transmitters\n2. \"Other-0\" WPA2, 1 transmitter\n"
                                    "3. \"Other-1\" WPA2, 1 transmitter\n4. \"Other-2\" WPA2, 1 transmitter");

  EXPECT_EQ(rig.run("guard unwatch 2"), "No longer watching \"Other-0\"");
  EXPECT_EQ(rig.run("guard unwatch 4"), "Usage: guard unwatch <number of the watched network>");
  EXPECT_EQ(rig.run("guard unwatch"), "Usage: guard unwatch <number of the watched network>");
  EXPECT_EQ(rig.run("guard watch"), "1. \"Home\" WPA2, 2 transmitters\n2. \"Other-1\" WPA2, 1 transmitter\n"
                                    "3. \"Other-2\" WPA2, 1 transmitter");
  EXPECT_EQ(3, rig.store.stored_watch_list.count);
}

TEST(GuardWatch, AStorageErrorIsSaid) {
  WatchRig rig;
  rig.scan();
  rig.store.can_save = false;
  EXPECT_EQ(rig.run("guard watch 1"), "Watching \"Home\": WPA2, 2 transmitters (NOT saved: storage error)");
  EXPECT_EQ(rig.run("guard unwatch 1"), "No longer watching \"Home\" (NOT saved: storage error)");
}

TEST(GuardWatch, TheNameFromAnUnknownTransmitterIsAnEvilTwin) {
  WatchRig rig;
  rig.watchHome();
  rig.advanceWithHome(5000);
  ASSERT_TRUE(rig.sink.alerts().empty());

  rig.radio.hearSighting(rig.now, STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, 6, -40);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);   // from the first frame on
  EXPECT_EQ(rig.sink.alerts()[0],
            "WIFI ATTACK: evil twin of \"Home\": unknown transmitter 02:BA:D0:00:00:01 ch 6, rssi -40, open (yours: WPA2)");
  EXPECT_EQ(1, rig.guard_module.attacksNow());

  // it stays: no second alert, and it is on the list
  for (int i = 0; i < 40; i++) {
    rig.hearHome();
    rig.radio.hearSighting(rig.now, STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, 6, -37);
    rig.advance(500);
  }
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  std::string list = rig.run("guard list");
  EXPECT_NE(list.find("1. evil twin of \"Home\", 20s, unknown transmitter 02:BA:D0:00:00:01 ch 6, strongest rssi -37"),
            std::string::npos)
      << list;

  // it is gone
  rig.advanceWithHome(guard::ATTACK_OVER_MILLIS + 2000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1],
            "WIFI ATTACK over: evil twin of \"Home\", lasted 19s, unknown transmitter 02:BA:D0:00:00:01 ch 6, strongest rssi -37");
  EXPECT_EQ(0, rig.guard_module.attacksNow());
}

TEST(GuardWatch, ATwinWithTheSameProtectionIsToldAsSuch) {
  WatchRig rig;
  rig.watchHome();
  rig.radio.hearSighting(rig.now, STRANGER, "Home", guard::SECURITY_WPA2, OTHER_CLOCK, 1, -52);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "WIFI ATTACK: evil twin of \"Home\": unknown transmitter 02:BA:D0:00:00:01 ch 1, rssi -52, WPA2 like yours");
}

TEST(GuardWatch, AKnownTransmitterWithWeakerProtectionIsAnEvilTwin) {
  WatchRig rig;
  rig.watchHome();
  rig.hearHome(guard::SECURITY_OPEN);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "WIFI ATTACK: evil twin of \"Home\": its transmitter 02:47:55:41:52:44 ch 6, rssi -48, is now open instead of WPA2");
}

TEST(GuardWatch, ACopyOfATransmittersAddressIsFoundByItsSecondClock) {
  WatchRig rig;
  rig.watchHome();
  rig.advanceWithHome(5000);
  for (int i = 0; i < 6 && rig.sink.alerts().empty(); i++) {
    rig.hearHome();
    rig.advance(250);
    rig.radio.hearSighting(rig.now, HOME, "Home", guard::SECURITY_WPA2, OTHER_CLOCK, 6, -33);
    rig.advance(250);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  // (the signal is that of whichever of the two gave it away: the copy or the original)
  EXPECT_EQ(rig.sink.alerts()[0].rfind(
                "WIFI ATTACK: evil twin of \"Home\": copy of its transmitter 02:47:55:41:52:44 ch 6 (two clocks), rssi -", 0),
            0u)
      << rig.sink.alerts()[0];
}

TEST(GuardWatch, ACopyThatLeavesIsOverAfterTheUsualSilence) {
  // Found on the air (2026-12-04): the transmitter went on counting as copied for 30 s
  // after the copy had left, so the end came late and "lasted" said too much.
  WatchRig rig;
  rig.watchHome();
  rig.advanceWithHome(5000);
  for (int i = 0; i < 40; i++) {   // 20 s of the copy next to the original
    rig.hearHome();
    rig.advance(250);
    rig.radio.hearSighting(rig.now, HOME, "Home", guard::SECURITY_WPA2, OTHER_CLOCK, 6, -33);
    rig.advance(250);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  rig.advanceWithHome(guard::ATTACK_OVER_MILLIS + 2000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1].find("WIFI ATTACK over: evil twin of \"Home\", lasted 1"), 0u) << rig.sink.alerts()[1];
  EXPECT_NE(rig.sink.alerts()[1].find("copy of transmitter 02:47:55:41:52:44"), std::string::npos);
  EXPECT_EQ(0, rig.guard_module.attacksNow());
}

TEST(GuardWatch, ARouterThatRestartsIsNoEvilTwin) {
  WatchRig rig;
  rig.watchHome();
  rig.advanceWithHome(20000);
  size_t before = rig.sink.messages.size();
  for (int i = 0; i < 240; i++) {   // the router came back with its clock at zero; the repeater went on
    rig.radio.hearSighting(rig.now, HOME, "Home", guard::SECURITY_WPA2, 5000000, 6, -48);
    rig.radio.hearSighting(rig.now, REPEATER, "Home", guard::SECURITY_WPA2, REPEATER_CLOCK, 11, -70);
    rig.advance(500);
  }
  EXPECT_TRUE(rig.sink.alerts().empty());
  // it is told, once, as news and not as an alert
  std::vector<std::string> told;
  for (size_t i = before; i < rig.sink.messages.size(); i++) {
    told.push_back(rig.sink.messages[i].text);
    EXPECT_FALSE(rig.sink.messages[i].is_alert);
  }
  ASSERT_EQ(told.size(), 1u);
  EXPECT_EQ(told[0], "WIFI: watched network \"Home\" restarted (its transmitter 02:47:55:41:52:44 ch 6 started anew)");
}

TEST(GuardWatch, EverySignIsToldByItself) {
  // Found on the air (2026-12-04): with one entry for all signs, a transmitter that turned
  // up weaker while an unknown one was still counted gave no alert of its own, and kept
  // the unknown one "going on" after it had left.
  WatchRig rig;
  rig.watchHome();
  rig.radio.hearSighting(rig.now, STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, 3, -30);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_NE(rig.sink.alerts()[0].find("unknown transmitter 02:BA:D0:00:00:01"), std::string::npos);

  // the unknown one leaves; a few seconds later the network's own transmitter turns up open
  rig.advanceWithHome(5000);
  rig.hearHome(guard::SECURITY_OPEN);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1],
            "WIFI ATTACK: evil twin of \"Home\": its transmitter 02:47:55:41:52:44 ch 6, rssi -48, is now open instead of WPA2");
  EXPECT_EQ(2, rig.guard_module.attacksNow());

  // ... and stays so: the unknown one is over by its own time, the other goes on
  for (int i = 0; i < 80; i++) {
    rig.hearHome(guard::SECURITY_OPEN);
    rig.advance(500);
  }
  ASSERT_EQ(rig.sink.alerts().size(), 3u);
  EXPECT_EQ(rig.sink.alerts()[2],
            "WIFI ATTACK over: evil twin of \"Home\", lasted 0s, unknown transmitter 02:BA:D0:00:00:01 ch 3, strongest rssi -30");
  EXPECT_EQ(1, rig.guard_module.attacksNow());
  std::string list = rig.run("guard list");
  EXPECT_NE(list.find("weaker protection from 02:47:55:41:52:44 ch 6"), std::string::npos) << list;
  EXPECT_EQ(list.find("unknown transmitter"), std::string::npos) << list;
}

TEST(GuardWatch, TheStatusSaysHowManyNetworksAreWatched) {
  WatchRig rig;
  EXPECT_EQ(rig.run("guard").find("watched networks"), std::string::npos);
  rig.watchHome();
  EXPECT_NE(rig.run("guard").find("\nwatched networks: 1"), std::string::npos);
}

TEST(GuardWatch, LearningTakesANetworkInAnew) {
  WatchRig rig;
  rig.watchHome();
  EXPECT_EQ(rig.run("guard learn"), "Usage: guard learn <number of the watched network>");
  EXPECT_EQ(rig.run("guard learn 2"), "Usage: guard learn <number of the watched network>");

  // a new repeater was added: it raises an alert ...
  rig.radio.hearSighting(rig.now, STRANGER, "Home", guard::SECURITY_WPA2, OTHER_CLOCK, 1, -55);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);

  // ... until the network is learned again with it
  EXPECT_EQ(rig.run("guard learn 1"), "Learning \"Home\" anew: listening for 10 s");
  size_t before = rig.sink.messages.size();
  for (uint32_t passed = 0; passed < guard::SCAN_MILLIS + 500; passed += 500) {
    rig.hearHome();
    rig.radio.hearSighting(rig.now, STRANGER, "Home", guard::SECURITY_WPA2, OTHER_CLOCK, 1, -55);
    rig.advance(500);
  }
  EXPECT_NE(rig.saidSince(before).find("Learned \"Home\": WPA2, 3 transmitters"), std::string::npos) << rig.saidSince(before);
  EXPECT_EQ(3, rig.store.stored_watch_list.networks[0].transmitter_count);
  EXPECT_EQ(rig.run("guard watch 1"), "No scan to choose from: guard scan first");   // that was no scan to choose from

  size_t alerts = rig.sink.alerts().size();
  for (int i = 0; i < 20; i++) {
    rig.hearHome();
    rig.radio.hearSighting(rig.now, STRANGER, "Home", guard::SECURITY_WPA2, OTHER_CLOCK, 1, -55);
    rig.advance(500);
  }
  EXPECT_EQ(rig.sink.alerts().size(), alerts);   // nothing new: it belongs to the network now
}

TEST(GuardWatch, LearningANetworkThatIsNotHeardLeavesItAsItWas) {
  WatchRig rig;
  rig.watchHome();
  rig.run("guard learn 1");
  size_t before = rig.sink.messages.size();
  rig.advance(guard::SCAN_MILLIS + 500);   // silence
  EXPECT_EQ(rig.saidSince(before), "\"Home\" was not heard: left as it was");
  EXPECT_EQ(2, rig.guard_module.watched().networks[0].transmitter_count);
}

TEST(GuardWatch, TheListIsBackAfterARestartAndWatchedAtOnce) {
  FakeGuardStore store;
  {
    Rig first(store);
    first.run("guard on");
    first.run("guard scan");
    for (uint32_t passed = 0; passed < guard::SCAN_MILLIS + 500; passed += 500) {
      first.radio.hearSighting(first.now, HOME, "Home", guard::SECURITY_WPA2, HOME_CLOCK, 6, -48);
      first.advance(500);
    }
    ASSERT_EQ(first.run("guard watch 1"), "Watching \"Home\": WPA2, 1 transmitter");
  }
  Rig second(store);
  EXPECT_EQ(second.run("guard watch"), "1. \"Home\" WPA2, 1 transmitter\n(guard is OFF: nothing is watched now)");
  second.run("guard on");
  second.radio.hearSighting(second.now, STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, 6, -40);
  second.advance(300);
  ASSERT_EQ(second.sink.alerts().size(), 1u);
  EXPECT_NE(second.sink.alerts()[0].find("evil twin of \"Home\": unknown transmitter"), std::string::npos);
}

TEST(GuardWatch, SwitchingOffEndsScansAndTwinsWithoutASummary) {
  WatchRig rig;
  rig.watchHome();
  rig.radio.hearSighting(rig.now, STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, 6, -40);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  rig.run("guard scan");
  size_t before = rig.sink.messages.size();
  rig.run("guard off");
  rig.advance(guard::ATTACK_OVER_MILLIS + guard::SCAN_MILLIS);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.messages.size(), before + 1);   // only the answer to "guard off": no list of a scan that was cut off
  EXPECT_EQ(0, rig.guard_module.attacksNow());
  rig.run("guard on");
  EXPECT_EQ(rig.run("guard watch 1"), "No scan to choose from: guard scan first");
  EXPECT_EQ(1, rig.guard_module.watched().count);   // the list itself stays
}

TEST(GuardWatch, UnwatchingEndsItsTwinWithoutASummary) {
  WatchRig rig;
  rig.watchHome();
  rig.radio.hearSighting(rig.now, STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, 6, -40);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  rig.run("guard unwatch 1");
  for (int i = 0; i < 100; i++) {
    rig.radio.hearSighting(rig.now, STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, 6, -40);
    rig.advance(500);
  }
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(0, rig.guard_module.attacksNow());
}

TEST(GuardWatch, EveryTextAboutTwinsFitsOneMessage) {
  char text[cmdch::MAX_MESSAGE_LEN];
  for (int sign = guard::TWIN_STRANGER; sign <= guard::TWIN_COPIED; sign++) {
    for (int security = guard::SECURITY_OPEN; security <= guard::SECURITY_WPA3; security++) {
      guard::EvilTwin twin;
      memset(&twin, 0, sizeof(twin));
      snprintf(twin.name, sizeof(twin.name), "%s", std::string(32, 'W').c_str());
      twin.sign = (uint8_t)sign;
      memset(twin.address, 0xFF, 6);
      twin.security = (uint8_t)security;
      twin.expected_security = guard::SECURITY_WPA2;
      twin.strongest_rssi = -128;
      twin.channel = 13;
      twin.last_frame_at = 0xFFFFFFFFu;
      guard::describeTwin(twin, text, sizeof(text));
      EXPECT_LE(strlen(text), 154u) << text;
      guard::describeTwinGoingOn(twin, 0xFFFFFFFFu, text, sizeof(text));
      EXPECT_LE(strlen(text), 154u) << text;
      guard::describeTwinOver(twin, text, sizeof(text));
      EXPECT_LE(strlen(text), 154u) << text;
    }
  }
}

// As for the tools: through the shared radio, as in the firmware.
TEST(GuardWatch, ScanAndWatchWorkThroughTheSharedRadioToo) {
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
  auto run = [&](const char* command) {
    channel.submit(command, strlen(command));
    channel.loop(now);
  };
  auto pass = [&](uint32_t millis) {
    for (uint32_t passed = 0; passed < millis; passed += 100) {
      now += 100;
      channel.loop(now);
    }
  };
  channel.loop(now);
  run("guard on");
  run("guard scan");
  for (int i = 0; i < 22; i++) {
    radio.hearSighting(now, HOME, "Home", guard::SECURITY_WPA2, HOME_CLOCK, 6, -48);
    pass(500);
  }
  run("guard watch 1");
  ASSERT_EQ(1, guard_module.watched().count);
  radio.hearSighting(now, STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, 6, -40);
  pass(300);
  ASSERT_EQ(sink.alerts().size(), 1u);
  EXPECT_NE(sink.alerts()[0].find("evil twin of \"Home\": unknown transmitter 02:BA:D0:00:00:01"), std::string::npos);
}

/* -------------------- the work moves to another board and back (cmdch::Module) -------------------- */

TEST(GuardHandover, APausedGuardNeitherListensNorStartsByItselfNorTakesCommands) {
  FakeGuardStore store;
  store.has_data = true;
  store.stored.autostart = true;
  Rig rig(store);
  EXPECT_TRUE(rig.guard_module.wantsToWork());   // not watching yet, but it is to start: that moves along

  rig.guard_module.pause();
  rig.advance(60000);
  EXPECT_FALSE(rig.radio.wifi_on);
  EXPECT_TRUE(rig.sink.alerts().empty());
  int saves = store.saves;
  EXPECT_EQ(rig.run("guard autostart off"), "Guard is paused: the detector unit has taken over");
  EXPECT_EQ(store.saves, saves);   // the files are the other board's now

  rig.guard_module.resume(true);
  rig.advance(guard::GUARD_RESUME_DELAY_MILLIS - 200);
  EXPECT_FALSE(rig.radio.wifi_on);   // a moment later, not in the call
  rig.advance(400);
  EXPECT_TRUE(rig.radio.wifi_on);
  EXPECT_TRUE(rig.radio.guard_listening);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "Guard started");   // (no "after reboot")
}

TEST(GuardHandover, PausingStopsTheRadioAndResumingTakesWhatIsStoredNow) {
  FakeGuardStore store;
  Rig rig(store);
  rig.run("guard on");
  ASSERT_TRUE(rig.radio.wifi_on);
  EXPECT_TRUE(rig.guard_module.wantsToWork());

  rig.guard_module.pause();
  EXPECT_FALSE(rig.radio.wifi_on);
  EXPECT_FALSE(rig.radio.guard_listening);

  store.has_data = true;   // the other board changed the settings meanwhile, and switched the guard off
  store.stored.autostart = true;
  rig.guard_module.resume(false);
  EXPECT_TRUE(rig.guard_module.settings().autostart);
  rig.advance(60000);
  EXPECT_FALSE(rig.radio.wifi_on);   // autostart is about a restart, not about taking the work back
  EXPECT_FALSE(rig.guard_module.wantsToWork());
  EXPECT_TRUE(rig.sink.alerts().empty());
}

TEST(GuardHandover, AFailedStartAfterTakingOverIsToldAndTheWishStays) {
  Rig rig;
  rig.guard_module.pause();
  rig.radio.wifi_can_start = false;
  rig.guard_module.resume(true);
  rig.advance(guard::GUARD_RESUME_DELAY_MILLIS + 300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "Guard start FAILED: wifi unavailable (WiFi is used for the app connection)");
  EXPECT_TRUE(rig.guard_module.wantsToWork());   // another board may be able to
}

/* ---------------- a radio that listens somewhere new, a list that comes late ---------------- */

TEST(GuardFlood, WhenTheRadioListensSomewhereNewTheNetworksThereAreTakenInNotJudged) {
  Rig rig;
  rig.startAndLearn(30);
  ASSERT_TRUE(rig.sink.alerts().empty());

  // a second radio took a band over: thirty networks it never heard, all at once
  rig.radio.surroundings_changed = true;
  rig.advance(300);
  rig.hearNetworks(200, 30);
  rig.advance(2000);
  EXPECT_NE(rig.run("guard").find("(learning)"), std::string::npos);
  rig.advanceHearing(guard::NETWORK_LEARNING_MILLIS, 200, 30);
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_EQ(rig.run("guard").find("(learning)"), std::string::npos);

  // after that a flood is a flood again
  rig.hearNetworks(300, 25, 11, -48);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0].rfind("WIFI ATTACK: network flood, 25 new networks", 0), 0u) << rig.sink.alerts()[0];
}

TEST(GuardWatch, AScanWaitsForAListThatComesLate) {
  WatchRig rig;
  rig.run("guard scan");
  size_t before = rig.sink.messages.size();
  rig.radio.scan_closes = false;   // a part of the list is on its way from another board
  rig.advanceWithHome(guard::SCAN_MILLIS + 6000);
  EXPECT_EQ(rig.saidSince(before), "");
  rig.radio.scan_closes = true;
  rig.advanceWithHome(500);
  EXPECT_EQ(rig.saidSince(before), "1. \"Home\" ch 6, -48, WPA2, 2 transmitters\nguard watch <number> to watch one");
}

TEST(GuardWatch, AScanWhoseListNeverComesIsGivenUpAndNothingIsChanged) {
  WatchRig rig;
  rig.watchHome();
  guard::WatchList stored = rig.store.stored_watch_list;

  rig.run("guard scan");
  size_t before = rig.sink.messages.size();
  rig.radio.scan_closes = false;
  rig.advanceWithHome(guard::SCAN_MILLIS + guard::SCAN_WAIT_MILLIS + 500);
  EXPECT_EQ(rig.saidSince(before), "Scan FAILED: the second radio did not answer; try again");
  EXPECT_EQ(rig.run("guard watch 1"), "No scan to choose from: guard scan first");

  // learning a watched network anew from half a list would drop transmitters: it is not done
  rig.run("guard learn 1");
  before = rig.sink.messages.size();
  rig.advanceWithHome(guard::SCAN_MILLIS + guard::SCAN_WAIT_MILLIS + 500);
  EXPECT_EQ(rig.saidSince(before), "Learning FAILED: the second radio did not answer, nothing was changed; try again");
  EXPECT_EQ(0, memcmp(&stored, &rig.store.stored_watch_list, sizeof(stored)));
  EXPECT_TRUE(rig.sink.alerts().empty());

  // the next scan works again
  rig.radio.scan_closes = true;
  EXPECT_EQ(rig.scan(), "1. \"Home\" ch 6, -48, WPA2, 2 transmitters\nguard watch <number> to watch one");
}

/* -------------------- two radios: the unit's own one and the Heltec's -------------------- */

namespace {

// The session between the two boards, as far as the radio needs it: what was sent arrives,
// in its order, when the other side next looks.
struct DirectLine : unitlink::RadioLine {
  std::deque<unitlink::Frame> on_the_way;
  bool blocked = false;   // the queue of the session is full: nothing is taken
  std::vector<uint8_t> sent_types;

  bool send(uint8_t type, const uint8_t* payload, size_t len) override {
    if (blocked || len > unitlink::MAX_PAYLOAD) {
      return false;
    }
    unitlink::Frame frame;
    frame.type = type;
    frame.sequence = 0;
    frame.session = 1;
    frame.len = (uint16_t)len;
    memcpy(frame.payload, payload, len);
    on_the_way.push_back(frame);
    sent_types.push_back(type);
    return true;
  }

  int count(uint8_t type) const {
    int found = 0;
    for (uint8_t sent : sent_types) {
      found += sent == type ? 1 : 0;
    }
    return found;
  }
};

// The guard on the unit, with the unit's own radio and the Heltec's behind it.
struct PairRig {
  CaptureSink sink;
  FakeRadio heltec;   // listens in the 2.4 GHz band
  det::RadioShare heltec_share{ heltec };
  det::RadioUser with_frames{ heltec_share, 0x04, true };
  det::RadioUser without_frames{ heltec_share, 0x08, false };
  unitlink::RadioServer server{ with_frames, without_frames };
  FakeRadio own;      // the unit's: both bands, or the 5 GHz band only
  std::vector<det::Frame> frame_room = std::vector<det::Frame>(8);
  unitlink::RemoteRadio remote{ frame_room.data(), 8 };
  unitlink::RadioPair pair{ own, remote };
  DirectLine to_heltec;
  DirectLine to_unit;
  FakeGuardStore store;
  guard::GuardModule guard_module{ pair, store };
  cmdch::CommandChannel channel{ sink, 154 };
  uint32_t now = 1000;
  bool heltec_stands_still = false;   // its main loop does not run (MeshCore rewrites its contact file)
  bool heltec_knows = true;           // false: a Heltec with firmware that knows nothing of this

  PairRig() {
    server.attach(to_unit);
    remote.attach(to_heltec);
    remote.sessionBegan();
    guard_module.begin();
    channel.addModule(&guard_module);
    pass();
  }

  // one pass of both main loops
  void pass() {
    if (!heltec_stands_still) {
      while (!to_heltec.on_the_way.empty()) {
        if (heltec_knows) {
          server.handle(to_heltec.on_the_way.front(), now);
        }
        to_heltec.on_the_way.pop_front();
      }
      if (heltec_knows) {
        server.pump(now);
      }
    }
    while (!to_unit.on_the_way.empty()) {
      remote.handle(to_unit.on_the_way.front());
      to_unit.on_the_way.pop_front();
    }
    channel.loop(now);
    remote.pump(now);
  }

  void advance(uint32_t millis) {
    while (millis > 0) {
      uint32_t step = millis < 20 ? millis : 20;
      now += step;
      millis -= step;
      pass();
    }
  }

  std::string run(const std::string& command) {
    size_t before = sink.messages.size();
    channel.submit(command.c_str(), command.size());
    pass();
    return saidSince(before);
  }

  std::string saidSince(size_t from) {
    std::string all;
    for (size_t i = from; i < sink.messages.size(); i++) {
      if (!sink.messages[i].is_alert) {
        all += (all.empty() ? "" : "\n") + sink.messages[i].text;
      }
    }
    return all;
  }

  // lets time pass while networks number 'first' and up announce themselves once a second
  // on the given radio
  void advanceHearing(FakeRadio& radio, uint32_t millis, int first, int count, uint8_t channel = 6) {
    while (millis > 0) {
      uint32_t step = millis < 1000 ? millis : 1000;
      radio.hearNetworks(now, first, count, channel);
      advance(step);
      millis -= step;
    }
  }

  // "Home" is on the air: its router in the 2.4 GHz band, its repeater in the 5 GHz band
  void hearHome() {
    heltec.hearSighting(now, HOME, "Home", guard::SECURITY_WPA2, HOME_CLOCK, 6, -48);
    own.hearSighting(now, REPEATER, "Home", guard::SECURITY_WPA2, REPEATER_CLOCK, 36, -70);
  }

  void advanceWithHome(uint32_t millis) {
    while (millis > 0) {
      uint32_t step = millis < 500 ? millis : 500;
      hearHome();
      advance(step);
      millis -= step;
    }
  }
};

}  // namespace

TEST(GuardTwoRadios, AHeltecThatKnowsNothingOfItLeavesEverythingToTheUnitsRadio) {
  PairRig rig;
  rig.heltec_knows = false;
  EXPECT_EQ(rig.run("guard on"), "Guard ON: watching WiFi for attacks");
  rig.advance(2000);
  EXPECT_TRUE(rig.own.wifi_on);
  EXPECT_FALSE(rig.own.left_24);   // both bands, as before
  EXPECT_FALSE(rig.heltec.wifi_on);
  EXPECT_FALSE(rig.pair.otherListens());

  rig.own.hear(HOME, 14, false, 12, -48, 11);
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_NE(rig.sink.alerts()[0].find("deauth flood on 02:47:55:41:52:44 ch 11, 14 frames"), std::string::npos)
      << rig.sink.alerts()[0];
  // asked once what its radio can do, and then left alone
  EXPECT_EQ(1, rig.to_heltec.count(unitlink::MSG_RADIO_WANT));
  EXPECT_EQ(0, rig.to_heltec.count(unitlink::MSG_RADIO_TAKE));
}

// The Heltec's radio heard the network announce itself; the alert is written on the unit,
// which never heard it: the name and the channel come over the line ahead of the report.
TEST(GuardTwoRadios, TheNameOfANetworkHeardByTheHeltecComesWithTheAlert) {
  PairRig rig;
  rig.heltec.knowName(HOME, "Kowalski Home", 6);
  rig.own.knowName(OFFICE, "Office 5G", 36);   // the unit's own radio, in the 5 GHz band
  rig.run("guard on");
  rig.advance(2000);
  ASSERT_TRUE(rig.pair.otherListens());

  rig.heltec.hear(HOME, 14, false, 12, -80, 7);
  rig.own.hear(OFFICE, 14, false, 12, -70, 40);
  rig.advance(1500);
  std::vector<std::string> alerts = rig.sink.alerts();
  ASSERT_EQ(alerts.size(), 2u);
  std::string both = alerts[0] + "\n" + alerts[1];
  EXPECT_NE(both.find("deauth flood on \"Kowalski Home\" 02:47:55:41:52:44 ch 6, 14 frames"), std::string::npos) << both;
  EXPECT_NE(both.find("deauth flood on \"Office 5G\" 02:47:55:41:52:45 ch 36, 14 frames"), std::string::npos) << both;
  EXPECT_EQ(1, rig.to_unit.count(unitlink::MSG_RADIO_NAMES));   // told once ...

  rig.heltec.hear(HOME, 14, false, 12, -80, 7);
  rig.advance(1500);
  EXPECT_EQ(1, rig.to_unit.count(unitlink::MSG_RADIO_NAMES));   // ... and not again for every report
}

// A transmitter in the 5 GHz band (heard by the unit) is given with its channel too.
TEST(GuardTwoRadios, AChannelOfThe5GhzBandIsSaidInAlerts) {
  PairRig rig;
  rig.run("guard on");
  rig.advance(2000);
  rig.own.hear(OFFICE, 14, false, 12, -70, 149);
  rig.advance(1500);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_NE(rig.sink.alerts()[0].find("02:47:55:41:52:45 ch 149, 14 frames"), std::string::npos) << rig.sink.alerts()[0];
}

TEST(GuardTwoRadios, TheHeltecsRadioTakesThe24GhzBandWhileTheGuardListens) {
  PairRig rig;
  rig.run("guard on");
  rig.advance(200);
  EXPECT_TRUE(rig.heltec.wifi_on);
  EXPECT_TRUE(rig.heltec.guard_listening);
  EXPECT_FALSE(rig.heltec.frame_queue);   // the guard fetches no frames
  EXPECT_TRUE(rig.own.wifi_on);
  EXPECT_TRUE(rig.own.left_24);
  EXPECT_TRUE(rig.pair.otherListens());

  rig.run("guard off");
  rig.advance(200);
  EXPECT_FALSE(rig.heltec.wifi_on);
  EXPECT_FALSE(rig.heltec.guard_listening);
  EXPECT_FALSE(rig.own.wifi_on);
  EXPECT_FALSE(rig.own.left_24);   // whoever starts it next finds it in both bands
}

TEST(GuardTwoRadios, AFloodOfDisconnectsHeardByEitherRadioRaisesTheAlert) {
  PairRig rig;
  rig.run("guard on");
  rig.advance(1000);
  rig.heltec.hear(HOME, 14, false, 12, -48, 11);
  rig.advance(600);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_NE(rig.sink.alerts()[0].find("deauth flood on 02:47:55:41:52:44 ch 11, 14 frames"), std::string::npos)
      << rig.sink.alerts()[0];

  rig.own.hear(OFFICE, 14, false, 12, -60, 149);
  rig.advance(600);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_NE(rig.sink.alerts()[1].find("deauth flood on 02:47:55:41:52:45 ch 149, 14 frames"), std::string::npos)
      << rig.sink.alerts()[1];
  EXPECT_NE(rig.run("guard").find("disconnect frames: 28 "), std::string::npos);
}

TEST(GuardTwoRadios, WhatBothRadiosCountedOfOneAttackIsOneAttack) {
  PairRig rig;
  rig.run("guard on");
  rig.advance(1000);
  rig.heltec.hear(HOME, 6, false, 12, -52, 11);
  rig.own.hear(HOME, 3, false, 12, -70, 11);
  rig.advance(1000);
  EXPECT_TRUE(rig.sink.alerts().empty());   // nine: below the limit
  rig.heltec.hear(HOME, 5, false, 12, -48, 11);
  rig.advance(600);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_NE(rig.sink.alerts()[0].find("ch 11, 14 frames"), std::string::npos) << rig.sink.alerts()[0];
  EXPECT_EQ(1, rig.guard_module.attacksNow());
}

TEST(GuardTwoRadios, NothingIsLostWhileTheHeltecsMainLoopStandsStill) {
  PairRig rig;
  rig.run("guard on");
  rig.advance(1000);
  rig.heltec_stands_still = true;   // its radio goes on counting
  rig.heltec.hear(HOME, 14, false, 12, -48, 11);
  rig.advance(7000);
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_TRUE(rig.pair.otherListens());   // the band stays in its hands meanwhile
  rig.heltec_stands_still = false;
  rig.advance(600);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_NE(rig.sink.alerts()[0].find("ch 11, 14 frames"), std::string::npos) << rig.sink.alerts()[0];
}

TEST(GuardTwoRadios, ASessionThatDoesNotTakeMessagesForAWhileLosesNothing) {
  PairRig rig;
  rig.run("guard on");
  rig.advance(1000);
  rig.to_unit.blocked = true;
  rig.heltec.hear(HOME, 14, false, 12, -48, 11);
  rig.advance(3000);
  EXPECT_TRUE(rig.sink.alerts().empty());
  rig.to_unit.blocked = false;
  rig.advance(600);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_NE(rig.sink.alerts()[0].find("ch 11, 14 frames"), std::string::npos) << rig.sink.alerts()[0];
}

TEST(GuardTwoRadios, CountsAreAskedForOneRequestAtATime) {
  PairRig rig;
  rig.run("guard on");
  rig.advance(1000);
  int asked = rig.to_heltec.count(unitlink::MSG_RADIO_TAKE);
  EXPECT_GE(asked, 3);   // the guard comes by five times a second
  rig.heltec_stands_still = true;
  rig.advance(5000);
  // 25 more visits of the guard: one request went out and waits for its answer
  EXPECT_LE(rig.to_heltec.count(unitlink::MSG_RADIO_TAKE), asked + 1);
  rig.heltec_stands_still = false;
  rig.advance(1000);
  EXPECT_GE(rig.to_heltec.count(unitlink::MSG_RADIO_TAKE), asked + 3);
  // every request is answered, and none is sent before the answer to the one before it is here
  EXPECT_LE(rig.to_heltec.count(unitlink::MSG_RADIO_TAKE) - rig.to_unit.count(unitlink::MSG_RADIO_REPORT), 1);
}

TEST(GuardTwoRadios, ManyNewNetworksOnTheHeltecsRadioAreAFlood) {
  PairRig rig;
  rig.run("guard on");
  for (uint32_t second = 0; second <= guard::NETWORK_LEARNING_MILLIS / 1000; second++) {
    rig.heltec.hearNetworks(rig.now, 0, 30, 6);     // the surroundings: thirty networks in one band,
    rig.own.hearNetworks(rig.now, 500, 10, 36);     // ten in the other
    rig.advance(1000);
  }
  ASSERT_TRUE(rig.sink.alerts().empty());
  EXPECT_NE(rig.run("guard").find("networks heard: 40\n"), std::string::npos) << rig.run("guard");

  rig.heltec.hearNetworks(rig.now, 100, 25, 11, -48);
  rig.advance(600);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0].rfind("WIFI ATTACK: network flood, 25 new networks", 0), 0u) << rig.sink.alerts()[0];
}

TEST(GuardTwoRadios, TenNetworksOfOneTransmitterOnTheHeltecsRadioAreAFlood) {
  PairRig rig;
  rig.run("guard on");
  rig.advance(1000);
  for (int second = 0; second < 6; second++) {
    rig.heltec.hearOneTransmitter(rig.now, 100, 12, 1, -55);
    rig.own.hearNetworks(rig.now, 500, 10, 36);   // real networks, each with its own clock
    rig.advance(1000);
  }
  ASSERT_GE(rig.sink.alerts().size(), 1u);
  EXPECT_NE(rig.sink.alerts()[0].find("one transmitter"), std::string::npos) << rig.sink.alerts()[0];
  EXPECT_EQ(1, rig.guard_module.attacksNow());
}

TEST(GuardTwoRadios, ARadioThatTakesTheBandOverLaterBringsNoFalseFlood) {
  PairRig rig;
  rig.heltec.wifi_can_start = false;   // not available for now
  rig.run("guard on");
  rig.advance(200);
  EXPECT_FALSE(rig.own.left_24);
  EXPECT_STREQ("WiFi is used for the app connection", rig.remote.error());
  rig.advanceHearing(rig.own, guard::NETWORK_LEARNING_MILLIS + 2000, 0, 30);
  ASSERT_TRUE(rig.sink.alerts().empty());

  // the detector is switched on: the Heltec is asked again, and this time its radio starts
  rig.heltec.wifi_can_start = true;
  rig.pair.setFrameQueue(true);
  rig.advance(200);
  ASSERT_TRUE(rig.heltec.wifi_on);
  ASSERT_TRUE(rig.own.left_24);
  // it hears the thirty networks of the band for the first time, all within a second
  rig.advanceHearing(rig.heltec, guard::NETWORK_LEARNING_MILLIS + 2000, 0, 30);
  EXPECT_TRUE(rig.sink.alerts().empty());

  rig.heltec.hearNetworks(rig.now, 100, 25, 11, -48);
  rig.advance(600);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0].rfind("WIFI ATTACK: network flood, 25 new networks", 0), 0u) << rig.sink.alerts()[0];
}

TEST(GuardTwoRadios, SwitchingTheDetectorOnBesideTheGuardChangesNothingForTheGuard) {
  PairRig rig;
  rig.run("guard on");
  rig.advanceHearing(rig.heltec, guard::NETWORK_LEARNING_MILLIS + 2000, 0, 30);
  ASSERT_EQ(rig.run("guard").find("(learning)"), std::string::npos);
  int switched_on = rig.heltec.guard_switched_on;

  rig.pair.setFrameQueue(true);   // the detector starts to fetch frames
  rig.advance(1000);
  EXPECT_TRUE(rig.heltec.frame_queue);
  EXPECT_TRUE(rig.own.left_24);
  EXPECT_EQ(switched_on, rig.heltec.guard_switched_on);   // its table of networks was not emptied
  EXPECT_EQ(rig.run("guard").find("(learning)"), std::string::npos);
  EXPECT_EQ(1, rig.heltec.wifi_starts);                   // and its radio never stopped
}

TEST(GuardTwoRadios, SwitchingTheGuardOffAndOnStartsAfreshOnBothRadios) {
  PairRig rig;
  rig.run("guard on");
  rig.advance(1000);
  rig.heltec_stands_still = true;
  rig.heltec.hear(HOME, 14, false, 12, -48, 11);   // counted, and not fetched yet
  rig.advance(500);
  rig.run("guard off");
  rig.run("guard on");
  rig.heltec_stands_still = false;
  rig.advance(3000);
  EXPECT_TRUE(rig.sink.alerts().empty());   // what was counted before is not of this time
  EXPECT_NE(rig.run("guard").find("disconnect frames: 0 "), std::string::npos) << rig.run("guard");
  EXPECT_TRUE(rig.heltec.guard_listening);
  EXPECT_TRUE(rig.own.left_24);
}

TEST(GuardTwoRadios, AScanListsWhatBothRadiosHeard) {
  PairRig rig;
  rig.run("guard on");
  rig.advance(500);
  EXPECT_EQ(rig.run("guard scan"), "Scanning for 10 s: the list follows");
  size_t before = rig.sink.messages.size();
  rig.own.hearSighting(rig.now, numbered(1), "Cafe", guard::SECURITY_OPEN, 1, 149, -80);
  rig.advanceWithHome(guard::SCAN_MILLIS - 1000);
  EXPECT_EQ(rig.saidSince(before), "");
  rig.advanceWithHome(1500);
  EXPECT_EQ(rig.saidSince(before), "1. \"Home\" ch 6, -48, WPA2, 2 transmitters\n"
                                   "2. \"Cafe\" ch 149, -80, open\n"
                                   "guard watch <number> to watch one");

  // both transmitters of "Home" are remembered, whichever radio heard them
  EXPECT_EQ(rig.run("guard watch 1"), "Watching \"Home\": WPA2, 2 transmitters");
  rig.advanceWithHome(60000);
  EXPECT_TRUE(rig.sink.alerts().empty());
}

TEST(GuardTwoRadios, AScanWaitsForAHeltecThatStandsStill) {
  PairRig rig;
  rig.run("guard on");
  rig.advance(500);
  rig.run("guard scan");
  size_t before = rig.sink.messages.size();
  rig.advanceWithHome(guard::SCAN_MILLIS - 1000);
  rig.heltec_stands_still = true;
  rig.advance(7000);
  EXPECT_EQ(rig.saidSince(before), "");   // no list of one band only
  rig.heltec_stands_still = false;
  rig.advance(600);
  EXPECT_EQ(rig.saidSince(before), "1. \"Home\" ch 6, -48, WPA2, 2 transmitters\nguard watch <number> to watch one");
}

TEST(GuardTwoRadios, AnEvilTwinInEitherBandIsReported) {
  PairRig rig;
  rig.run("guard on");
  rig.advance(500);
  rig.run("guard scan");
  rig.advanceWithHome(guard::SCAN_MILLIS + 1000);
  ASSERT_EQ(rig.run("guard watch 1"), "Watching \"Home\": WPA2, 2 transmitters");
  rig.advanceWithHome(5000);
  ASSERT_TRUE(rig.sink.alerts().empty());

  rig.heltec.hearSighting(rig.now, STRANGER, "Home", guard::SECURITY_OPEN, OTHER_CLOCK, 6, -40);
  rig.advance(600);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "WIFI ATTACK: evil twin of \"Home\": unknown transmitter 02:BA:D0:00:00:01 ch 6, rssi -40, open (yours: WPA2)");

  // the same name from a transmitter in the 5 GHz band that is not remembered either
  rig.own.hearSighting(rig.now, numbered(7), "Home", guard::SECURITY_WPA2, 99, 44, -66);
  rig.advance(600);
  EXPECT_NE(rig.run("guard list").find("evil twin of \"Home\""), std::string::npos);
}

TEST(GuardTwoRadios, WhenTheSessionEndsTheUnitsRadioIsOnItsOwnAgain) {
  PairRig rig;
  rig.run("guard on");
  rig.advance(500);
  ASSERT_TRUE(rig.own.left_24);
  // the Heltec is gone: the unit's node pauses the modules and tells the radio
  rig.guard_module.pause();
  rig.remote.sessionEnded();
  rig.server.release();
  EXPECT_FALSE(rig.heltec.wifi_on);
  EXPECT_FALSE(rig.heltec.guard_listening);
  EXPECT_FALSE(rig.own.wifi_on);
  EXPECT_FALSE(rig.own.left_24);

  // a new session: everything as at the start
  rig.remote.sessionBegan();
  rig.guard_module.resume(true);
  rig.advance(guard::GUARD_RESUME_DELAY_MILLIS + 500);
  EXPECT_TRUE(rig.heltec.wifi_on);
  EXPECT_TRUE(rig.own.left_24);
  rig.heltec.hear(HOME, 14, false, 12, -48, 11);
  rig.advance(600);
  EXPECT_EQ(rig.guard_module.attacksNow(), 1);
}


/* ------------------------ counters kept across restarts, and the log ------------------------ */

namespace {

// The counters' record, in memory: outlives a rig, so a test can "restart" the module.
class MemoryStats : public det::StatsStore {
public:
  std::map<int, std::vector<uint32_t>> parts;
  int saves = 0;
  bool can_save = true;

  bool load(int part, uint32_t* dest, int count) override {
    memset(dest, 0, sizeof(uint32_t) * (size_t)count);
    auto found = parts.find(part);
    if (found == parts.end()) {
      return false;
    }
    for (int i = 0; i < count && i < (int)found->second.size(); i++) {
      dest[i] = found->second[i];
    }
    return true;
  }
  bool save(int part, const uint32_t* src, int count) override {
    if (!can_save) {
      return false;
    }
    parts[part].assign(src, src + count);
    saves++;
    return true;
  }
};

class StubClock : public det::TimeSource {
public:
  uint32_t epoch = 0;
  uint32_t epochSeconds() override { return epoch; }
};

struct LoggedEvent {
  uint8_t kind;
  std::string text;
  uint32_t age_millis;
};

class RecordingLog : public evlog::EventSink {
public:
  std::vector<LoggedEvent> events;
  void record(uint8_t kind, const char* text, uint32_t age_millis) override {
    events.push_back({ kind, text, age_millis });
  }
  std::vector<LoggedEvent> ofKind(uint8_t kind) const {
    std::vector<LoggedEvent> found;
    for (const LoggedEvent& event : events) {
      if (event.kind == kind) {
        found.push_back(event);
      }
    }
    return found;
  }
};

const uint32_t DECEMBER_EVENING = 1797454800;   // 2026-12-16 21:00:00 UTC
const uint32_t STATS_TEST_SAVE_MILLIS = 60000;

// A guard with its counters in 'stats' and its log in 'log', as the firmware wires it.
struct StatsRig {
  CaptureSink sink;
  FakeRadio radio;
  FakeGuardStore store;
  MemoryStats& stats;
  StubClock clock;
  RecordingLog log;
  guard::GuardModule guard_module;
  cmdch::CommandChannel channel;
  uint32_t now;

  explicit StatsRig(MemoryStats& shared_stats, uint32_t epoch = 0, uint32_t boot_time = 1000)
      : stats(shared_stats), guard_module(radio, store), channel(sink, 154), now(boot_time) {
    clock.epoch = epoch;
    guard_module.attachStats(stats, clock, STATS_TEST_SAVE_MILLIS);
    guard_module.attachEventLog(log);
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

  void advance(uint32_t millis) {
    while (millis > 0) {
      uint32_t step = millis < 100 ? millis : 100;
      now += step;
      millis -= step;
      if (clock.epoch != 0 && now % 1000 < step) {
        clock.epoch++;
      }
      channel.loop(now);
    }
  }
};

}  // namespace

TEST(GuardStats, CountersSurviveARestartAndGoBackToZeroOnlyWhenReset) {
  MemoryStats stats;
  {
    StatsRig rig(stats);
    rig.run("guard on");
    rig.advance(1000);
    rig.radio.hear(HOME, 14);
    rig.advance(1000);
    ASSERT_EQ(rig.guard_module.attacksNow(), 1);
    rig.advance(5000);
    rig.run("guard off");   // written when watching stops
  }
  StatsRig after_restart(stats);
  std::string totals = after_restart.run("guard stats");
  EXPECT_NE(totals.find("watching 7s, attacks 1"), std::string::npos) << totals;
  EXPECT_NE(totals.find("totals: disconnect frames 14 (0 to all devices), repeats 0, alerts 1"), std::string::npos)
      << totals;
  // switching on and off again does not reset them
  after_restart.run("guard on");
  after_restart.advance(2000);
  after_restart.run("guard off");
  EXPECT_NE(after_restart.run("guard stats").find("disconnect frames 14"), std::string::npos);

  EXPECT_EQ(after_restart.run("guard stats reset"), "Guard counters reset");
  StatsRig after_reset(stats);
  totals = after_reset.run("guard stats");
  EXPECT_NE(totals.find("watching 0s, attacks 0"), std::string::npos) << totals;
  EXPECT_NE(totals.find("disconnect frames 0 (0 to all devices), repeats 0, alerts 0"), std::string::npos);
  EXPECT_EQ(after_reset.run("guard stats bogus"), "Usage: guard stats [reset]");
}

TEST(GuardStats, TheStatusShowsSinceWhenItCountsAndTheTotals) {
  MemoryStats stats;
  StatsRig rig(stats, DECEMBER_EVENING);
  rig.run("guard on");
  rig.advance(2000);
  rig.radio.hear(HOME, 3);
  rig.advance(1000);
  std::string status = rig.run("guard");
  EXPECT_NE(status.find("\ncounting since 2026-12-16 21:00 UTC, watching 3s, attacks 0\n"), std::string::npos)
      << status;
  EXPECT_NE(status.find("disconnect frames: 3 (0 to all devices), repeats: 0"), std::string::npos) << status;
}

TEST(GuardStats, ACountBegunWithoutTheClockGetsItsStartOnceTheClockIsSet) {
  MemoryStats stats;
  StatsRig rig(stats);   // the clock is not set
  rig.run("guard on");
  rig.advance(60000);
  EXPECT_NE(rig.run("guard").find("counting for 1m 00s (clock not set)"), std::string::npos) << rig.run("guard");
  rig.clock.epoch = DECEMBER_EVENING + 3600 + 30;   // the app sets it
  rig.advance(500);
  EXPECT_NE(rig.run("guard").find("counting since 2026-12-16 21:59 UTC"), std::string::npos) << rig.run("guard");
}

TEST(GuardStats, ACountFromAnEarlierRunWithoutTheClockIsDatedByTheTimeWatched) {
  MemoryStats stats;
  {
    StatsRig rig(stats);
    rig.run("guard on");
    rig.advance(120000);
    rig.run("guard off");
  }
  StatsRig after_restart(stats);
  EXPECT_NE(after_restart.run("guard stats").find("counting since: not known (clock not set), watching 2m 00s"),
            std::string::npos);
  after_restart.clock.epoch = DECEMBER_EVENING;
  after_restart.advance(500);
  // at least as long ago as it has watched
  EXPECT_NE(after_restart.run("guard stats").find("counting since before 2026-12-16 20:58 UTC"), std::string::npos)
      << after_restart.run("guard stats");
}

TEST(GuardStats, WrittenWhileWatchingAtTheIntervalNotOnEveryChange) {
  MemoryStats stats;
  StatsRig rig(stats);
  rig.run("guard on");
  int at_start = stats.saves;
  for (int i = 0; i < 50; i++) {   // something counted every second
    rig.radio.hear(HOME, 1);
    rig.advance(1000);
  }
  EXPECT_LE(stats.saves - at_start, 1);
  rig.advance(STATS_TEST_SAVE_MILLIS);
  EXPECT_GE(stats.saves - at_start, 1);
  EXPECT_EQ(stats.parts[det::STATS_PART_GUARD][guard::GUARD_TOTAL_FRAMES], 50u);
}

TEST(GuardStats, AStorageErrorIsShown) {
  MemoryStats stats;
  stats.can_save = false;
  StatsRig rig(stats);
  rig.run("guard on");
  rig.radio.hear(HOME, 2);
  rig.advance(STATS_TEST_SAVE_MILLIS + 1000);
  EXPECT_NE(rig.run("guard").find("counters NOT saved: storage error"), std::string::npos);
  EXPECT_EQ(rig.run("guard stats reset"), "Guard counters reset (NOT saved: storage error)");
}

TEST(GuardStats, TheCountersMoveWithTheWorkToTheOtherBoard) {
  MemoryStats stats;   // the record both boards work on (on the unit: its copy of the Heltec's)
  StatsRig heltec(stats);
  heltec.run("guard on");
  heltec.radio.hear(HOME, 5);
  heltec.advance(3000);
  heltec.guard_module.pause();   // a unit takes over: what was counted is written

  StatsRig unit(stats);
  unit.guard_module.resume(true);
  unit.advance(guard::GUARD_RESUME_DELAY_MILLIS + 500);
  unit.radio.hear(HOME, 4);
  unit.advance(1000);
  EXPECT_NE(unit.run("guard").find("disconnect frames: 9 (0 to all devices)"), std::string::npos) << unit.run("guard");
}

TEST(GuardLogEvents, TheBeginningAndTheEndOfAnAttackAreLogged) {
  MemoryStats stats;
  StatsRig rig(stats);
  rig.run("guard on");
  rig.advance(1000);
  rig.radio.hear(HOME, 14);
  rig.advance(1000);
  std::vector<LoggedEvent> begins = rig.log.ofKind(evlog::EVENT_BEGINS);
  ASSERT_EQ(begins.size(), 1u);
  EXPECT_EQ(begins[0].text, rig.sink.alerts()[0]);   // what the user was told
  EXPECT_LT(begins[0].age_millis, 1000u);
  EXPECT_TRUE(rig.log.ofKind(evlog::EVENT_OVER).empty());

  rig.advance(guard::ATTACK_MERGE_MILLIS + 1000);   // quiet: over, and no further burst came
  std::vector<LoggedEvent> overs = rig.log.ofKind(evlog::EVENT_OVER);
  ASSERT_EQ(overs.size(), 1u);
  EXPECT_EQ(overs[0].text.find("WIFI ATTACK over: deauth flood on 02:47:55:41:52:44"), 0u) << overs[0].text;
  // dated to its last frame, not to the summary
  EXPECT_GE(overs[0].age_millis, guard::ATTACK_MERGE_MILLIS);
  EXPECT_EQ(rig.guard_module.total(guard::GUARD_TOTAL_ATTACKS), 1u);
}

TEST(GuardLogEvents, AnAttackGoingOnWhenTheGuardIsSwitchedOffIsLoggedAsNotFollowedFurther) {
  MemoryStats stats;
  StatsRig rig(stats);
  rig.run("guard on");
  rig.advance(1000);
  rig.radio.hear(HOME, 14);
  rig.advance(1000);
  rig.run("guard off");
  ASSERT_EQ(rig.log.events.size(), 4u);
  EXPECT_EQ(rig.log.events[0].kind, evlog::EVENT_NOTE);
  EXPECT_EQ(rig.log.events[0].text, "Guard ON");
  EXPECT_EQ(rig.log.events[1].kind, evlog::EVENT_BEGINS);
  EXPECT_EQ(rig.log.events[2].kind, evlog::EVENT_INTERRUPTED);
  EXPECT_EQ(rig.log.events[2].text.find("WIFI ATTACK not followed further (guard off): deauth flood on 02:47:55:41:52:44"),
            0u)
      << rig.log.events[2].text;
  EXPECT_EQ(rig.log.events[3].text, "Guard OFF");
}

TEST(GuardLogEvents, AnAttackOverButNotSummedUpYetIsLoggedAsOverWhenTheWorkMoves) {
  MemoryStats stats;
  StatsRig rig(stats);
  rig.run("guard on");
  rig.advance(1000);
  rig.radio.hear(HOME, 14);
  rig.advance(guard::ATTACK_OVER_MILLIS + 5000);   // over; the summary waits for further bursts
  ASSERT_TRUE(rig.log.ofKind(evlog::EVENT_OVER).empty());
  rig.guard_module.pause();
  std::vector<LoggedEvent> overs = rig.log.ofKind(evlog::EVENT_OVER);
  ASSERT_EQ(overs.size(), 1u);
  EXPECT_EQ(overs[0].text.find("WIFI ATTACK over: deauth flood"), 0u);
  EXPECT_TRUE(rig.log.ofKind(evlog::EVENT_INTERRUPTED).empty());
}

TEST(GuardLogEvents, AnAttackHeldBackByTheAlertLimitIsLoggedFromItsFirstFrame) {
  MemoryStats stats;
  StatsRig rig(stats);
  cmdch::AlertBudget spent;
  for (int i = 0; i < cmdch::ALERTS_PER_MINUTE; i++) {
    spent.allow(rig.now);
  }
  rig.guard_module.shareAlertBudget(spent);
  rig.run("guard on");
  rig.advance(1000);
  rig.radio.hear(HOME, 14);
  rig.advance(guard::ATTACK_OVER_MILLIS + 1000);   // over before an alert could go out
  std::vector<LoggedEvent> begins = rig.log.ofKind(evlog::EVENT_BEGINS);
  ASSERT_EQ(begins.size(), 1u);
  EXPECT_GE(begins[0].age_millis, guard::ATTACK_OVER_MILLIS);
}

TEST(GuardLogEvents, AToolNearbyIsLoggedButNotCountedAsAnAttack) {
  MemoryStats stats;
  StatsRig rig(stats);
  rig.run("guard on");
  rig.advance(1000);
  rig.radio.hearPwnagotchi(rig.now, numbered(3), "pwny");
  rig.advance(1000);
  std::vector<LoggedEvent> begins = rig.log.ofKind(evlog::EVENT_BEGINS);
  ASSERT_EQ(begins.size(), 1u);
  EXPECT_EQ(begins[0].text.find("WIFI TOOL: "), 0u) << begins[0].text;
  EXPECT_EQ(rig.guard_module.total(guard::GUARD_TOTAL_ATTACKS), 0u);
  rig.run("guard off");
  std::vector<LoggedEvent> stopped = rig.log.ofKind(evlog::EVENT_INTERRUPTED);
  ASSERT_EQ(stopped.size(), 1u);
  EXPECT_EQ(stopped[0].text.find("WIFI TOOL not followed further (guard off): "), 0u) << stopped[0].text;
}

TEST(GuardLogEvents, ARestartOfAWatchedNetworkIsLogged) {
  WatchRig rig;
  RecordingLog log;
  rig.guard_module.attachEventLog(log);
  rig.watchHome();
  rig.advanceWithHome(20000);
  for (int i = 0; i < 240; i++) {   // the router came back with its clock at zero
    rig.radio.hearSighting(rig.now, HOME, "Home", guard::SECURITY_WPA2, 5000000, 6, -48);
    rig.radio.hearSighting(rig.now, REPEATER, "Home", guard::SECURITY_WPA2, REPEATER_CLOCK, 11, -70);
    rig.advance(500);
  }
  std::vector<LoggedEvent> restarts = log.ofKind(evlog::EVENT_RESTART);
  ASSERT_EQ(restarts.size(), 1u);
  EXPECT_EQ(restarts[0].text, "WIFI: watched network \"Home\" restarted (its transmitter 02:47:55:41:52:44 ch 6 started anew)");
  EXPECT_GE(restarts[0].age_millis, guard::RESTART_GATHER_MILLIS);
}

TEST(GuardLogEvents, TheAutostartIsNotedButTakingTheWorkOverIsNot) {
  MemoryStats stats;
  StatsRig rig(stats);
  rig.guard_module.resume(true);   // the work came from the other board
  rig.advance(guard::GUARD_RESUME_DELAY_MILLIS + 500);
  EXPECT_TRUE(rig.guard_module.isRunning());
  EXPECT_TRUE(rig.log.events.empty());
}
