#include <gtest/gtest.h>

#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "../../src/cmd_channel/CommandChannel.h"
#include "../../src/detector/DetectorModule.h"
#include "../test_remote_id/rid_test_vectors.h"

using cmdch::CommandChannel;
using det::DetectorModule;
using det::ScanCounters;
using det::Settings;

namespace {

typedef std::vector<uint8_t> Bytes;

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

class FakeBackend : public det::ScanBackend {
public:
  bool wifi_can_start = true;
  bool ble_can_start = true;
  bool wifi_on = false;
  bool ble_on = false;
  int wifi_starts = 0;
  int ble_starts = 0;
  int loops = 0;
  std::string ble_late_error;
  ScanCounters counters;
  std::deque<det::Frame> frames;   // what the radio "received"

  bool startWifi() override {
    if (!wifi_can_start) {
      return false;
    }
    wifi_on = true;
    wifi_starts++;
    return true;
  }
  void stopWifi() override { wifi_on = false; }
  bool startBle() override {
    if (!ble_can_start) {
      return false;
    }
    ble_on = true;
    ble_starts++;
    return true;
  }
  void stopBle() override { ble_on = false; }
  const char* wifiError() const override { return wifi_can_start ? "" : "WiFi is used for the app connection"; }
  const char* bleError() const override {
    return !ble_can_start ? "scan setup refused, code 259" : ble_late_error.c_str();
  }
  void loop(uint32_t) override { loops++; }
  void readCounters(ScanCounters& dest) const override { dest = counters; }
  bool pollFrame(det::Frame& dest) override {
    if (frames.empty()) {
      return false;
    }
    dest = frames.front();
    frames.pop_front();
    return true;
  }

  // A beacon or probe response of a WiFi network: the transmitter address is in the frame.
  // 'channel' is where the radio was listening when it arrived.
  void receiveNetwork(const Bytes& data, int8_t rssi = -61, uint8_t channel = 6) {
    det::Frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.transport = det::TRANSPORT_WIFI;
    frame.rssi = rssi;
    frame.channel = channel;
    memcpy(frame.address, &data[10], 6);
    frame.len = (uint16_t)data.size();
    memcpy(frame.data, data.data(), data.size());
    frames.push_back(frame);
  }

  void receive(uint8_t transport, const Bytes& data, uint8_t last_address_byte = 0xDC, int8_t rssi = -61,
               uint8_t channel = 6) {
    det::Frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.transport = transport;
    frame.rssi = rssi;
    frame.channel = transport == det::TRANSPORT_WIFI ? channel : 0;
    const uint8_t address[6] = { 0x02, 0x45, 0x6D, 0xFF, 0xDD, last_address_byte };
    memcpy(frame.address, address, 6);
    frame.len = (uint16_t)data.size();
    memcpy(frame.data, data.data(), data.size());
    frames.push_back(frame);
  }
};

class FakeStore : public det::SettingsStore {
public:
  bool has_data = false;
  bool can_save = true;
  int saves = 0;
  Settings stored;

  bool load(Settings& dest) override {
    if (!has_data) {
      return false;
    }
    dest = stored;
    return true;
  }
  bool save(const Settings& src) override {
    if (!can_save) {
      return false;
    }
    stored = src;
    has_data = true;
    saves++;
    return true;
  }

  bool has_ignore_list = false;
  det::IgnoreList stored_ignore_list;

  bool loadIgnoreList(det::IgnoreList& dest) override {
    if (!has_ignore_list) {
      return false;
    }
    dest = stored_ignore_list;
    return true;
  }
  bool saveIgnoreList(const det::IgnoreList& src) override {
    if (!can_save) {
      return false;
    }
    stored_ignore_list = src;
    has_ignore_list = true;
    return true;
  }

  Bytes stored_log;   // empty: nothing stored
  int log_saves = 0;

  size_t loadLog(uint8_t* dest, size_t max_len) override {
    size_t len = stored_log.size() < max_len ? stored_log.size() : max_len;
    if (len > 0) {
      memcpy(dest, stored_log.data(), len);
    }
    return len;
  }
  bool saveLog(const uint8_t* src, size_t len) override {
    if (!can_save) {
      return false;
    }
    stored_log.assign(src, src + len);
    log_saves++;
    return true;
  }

  bool damaged = false;   // a stored file failed its checksum

  bool damagedDataFound() const override { return damaged; }
};

class FakePosition : public det::PositionSource {
public:
  det::Position position = { false, 0, 0 };

  det::Position ownPosition() override { return position; }

  void set(int32_t lat_e7, int32_t lon_e7) { position = { true, lat_e7, lon_e7 }; }
};

// The firmware's clock: 0 while it has not been set.
class FakeClock : public det::TimeSource {
public:
  uint32_t epoch = 0;

  uint32_t epochSeconds() override { return epoch; }
};

const uint32_t SOME_MORNING = 1796290000;   // a moment in December 2026

/* ------------------------------ frames of made-up drones ------------------------------ */

const char SAMPLE_ID[] = "TEST1234567890ABCDEF";
const size_t BLE_MESSAGE_OFFSET = 6;   // element length, type, UUID (2), application code, counter

template <size_t N>
Bytes bytes(const uint8_t (&data)[N]) {
  return Bytes(data, data + N);
}

// Any frame of the sample drone, with its 20-character identifier replaced.
Bytes withId(Bytes frame, const std::string& id) {
  std::string padded = id;
  padded.resize(20, '\0');
  for (size_t i = 0; i + 20 <= frame.size(); i++) {
    if (memcmp(&frame[i], SAMPLE_ID, 20) == 0) {
      memcpy(&frame[i], padded.data(), 20);
      return frame;
    }
  }
  ADD_FAILURE() << "sample identifier not found in the frame";
  return frame;
}

Bytes bleBasicId(const std::string& id = SAMPLE_ID) {
  return withId(bytes(rid_vectors::S1_BLE_BASIC_SERIAL), id);
}

Bytes bleLocation(int32_t lat_e7 = rid_vectors::S1_LAT_E7, int32_t lon_e7 = rid_vectors::S1_LON_E7) {
  Bytes frame = bytes(rid_vectors::S1_BLE_LOCATION);
  memcpy(&frame[BLE_MESSAGE_OFFSET + 5], &lat_e7, 4);
  memcpy(&frame[BLE_MESSAGE_OFFSET + 9], &lon_e7, 4);
  return frame;
}

Bytes wifiBeacon(const std::string& id = SAMPLE_ID) {
  return withId(bytes(rid_vectors::S1_WIFI_BEACON), id);
}

/* ------------------------------ frames of made-up networks ------------------------------ */

struct Address {
  uint8_t bytes[6];
};

const Address PHONE_HOTSPOT = { { 0x02, 0x11, 0x22, 0x33, 0x44, 0x55 } };   // no maker: a private address
const Address DJI_DEVICE = { { 0x60, 0x60, 0x1F, 0x5A, 0x3F, 0x21 } };
const Address PARROT_DEVICE = { { 0xA0, 0x14, 0x3D, 0x01, 0x02, 0x03 } };
const uint8_t SUBTYPE_BEACON = 0x80;
const uint8_t SUBTYPE_PROBE_RESPONSE = 0x50;

// What an access point sends: header, fixed fields, then elements. The name comes first.
// 'channel' is the channel the network says it is on; 0 leaves that element out.
Bytes networkFrame(const std::string& name, const Address& address = PHONE_HOTSPOT,
                   uint8_t frame_control = SUBTYPE_BEACON, uint8_t channel = 6) {
  Bytes frame = { frame_control, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
  frame.insert(frame.end(), address.bytes, address.bytes + 6);   // from
  frame.insert(frame.end(), address.bytes, address.bytes + 6);   // network address
  frame.insert(frame.end(), { 0x10, 0x00 });                     // sequence
  frame.insert(frame.end(), { 0, 0, 0, 0, 0, 0, 0, 0, 0x64, 0x00, 0x01, 0x04 });
  frame.push_back(0x00);
  frame.push_back((uint8_t)name.size());
  frame.insert(frame.end(), name.begin(), name.end());
  frame.insert(frame.end(), { 0x01, 0x04, 0x82, 0x84, 0x8B, 0x96 });   // rates
  if (channel != 0) {
    frame.insert(frame.end(), { 0x03, 0x01, channel });
  }
  return frame;
}

bool readsAs(const Bytes& frame, det::Network& network) {
  return det::readNetwork(frame.data(), frame.size(), network);
}

// "" when the network would not be reported; otherwise the label of the match.
std::string matchLabel(const std::string& name, const Address& address = PHONE_HOTSPOT) {
  det::Network network;
  det::DroneMatch match;
  if (!readsAs(networkFrame(name, address), network) || !det::matchDroneNetwork(network, match)) {
    return "";
  }
  return match.label;
}

// Our own position for the tests with distances: 298 m south of the sample drone.
const int32_t OWN_LAT_E7 = 522270000;
const int32_t OWN_LON_E7 = 210122287;

// A module wired to a command channel, as in the firmware. The constructor runs the
// first main loop pass, which is when the firmware's boot timers start.
struct Rig {
  CaptureSink sink;
  FakeBackend backend;
  FakeStore& store;
  FakePosition position;
  FakeClock clock;
  std::vector<det::Track> tracks;
  std::vector<det::LogEntry> log;
  det::Tracker tracker;
  DetectorModule detector;
  CommandChannel channel;
  uint32_t now;
  uint32_t clock_millis = 0;   // the part of a second the clock has run since its last tick

  explicit Rig(FakeStore& shared_store, uint32_t boot_time = 1000)
      : store(shared_store), tracks(det::TRACK_CAPACITY), log(det::LOG_CAPACITY),
        tracker(tracks.data(), det::TRACK_CAPACITY, log.data(), det::LOG_CAPACITY),
        detector(backend, shared_store, tracker, position, clock), channel(sink, 154), now(boot_time) {
    detector.begin();
    channel.addModule(&detector);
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
    now += millis;
    if (clock.epoch != 0) {   // a clock that has been set keeps running
      clock_millis += millis;
      clock.epoch += clock_millis / 1000;
      clock_millis %= 1000;
    }
    channel.loop(now);
  }

  // Lets time pass in small steps, as the main loop does.
  void wait(uint32_t millis, uint32_t step = 500) {
    for (uint32_t passed = 0; passed < millis; passed += step) {
      advance(step);
    }
  }

  // A network keeps sending its beacons for a while; the radio side passes on one a second.
  void hearNetworkFor(uint32_t millis, const Bytes& frame, int8_t rssi = -61) {
    for (uint32_t passed = 0; passed < millis; passed += 1000) {
      backend.receiveNetwork(frame, rssi);
      advance(1000);
    }
  }

  // The sample drone keeps transmitting over WiFi for a while.
  void hearBeaconFor(uint32_t millis, const std::string& id = SAMPLE_ID, uint8_t address = 0xDC) {
    for (uint32_t passed = 0; passed < millis; passed += 1000) {
      backend.receive(det::TRANSPORT_WIFI, wifiBeacon(id), address);
      advance(1000);
    }
  }
};

}  // namespace

/* ------------------------------------ stage A: control ------------------------------------ */

TEST(Detector, IsOffAfterBootByDefault) {
  FakeStore store;
  Rig rig(store);

  rig.advance(60000);
  EXPECT_FALSE(rig.detector.isRunning());
  EXPECT_FALSE(rig.backend.wifi_on);
  EXPECT_FALSE(rig.backend.ble_on);
  EXPECT_EQ(rig.run("det"), "detect OFF, autostart off\nradios: wifi on, ble on | updates: 60 s");
  EXPECT_TRUE(rig.sink.messages.size() == 1);   // nothing unsolicited
}

TEST(Detector, OnStartsBothRadiosAndOffStopsThem) {
  FakeStore store;
  Rig rig(store);

  EXPECT_EQ(rig.run("det on"), "Detect ON: wifi scanning, ble scanning");
  EXPECT_TRUE(rig.backend.wifi_on);
  EXPECT_TRUE(rig.backend.ble_on);

  EXPECT_EQ(rig.run("det on"), "Detect is already ON");
  EXPECT_EQ(rig.backend.wifi_starts, 1);

  EXPECT_EQ(rig.run("det off"), "Detect OFF");
  EXPECT_FALSE(rig.backend.wifi_on);
  EXPECT_FALSE(rig.backend.ble_on);
  EXPECT_EQ(rig.run("det off"), "Detect is already OFF");
}

TEST(Detector, OnIsNotStored) {
  FakeStore store;
  {
    Rig rig(store);
    rig.run("det on");
    EXPECT_EQ(store.saves, 0);
  }
  Rig after_reboot(store);
  after_reboot.advance(60000);
  EXPECT_FALSE(after_reboot.detector.isRunning());
}

TEST(Detector, WifiBusyStillScansBluetoothAndSaysWhy) {
  FakeStore store;
  Rig rig(store);
  rig.backend.wifi_can_start = false;

  EXPECT_EQ(rig.run("det on"),
            "Detect ON: wifi unavailable (WiFi is used for the app connection), ble scanning");
  EXPECT_TRUE(rig.detector.isRunning());
  EXPECT_TRUE(rig.backend.ble_on);

  std::string status = rig.run("det");
  EXPECT_NE(status.find("wifi: unavailable (WiFi is used for the app connection)"), std::string::npos);
  EXPECT_NE(status.find("ble: 0 adverts"), std::string::npos);
}

TEST(Detector, NothingStartsWhenBothRadiosFail) {
  FakeStore store;
  Rig rig(store);
  rig.backend.wifi_can_start = false;
  rig.backend.ble_can_start = false;

  std::string answer = rig.run("det on");
  EXPECT_EQ(answer.rfind("Detect NOT started: ", 0), 0u);
  EXPECT_FALSE(rig.detector.isRunning());
  EXPECT_EQ(rig.run("det").rfind("detect OFF", 0), 0u);
}

TEST(Detector, AutostartIsStoredAndStartsAfterTheDelay) {
  FakeStore store;
  {
    Rig rig(store);
    EXPECT_EQ(rig.run("det autostart on"), "Autostart on");
    EXPECT_EQ(store.saves, 1);
    EXPECT_FALSE(rig.detector.isRunning());   // the setting is about the next boot
  }

  Rig after_reboot(store);
  after_reboot.advance(det::AUTOSTART_DELAY_MILLIS - 100);
  EXPECT_FALSE(after_reboot.detector.isRunning());

  after_reboot.advance(200);
  EXPECT_TRUE(after_reboot.detector.isRunning());
  ASSERT_EQ(after_reboot.sink.messages.size(), 1u);
  EXPECT_TRUE(after_reboot.sink.messages[0].is_alert);
  EXPECT_EQ(after_reboot.sink.messages[0].text, "Detect started after reboot: wifi scanning, ble scanning");
  EXPECT_EQ(after_reboot.run("det").rfind("detect ON, autostart on, running ", 0), 0u);

  EXPECT_EQ(after_reboot.run("det autostart off"), "Autostart off");
  Rig third_boot(store);
  third_boot.advance(60000);
  EXPECT_FALSE(third_boot.detector.isRunning());
}

TEST(Detector, AutostartFailureIsReportedOnce) {
  FakeStore store;
  store.has_data = true;
  store.stored.autostart = true;
  Rig rig(store);
  rig.backend.wifi_can_start = false;
  rig.backend.ble_can_start = false;

  rig.advance(det::AUTOSTART_DELAY_MILLIS + 100);
  rig.advance(60000);
  ASSERT_EQ(rig.sink.messages.size(), 1u);
  EXPECT_EQ(rig.sink.messages[0].text.rfind("Detect autostart FAILED: ", 0), 0u);
}

TEST(Detector, ManualOffBeforeTheDelayCancelsAutostart) {
  FakeStore store;
  store.has_data = true;
  store.stored.autostart = true;
  Rig rig(store);

  rig.run("det off");
  rig.advance(60000);
  EXPECT_FALSE(rig.detector.isRunning());
}

TEST(Detector, AutostartWorksAcrossMillisWrapAround) {
  FakeStore store;
  store.has_data = true;
  store.stored.autostart = true;
  Rig rig(store, 0xFFFFFFFFu - 3000);   // boots shortly before the 32-bit counter wraps

  rig.advance(det::AUTOSTART_DELAY_MILLIS - 100);
  EXPECT_FALSE(rig.detector.isRunning());
  rig.advance(200);
  EXPECT_TRUE(rig.detector.isRunning());
}

TEST(Detector, RadioChoiceIsStoredAndAppliedWhileRunning) {
  FakeStore store;
  {
    Rig rig(store);
    rig.run("det on");

    EXPECT_EQ(rig.run("det wifi off"), "wifi off. Now: wifi off, ble scanning");
    EXPECT_FALSE(rig.backend.wifi_on);
    EXPECT_TRUE(rig.backend.ble_on);
    EXPECT_TRUE(store.stored.ble_enabled);
    EXPECT_FALSE(store.stored.wifi_enabled);

    EXPECT_EQ(rig.run("det ble off"), "At least one of wifi/ble must stay on. Use 'det off' to stop.");
    EXPECT_TRUE(rig.backend.ble_on);

    EXPECT_EQ(rig.run("det wifi on"), "wifi on. Now: wifi scanning, ble scanning");
    EXPECT_TRUE(rig.backend.wifi_on);
    rig.run("det ble off");
  }

  Rig after_reboot(store);
  EXPECT_EQ(after_reboot.run("det"), "detect OFF, autostart off\nradios: wifi on, ble off | updates: 60 s");
  EXPECT_EQ(after_reboot.run("det on"), "Detect ON: wifi scanning, ble off");
  EXPECT_FALSE(after_reboot.backend.ble_on);
}

TEST(Detector, StorageFailureIsVisible) {
  FakeStore store;
  Rig rig(store);
  store.can_save = false;

  EXPECT_EQ(rig.run("det autostart on"), "Autostart on (NOT saved: storage error)");
}

TEST(DetectorFormat, AppendTextNeverLeavesItsBuffer) {
  char buffer[12];
  memset(buffer, '#', sizeof(buffer));
  char guard_after = '!';   // (the sanitizer watches the real boundary; this documents the intent)

  size_t used = det::appendText(buffer, sizeof(buffer), 0, "abc");
  EXPECT_EQ(used, 3u);
  EXPECT_STREQ(buffer, "abc");

  used = det::appendText(buffer, sizeof(buffer), used, "-%d", 42);
  EXPECT_EQ(used, 6u);
  EXPECT_STREQ(buffer, "abc-42");

  // more than fits: cut off, terminated, and the length says what is really there
  used = det::appendText(buffer, sizeof(buffer), used, " %s", "a long tail that cannot fit");
  EXPECT_EQ(used, sizeof(buffer) - 1);
  EXPECT_STREQ(buffer, "abc-42 a lo");

  // a full buffer stays as it is, however often more is added
  used = det::appendText(buffer, sizeof(buffer), used, "more");
  EXPECT_EQ(used, sizeof(buffer) - 1);
  EXPECT_STREQ(buffer, "abc-42 a lo");

  // a length beyond the buffer (a caller's mistake) cannot do harm either
  used = det::appendText(buffer, sizeof(buffer), 500, "x");
  EXPECT_EQ(used, sizeof(buffer) - 1);
  EXPECT_EQ(strlen(buffer), sizeof(buffer) - 1);

  EXPECT_EQ(det::appendText(buffer, 0, 0, "x"), 0u);
  EXPECT_EQ(guard_after, '!');
}

TEST(Detector, DamagedStoredFileIsMentionedInTheStatus) {
  FakeStore store;
  Rig rig(store);
  EXPECT_EQ(rig.run("det").find("storage:"), std::string::npos);

  store.damaged = true;
  EXPECT_NE(rig.run("det").find("\nstorage: a damaged file was ignored"), std::string::npos);   // detection off
  rig.run("det on");
  EXPECT_NE(rig.run("det").find("\nstorage: a damaged file was ignored"), std::string::npos);   // and on
}

TEST(Detector, StatusShowsCountersAndRates) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.advance(det::RATE_WINDOW_MILLIS);          // first window: nothing received
  rig.backend.counters.wifi_frames = 1500;
  rig.backend.counters.wifi_beacons = 900;
  rig.backend.counters.ble_adverts = 250;
  rig.advance(det::RATE_WINDOW_MILLIS);          // second window: 5 s

  EXPECT_EQ(rig.run("det"),
            "detect ON, autostart off, running 10s\ncounting for 10s (clock not set), detecting 10s\n"
            "wifi: 1500 frames, 900 beacons, 300/s\n"
            "ble: 250 adverts, 50/s\n"
            "rid: 0 decoded, 0 rejected\n"
            "now: 0 drones | alerts: 0");
  EXPECT_GT(rig.backend.loops, 0);
}

TEST(Detector, ARadioForBothBandsTellsHowMuchCameFromTheUpperOne) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");
  rig.backend.counters.wifi_frames = 1500;
  rig.backend.counters.wifi_beacons = 900;
  EXPECT_EQ(rig.run("det").find("5 GHz"), std::string::npos) << "a radio for 2.4 GHz only says nothing of it";

  rig.backend.counters.wifi_5ghz = true;
  rig.backend.counters.wifi_frames_5ghz = 120;
  EXPECT_NE(rig.run("det").find("wifi: 1500 frames, 900 beacons, 0/s\nwifi 5 GHz: 120 frames\n"), std::string::npos);
}

TEST(Detector, LateBluetoothErrorShowsInStatus) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");
  rig.backend.ble_late_error = "scan start failed, code 3";

  EXPECT_NE(rig.run("det").find("ble: unavailable (scan start failed, code 3)"), std::string::npos);
}

TEST(Detector, ChannelCountsAreListed) {
  FakeStore store;
  Rig rig(store);
  EXPECT_EQ(rig.run("det ch"), "WiFi scan is not running");

  rig.run("det on");
  for (int i = 0; i < det::WIFI_CHANNEL_COUNT; i++) {
    rig.backend.counters.wifi_per_channel[i] = i * 1500;
  }
  std::string answer = rig.run("det ch");
  EXPECT_EQ(answer.rfind("wifi frames by channel: 1:0 2:1500 3:3000", 0), 0u);
  EXPECT_NE(answer.find(" 7:9000 8:10k "), std::string::npos);
  EXPECT_NE(answer.find(" 13:18k"), std::string::npos);

  for (int i = 0; i < det::WIFI_CHANNEL_COUNT; i++) {
    rig.backend.counters.wifi_per_channel[i] = 0xFFFFFFFFu;   // widest possible values
  }
  answer = rig.run("det ch");
  EXPECT_NE(answer.find(" 13:4294M"), std::string::npos);
  EXPECT_EQ(answer.find('\n'), std::string::npos);   // one message
}

TEST(Detector, StatusShowsHowFullTheFrameQueueHasBeen) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");
  EXPECT_EQ(rig.run("det").find("queue"), std::string::npos);   // this radio side does not report it

  rig.backend.counters.queue_capacity = 256;
  rig.backend.counters.queue_peak = 37;
  EXPECT_NE(rig.run("det").find("\nqueue: peak 37 of 256"), std::string::npos);
  EXPECT_EQ(rig.run("det").find("dropped"), std::string::npos);

  rig.backend.counters.queue_peak = 256;
  rig.backend.counters.dropped_frames = 41;
  EXPECT_NE(rig.run("det").find("\nqueue: peak 256 of 256, dropped 41 frames"), std::string::npos);
}

TEST(Detector, CommandParsingIsForgiving) {
  FakeStore store;
  Rig rig(store);

  EXPECT_EQ(rig.run("Det  ON "), "Detect ON: wifi scanning, ble scanning");
  EXPECT_EQ(rig.run("/det Autostart ON"), "Autostart on");
  EXPECT_EQ(rig.run("det autostart"), "Usage: det autostart on|off");
  EXPECT_EQ(rig.run("det autostart maybe"), "Usage: det autostart on|off");
  EXPECT_EQ(rig.run("det frobnicate"),
            "Usage: det [on|off|list|log|ch|stats|selftest] | det autostart|wifi|ble|possible on|off | "
            "det update <s>|off | det ignore [n|clear] | det log [all|clear]");
  EXPECT_EQ(rig.run("detect"), "Unknown command 'detect'. Send 'help'.");
}

TEST(Detector, HelpListsTheCommands) {
  FakeStore store;
  Rig rig(store);

  std::string help = rig.run("help");
  EXPECT_NE(help.find("det - detection state; det on|off"), std::string::npos);
  EXPECT_NE(help.find("det list [n] - drones heard now"), std::string::npos);
  EXPECT_NE(help.find("det log [all|clear] - past detections"), std::string::npos);
  EXPECT_NE(help.find("det autostart on|off; det update <s>|off"), std::string::npos);
}

/* ------------------------------ stage C: alerts for new drones ------------------------------ */

TEST(DetectorAlerts, WifiDroneIsAnnouncedAtOnceWithEverythingItSent) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon());
  rig.advance(100);

  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "DRONE TEST1234567890ABCDEF (RID WiFi) rssi -61\n"
            "drone 52.22968,21.01223 height 85 m, 12.5 m/s\n"
            "takeoff 52.23100,21.00500");
  EXPECT_EQ(rig.detector.alertsSent(), 1u);

  rig.hearBeaconFor(10000);   // it stays: no second announcement
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
}

TEST(DetectorAlerts, DistanceAndDirectionWhenOwnPositionIsKnown) {
  FakeStore store;
  Rig rig(store);
  rig.position.set(OWN_LAT_E7, OWN_LON_E7);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon());
  rig.advance(100);

  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "DRONE TEST1234567890ABCDEF (RID WiFi) rssi -61\n"
            "drone 52.22968,21.01223 height 85 m, 12.5 m/s\n"
            "300 m N (0\xC2\xB0) of you | takeoff 660 m NW (312\xC2\xB0)");
}

TEST(DetectorAlerts, BluetoothAlertWaitsForIdentifierAndPosition) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_BLE, bleLocation());   // position first, nobody knows whose
  rig.advance(300);
  EXPECT_TRUE(rig.sink.alerts().empty());

  rig.backend.receive(det::TRANSPORT_BLE, bleBasicId());
  rig.advance(300);
  EXPECT_TRUE(rig.sink.alerts().empty());                   // the pilot's position may still come

  rig.backend.receive(det::TRANSPORT_BLE, bytes(rid_vectors::S1_BLE_SYSTEM));
  rig.advance(300);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "DRONE TEST1234567890ABCDEF (RID BLE) rssi -61\n"
            "drone 52.22968,21.01223 height 85 m, 12.5 m/s\n"
            "takeoff 52.23100,21.00500");
}

TEST(DetectorAlerts, BluetoothAlertDoesNotWaitForeverForThePilotPosition) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_BLE, bleBasicId());
  rig.backend.receive(det::TRANSPORT_BLE, bleLocation());
  rig.wait(det::ANNOUNCE_COMPLETE_MILLIS - 500);
  EXPECT_TRUE(rig.sink.alerts().empty());

  rig.wait(1000);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "DRONE TEST1234567890ABCDEF (RID BLE) rssi -61\n"
            "drone 52.22968,21.01223 height 85 m, 12.5 m/s");
}

TEST(DetectorAlerts, IdentifierWithoutPositionIsAnnouncedAfterAShortWait) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_BLE, bleBasicId());
  rig.wait(det::ANNOUNCE_WITH_ID_MILLIS - 500);
  EXPECT_TRUE(rig.sink.alerts().empty());

  rig.wait(1000);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "DRONE TEST1234567890ABCDEF (RID BLE) rssi -61");
}

TEST(DetectorAlerts, DroneThatNeverSendsAnIdentifierIsStillAnnounced) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_BLE, bleLocation(), 0xA7);
  rig.wait(det::ANNOUNCE_ANYWAY_MILLIS - 500);
  EXPECT_TRUE(rig.sink.alerts().empty());

  rig.wait(1000);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0],
            "DRONE noID-FFDDA7 (RID BLE) rssi -61\n"
            "drone 52.22968,21.01223 height 85 m, 12.5 m/s");
}

TEST(DetectorAlerts, DamagedFramesAreCountedAndCauseNothing) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_BLE, bleLocation(950000000, 0));   // 95 degrees north
  rig.wait(10000);

  EXPECT_EQ(rig.detector.decodedFrames(), 0u);
  EXPECT_EQ(rig.detector.rejectedFrames(), 1u);
  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_EQ(rig.tracker.visibleCount(), 0);
  EXPECT_NE(rig.run("det").find("rid: 0 decoded, 1 rejected"), std::string::npos);
}

/* ------------------------- one drone, several transmitters (R-06) ------------------------- */

TEST(DetectorTracking, WifiAndBluetoothOfOneDroneAreOneObject) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon(), 0x40);
  rig.advance(100);
  rig.backend.receive(det::TRANSPORT_BLE, bleLocation(), 0x41);    // its Bluetooth radio: other address
  rig.advance(100);
  EXPECT_EQ(rig.tracker.visibleCount(), 2);                        // not yet known to be the same drone

  rig.backend.receive(det::TRANSPORT_BLE, bleBasicId(), 0x41);
  rig.advance(100);
  EXPECT_EQ(rig.tracker.visibleCount(), 1);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);                         // announced once, by the WiFi frame

  EXPECT_EQ(rig.run("det list"), "1. TEST1234567890ABCDEF height 85 m, rssi -61, 0s ago");
  std::string details = rig.run("det list 1");
  EXPECT_NE(details.find("RID WiFi+BLE ch 6"), std::string::npos);

  rig.backend.receive(det::TRANSPORT_BLE, bleLocation(), 0x41);    // later frames of either radio
  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon(), 0x40);
  rig.advance(100);
  EXPECT_EQ(rig.tracker.visibleCount(), 1);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
}

TEST(DetectorTracking, AnnouncedWithoutIdentifierThenRecognised) {
  // Bluetooth position frames only: announced as "noID". Then the identifier arrives.
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_BLE, bleLocation(), 0x41);
  rig.wait(det::ANNOUNCE_ANYWAY_MILLIS + 500);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0].rfind("DRONE noID-FFDD41", 0), 0u);

  rig.backend.receive(det::TRANSPORT_BLE, bleBasicId(), 0x41);
  rig.advance(100);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);   // same drone: no second "new drone" alert
  EXPECT_EQ(rig.run("det list"), "1. TEST1234567890ABCDEF height 85 m, rssi -61, 0s ago");
  EXPECT_EQ(rig.tracker.logCount(), 1);
  EXPECT_NE(rig.run("det log").find("TEST1234567890ABCDEF, still here"), std::string::npos);
}

TEST(DetectorTracking, TwoDronesAreKeptApart) {
  FakeStore store;
  Rig rig(store);
  rig.position.set(OWN_LAT_E7, OWN_LON_E7);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon("TEST-ALPHA"), 0x01, -55);
  rig.backend.receive(det::TRANSPORT_BLE, bleBasicId("TEST-BRAVO"), 0x02, -80);
  rig.backend.receive(det::TRANSPORT_BLE, bleLocation(522290000, 210200000), 0x02, -80);
  rig.advance(100);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);          // the WiFi drone at once ...
  rig.advance(det::ANNOUNCE_COMPLETE_MILLIS);       // ... the Bluetooth one after the short wait

  EXPECT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.run("det list"),
            "1. TEST-ALPHA 300 m N (0\xC2\xB0), height 85 m, rssi -55, 2s ago\n"
            "2. TEST-BRAVO 570 m NE (67\xC2\xB0), height 85 m, rssi -80, 2s ago");
  EXPECT_NE(rig.run("det").find("now: 2 drones | alerts: 2"), std::string::npos);
}

/* ------------------------------ updates, loss, rate limit ------------------------------ */

TEST(DetectorAlerts, UpdatesComeAtTheConfiguredIntervalWhileTheDroneStays) {
  FakeStore store;
  Rig rig(store);
  rig.position.set(OWN_LAT_E7, OWN_LON_E7);
  rig.run("det on");

  rig.hearBeaconFor(59000);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);          // only the announcement so far

  rig.hearBeaconFor(3000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1], "DRONE TEST1234567890ABCDEF: 300 m N (0\xC2\xB0), height 85 m, rssi -61");

  rig.hearBeaconFor(60000);
  EXPECT_EQ(rig.sink.alerts().size(), 3u);
}

TEST(DetectorAlerts, UpdateIntervalIsASettingAndCanBeSwitchedOff) {
  FakeStore store;
  {
    Rig rig(store);
    EXPECT_EQ(rig.run("det update 20"), "Updates every 20 s");
    EXPECT_EQ(store.stored.update_secs, 20);
    rig.run("det on");
    rig.hearBeaconFor(45000);
    EXPECT_EQ(rig.sink.alerts().size(), 3u);        // announcement, then after 20 s and 40 s
    EXPECT_EQ(rig.sink.alerts()[1], "DRONE TEST1234567890ABCDEF: 52.22968,21.01223 height 85 m, rssi -61");

    EXPECT_EQ(rig.run("det update off"), "Updates off");
    rig.hearBeaconFor(120000);
    EXPECT_EQ(rig.sink.alerts().size(), 3u);

    EXPECT_EQ(rig.run("det update 5"), "Usage: det update <10-3600 seconds>|off");
    EXPECT_EQ(rig.run("det update"), "Usage: det update <10-3600 seconds>|off");
    EXPECT_EQ(rig.run("det update soon"), "Usage: det update <10-3600 seconds>|off");
  }
  Rig after_reboot(store);
  EXPECT_EQ(after_reboot.run("det"), "detect OFF, autostart off\nradios: wifi on, ble on | updates: off");
}

TEST(DetectorAlerts, DroneThatGoesSilentIsReportedLost) {
  FakeStore store;
  Rig rig(store);
  rig.position.set(OWN_LAT_E7, OWN_LON_E7);
  rig.run("det update off");
  rig.run("det on");

  rig.hearBeaconFor(30000);
  rig.wait(det::LOST_AFTER_MILLIS - 2000);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.tracker.visibleCount(), 1);

  rig.wait(3000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1], "DRONE TEST1234567890ABCDEF lost after 29s, closest 300 m");
  EXPECT_EQ(rig.tracker.visibleCount(), 0);
  EXPECT_EQ(rig.run("det list"), "No drones heard now");

  rig.hearBeaconFor(2000);                          // it comes back: a new detection
  EXPECT_EQ(rig.sink.alerts().size(), 3u);
  EXPECT_EQ(rig.tracker.logCount(), 2);
}

TEST(DetectorAlerts, NoMoreThanSixAlertsPerMinute) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");

  for (int i = 0; i < 8; i++) {                     // eight drones show up together
    rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon("TEST-SWARM-" + std::to_string(i)), (uint8_t)i);
  }
  rig.advance(100);
  EXPECT_EQ(rig.tracker.visibleCount(), 8);
  EXPECT_EQ(rig.sink.alerts().size(), (size_t)det::ALERTS_PER_MINUTE);

  for (int second = 0; second < 55; second++) {     // they stay; still inside the same minute
    for (int i = 0; i < 8; i++) {
      rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon("TEST-SWARM-" + std::to_string(i)), (uint8_t)i);
    }
    rig.advance(1000);
  }
  EXPECT_EQ(rig.sink.alerts().size(), (size_t)det::ALERTS_PER_MINUTE);

  rig.wait(6000);                                   // the minute is over: the held-back ones go out
  EXPECT_EQ(rig.sink.alerts().size(), 8u);
  EXPECT_NE(rig.sink.alerts()[7].find("TEST-SWARM-7"), std::string::npos);
}

TEST(DetectorTracking, FullTableKeepsTheStrongestSignals) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");

  for (int i = 0; i < det::TRACK_CAPACITY; i++) {
    rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon("TEST-FULL-" + std::to_string(i)), (uint8_t)i,
                        (int8_t)(-60 - i));         // -60 ... -67 dBm
  }
  rig.advance(100);
  EXPECT_EQ(rig.tracker.visibleCount(), det::TRACK_CAPACITY);

  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon("TEST-WEAK"), 0x50, -90);
  rig.advance(100);
  EXPECT_EQ(rig.tracker.visibleCount(), det::TRACK_CAPACITY);
  EXPECT_EQ(rig.tracker.ignoredFrames(), 1u);
  EXPECT_NE(rig.run("det").find("table full: 1 frames ignored"), std::string::npos);
  EXPECT_EQ(rig.run("det list").find("TEST-WEAK"), std::string::npos);

  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon("TEST-STRONG"), 0x51, -40);
  rig.advance(100);
  std::string list = rig.run("det list");
  EXPECT_NE(list.find("TEST-STRONG"), std::string::npos);
  EXPECT_EQ(list.find("TEST-FULL-7"), std::string::npos);   // the weakest one made room
  EXPECT_EQ(rig.tracker.evictedTracks(), 1u);
}

TEST(DetectorTracking, SwitchingOffForgetsDronesWithoutLostAlerts) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");
  rig.hearBeaconFor(5000);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);

  rig.run("det off");
  rig.wait(det::LOST_AFTER_MILLIS + 5000);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.run("det list"), "No drones: detection is OFF");
  EXPECT_NE(rig.run("det log").find("TEST1234567890ABCDEF for 4s"), std::string::npos);   // the log remembers
}

TEST(DetectorTracking, FramesAreNotFetchedWhileDetectionIsOff) {
  FakeStore store;
  Rig rig(store);
  rig.backend.receive(det::TRANSPORT_BLE, bleLocation());
  rig.advance(1000);
  EXPECT_EQ(rig.detector.decodedFrames(), 0u);
  EXPECT_EQ(rig.backend.frames.size(), 1u);
}

TEST(DetectorTracking, ABurstIsWorkedOffOverSeveralPasses) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");
  for (int i = 0; i < 3 * det::MAX_FRAMES_PER_PASS; i++) {
    rig.backend.receive(det::TRANSPORT_BLE, bleLocation());
  }

  rig.advance(10);
  EXPECT_EQ(rig.detector.decodedFrames(), (uint32_t)det::MAX_FRAMES_PER_PASS);   // the main loop stays responsive
  rig.advance(10);
  rig.advance(10);
  EXPECT_EQ(rig.detector.decodedFrames(), (uint32_t)(3 * det::MAX_FRAMES_PER_PASS));
  EXPECT_TRUE(rig.backend.frames.empty());
}

/* ------------------------------------ list and log ------------------------------------ */

TEST(DetectorCommands, ListAndDetails) {
  FakeStore store;
  Rig rig(store);
  EXPECT_EQ(rig.run("det list"), "No drones: detection is OFF");

  rig.position.set(OWN_LAT_E7, OWN_LON_E7);
  rig.run("det on");
  EXPECT_EQ(rig.run("det list"), "No drones heard now");

  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon(), 0xDC, -72, 11);
  rig.advance(100);
  rig.advance(7000);

  EXPECT_EQ(rig.run("det list"), "1. TEST1234567890ABCDEF 300 m N (0\xC2\xB0), height 85 m, rssi -72, 7s ago");
  EXPECT_EQ(rig.run("det list 1"),
            "TEST1234567890ABCDEF multirotor, airborne\n"
            "RID WiFi ch 11, rssi -72, tracked 0s, last 7s ago\n"
            "drone 52.22968,21.01223 height 85 m, 12.5 m/s, 215 deg\n"
            "takeoff 52.23100,21.00500\n"
            "300 m N (0\xC2\xB0) of you | takeoff 660 m NW (312\xC2\xB0)\n"
            "operator POL1234567890ABC");
  EXPECT_EQ(rig.run("det list 2"), "No drone number 2 (see 'det list')");
  EXPECT_EQ(rig.run("det list x"), "No drone number x (see 'det list')");
}

TEST(DetectorCommands, LogShowsPastDetectionsNewestFirst) {
  FakeStore store;
  Rig rig(store);
  rig.position.set(OWN_LAT_E7, OWN_LON_E7);
  rig.run("det update off");
  EXPECT_EQ(rig.run("det log"), "No detections yet");
  rig.run("det on");

  for (int i = 0; i < 7; i++) {                     // seven drones, one after another
    rig.hearBeaconFor(4000, "TEST-LOG-" + std::to_string(i), (uint8_t)i);
    rig.wait(det::LOST_AFTER_MILLIS + 6000, 2000);  // gone, and the minute for alerts is over too
  }
  rig.hearBeaconFor(2000, "TEST-LOG-NOW", 0x20);    // an eighth one is here right now

  std::string log = rig.run("det log");
  EXPECT_EQ(log.rfind("1s ago TEST-LOG-NOW, still here, closest 300 m\n", 0), 0u);
  EXPECT_NE(log.find("TEST-LOG-6 for 3s, closest 300 m"), std::string::npos);
  EXPECT_EQ(log.find("TEST-LOG-2"), std::string::npos);            // five lines by default
  EXPECT_NE(log.find("+3 older, use 'det log all'"), std::string::npos);

  std::string all = rig.run("det log all");
  EXPECT_NE(all.find("TEST-LOG-0 for 3s"), std::string::npos);
  EXPECT_LT(all.find("TEST-LOG-5"), all.find("TEST-LOG-4"));       // newest first
  EXPECT_EQ(rig.tracker.logCount(), 8);
}

TEST(DetectorCommands, LogKeepsTheLatestTwentyDetections) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");

  for (int i = 0; i < det::LOG_CAPACITY + 5; i++) {
    rig.hearBeaconFor(1000, "TEST-MANY-" + std::to_string(i), (uint8_t)i);
    rig.wait(det::LOST_AFTER_MILLIS + 12000, 3000);
  }
  EXPECT_EQ(rig.tracker.logCount(), det::LOG_CAPACITY);
  std::string all = rig.run("det log all");
  EXPECT_EQ(all.find("TEST-MANY-4 "), std::string::npos);          // the oldest five fell out
  EXPECT_NE(all.find("TEST-MANY-5 "), std::string::npos);
  EXPECT_NE(all.find("TEST-MANY-24 "), std::string::npos);
}

TEST(DetectorCommands, SelfTestRunsTheWholePathAndLeavesNoTrace) {
  FakeStore store;
  Rig rig(store);

  EXPECT_EQ(rig.run("det selftest"),
            "selftest OK\n"
            "ble ok, wifi beacon ok, wifi nan ok\n"
            "damaged frame rejected\n"
            "possible drone ok\n"
            "sample alert:\n"
            "DRONE TEST1234567890ABCDEF (RID WiFi) rssi -50\n"
            "drone 52.22968,21.01223 height 85 m, 12.5 m/s\n"
            "takeoff 52.23100,21.00500");
  EXPECT_FALSE(rig.detector.isRunning());
  EXPECT_EQ(rig.detector.decodedFrames(), 0u);
  EXPECT_EQ(rig.detector.rejectedFrames(), 0u);
  EXPECT_EQ(rig.tracker.visibleCount(), 0);
  EXPECT_EQ(rig.tracker.logCount(), 0);
  EXPECT_TRUE(rig.sink.alerts().empty());           // the sample alert is part of the answer, not an alert

  // with real data present, the self-test must not disturb it
  rig.run("det on");
  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon("TEST-REAL"), 0x77);
  rig.advance(100);
  std::string before = rig.run("det list 1");
  rig.run("det selftest");
  EXPECT_EQ(rig.run("det list 1"), before);
  EXPECT_EQ(rig.detector.decodedFrames(), 1u);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
}

/* ------------------------------- stage D: possible drones ------------------------------- */

TEST(DronePatterns, NamesOfDroneNetworksAreRecognised) {
  EXPECT_EQ(matchLabel("TELLO-5A3F21"), "DJI Tello");
  EXPECT_EQ(matchLabel("RMTT-A1B2C3"), "DJI RoboMaster TT");
  EXPECT_EQ(matchLabel("Spark-12ab34"), "DJI Spark");
  EXPECT_EQ(matchLabel("Mavic-1A2B3C"), "DJI Mavic");
  EXPECT_EQ(matchLabel("DJI-MINI3-Pro-ABCD"), "DJI Mini 3 Pro");
  EXPECT_EQ(matchLabel("Phantom3_0a1b2c"), "DJI Phantom 3");
  EXPECT_EQ(matchLabel("BebopDrone-B012345"), "Parrot Bebop");
  EXPECT_EQ(matchLabel("Bebop2-012345"), "Parrot Bebop 2");
  EXPECT_EQ(matchLabel("Anafi-G012345"), "Parrot Anafi");
  EXPECT_EQ(matchLabel("ardrone2_012345"), "Parrot AR.Drone 2");
  EXPECT_EQ(matchLabel("SoloLink_ABCDEF"), "3DR Solo");
  EXPECT_EQ(matchLabel("FPV_WIFI__1A2B"), "toy drone");
  EXPECT_EQ(matchLabel("Propel Sky Rider"), "toy drone");
}

TEST(DronePatterns, UpperAndLowerCaseDoNotMatter) {
  EXPECT_EQ(matchLabel("tello-5a3f21"), "DJI Tello");
  EXPECT_EQ(matchLabel("ANAFI-G012345"), "Parrot Anafi");
}

TEST(DronePatterns, OrdinaryNetworksAreNotRecognised) {
  EXPECT_EQ(matchLabel("HomeNet"), "");
  EXPECT_EQ(matchLabel("TELLO"), "");            // the pattern is longer than the name
  EXPECT_EQ(matchLabel("My TELLO-5A3F21"), "");  // only the beginning counts
  EXPECT_EQ(matchLabel("Propeller-Cafe"), "");
  EXPECT_EQ(matchLabel("Mavicka"), "");
  EXPECT_EQ(matchLabel(""), "");
}

TEST(DronePatterns, MakerOfTheTransmitterIsEnough) {
  EXPECT_EQ(matchLabel("Kamera-ogrod", DJI_DEVICE), "maker DJI");
  EXPECT_EQ(matchLabel("whatever", PARROT_DEVICE), "maker Parrot");
  EXPECT_EQ(matchLabel("x", { { 0x38, 0x1D, 0x14, 1, 2, 3 } }), "maker Skydio");
  EXPECT_EQ(matchLabel("", DJI_DEVICE), "maker DJI");   // hidden name

  // every prefix registered for SZ DJI Technology and Parrot SA
  const uint8_t prefixes[][3] = {
    { 0x04, 0xA8, 0x5A }, { 0x0C, 0x9A, 0xE6 }, { 0x34, 0xD2, 0x62 }, { 0x48, 0x1C, 0xB9 }, { 0x4C, 0x43, 0xF6 },
    { 0x58, 0xB8, 0x58 }, { 0x60, 0x60, 0x1F }, { 0x88, 0x29, 0x85 }, { 0x8C, 0x58, 0x23 }, { 0xE4, 0x7A, 0x2C },
    { 0x00, 0x12, 0x1C }, { 0x00, 0x26, 0x7E }, { 0x90, 0x03, 0xB7 }, { 0x90, 0x3A, 0xE6 }, { 0xA0, 0x14, 0x3D },
  };
  for (const uint8_t* prefix : prefixes) {
    Address address = { { prefix[0], prefix[1], prefix[2], 0x10, 0x20, 0x30 } };
    EXPECT_NE(matchLabel("net", address), "") << std::hex << (int)prefix[0] << (int)prefix[1] << (int)prefix[2];
  }

  // cameras and gimbals of the DJI group are registered under other companies: no match
  EXPECT_EQ(matchLabel("OsmoPocket", { { 0x20, 0x1F, 0x55, 1, 2, 3 } }), "");
  EXPECT_EQ(matchLabel("Ronin", { { 0x24, 0x91, 0x23, 1, 2, 3 } }), "");
  // only the first three bytes count
  EXPECT_EQ(matchLabel("net", { { 0x02, 0x60, 0x60, 0x1F, 0x00, 0x00 } }), "");
}

TEST(DronePatterns, NameAndMakerTogetherAreDescribedByTheName) {
  det::Network network;
  det::DroneMatch match;
  ASSERT_TRUE(readsAs(networkFrame("TELLO-5A3F21", DJI_DEVICE), network));
  ASSERT_TRUE(det::matchDroneNetwork(network, match));
  EXPECT_EQ(match.matched_by, det::MATCHED_BY_NAME | det::MATCHED_BY_MAKER);
  EXPECT_STREQ(match.label, "DJI Tello");
}

TEST(NetworkFrames, BeaconAndProbeResponseAreRead) {
  det::Network network;
  ASSERT_TRUE(readsAs(networkFrame("TELLO-5A3F21", DJI_DEVICE), network));
  EXPECT_STREQ(network.name, "TELLO-5A3F21");
  EXPECT_FALSE(network.hidden);
  EXPECT_EQ(memcmp(network.address, DJI_DEVICE.bytes, 6), 0);

  ASSERT_TRUE(readsAs(networkFrame("Anafi-G012345", PARROT_DEVICE, SUBTYPE_PROBE_RESPONSE), network));
  EXPECT_STREQ(network.name, "Anafi-G012345");

  std::string longest(det::MAX_NETWORK_NAME_LEN, 'x');
  ASSERT_TRUE(readsAs(networkFrame(longest), network));
  EXPECT_EQ(network.name, longest);
}

TEST(NetworkFrames, OtherFramesAreNotNetworks) {
  det::Network network;
  EXPECT_FALSE(readsAs(networkFrame("TELLO-5A3F21", DJI_DEVICE, 0x40), network));   // probe request
  EXPECT_FALSE(readsAs(networkFrame("TELLO-5A3F21", DJI_DEVICE, 0xD0), network));   // action frame
  EXPECT_FALSE(readsAs(networkFrame("TELLO-5A3F21", DJI_DEVICE, 0x88), network));   // data frame
  EXPECT_FALSE(det::isPossibleDroneFrame(NULL, 0, 6));
}

TEST(NetworkFrames, ChannelTheNetworkNamesIsRead) {
  det::Network network;
  ASSERT_TRUE(readsAs(networkFrame("TELLO-5A3F21", DJI_DEVICE, SUBTYPE_BEACON, 11), network));
  EXPECT_EQ(network.channel, 11);
  EXPECT_TRUE(det::heardOnOwnChannel(network, 11));
  EXPECT_FALSE(det::heardOnOwnChannel(network, 10));   // heard next door: weaker, would mislead
  EXPECT_FALSE(det::heardOnOwnChannel(network, 12));

  ASSERT_TRUE(readsAs(networkFrame("TELLO-5A3F21", DJI_DEVICE, SUBTYPE_BEACON, 0), network));
  EXPECT_EQ(network.channel, 0);
  EXPECT_TRUE(det::heardOnOwnChannel(network, 3));     // it does not say: taken wherever it is heard

  ASSERT_TRUE(readsAs(networkFrame("TELLO-5A3F21", DJI_DEVICE, SUBTYPE_BEACON, 14), network));
  EXPECT_TRUE(det::heardOnOwnChannel(network, 13));    // a channel we never listen on: the same

  Bytes frame = networkFrame("TELLO-5A3F21", DJI_DEVICE, SUBTYPE_BEACON, 11);
  EXPECT_TRUE(det::isPossibleDroneFrame(frame.data(), frame.size(), 11));
  EXPECT_FALSE(det::isPossibleDroneFrame(frame.data(), frame.size(), 9));
}

TEST(NetworkFrames, HiddenNameIsRecognisedAsHidden) {
  det::Network network;
  ASSERT_TRUE(readsAs(networkFrame("", DJI_DEVICE), network));
  EXPECT_TRUE(network.hidden);
  EXPECT_STREQ(network.name, "");

  ASSERT_TRUE(readsAs(networkFrame(std::string(8, '\0'), DJI_DEVICE), network));   // blanked out with zeros
  EXPECT_TRUE(network.hidden);
  EXPECT_STREQ(network.name, "");
}

TEST(NetworkFrames, BytesThatCannotBeShownAreReplaced) {
  det::Network network;
  ASSERT_TRUE(readsAs(networkFrame("Og\xC3\xB3""d\x01\"x"), network));
  EXPECT_STREQ(network.name, "Og??d?\"x");
}

TEST(NetworkFrames, NameNeedNotBeTheFirstElement) {
  Bytes frame = networkFrame("TELLO-5A3F21");
  Bytes moved(frame.begin(), frame.begin() + 36);
  moved.insert(moved.end(), { 0x03, 0x01, 0x09 });
  moved.insert(moved.end(), frame.begin() + 36, frame.end() - 3);   // without the channel at the end
  det::Network network;
  ASSERT_TRUE(readsAs(moved, network));
  EXPECT_STREQ(network.name, "TELLO-5A3F21");
  EXPECT_EQ(network.channel, 9);
}

TEST(NetworkFrames, DamagedFramesAreRejected) {
  det::Network network;
  Bytes good = networkFrame("TELLO-5A3F21");

  for (size_t len = 0; len < 36 + 2 + 12; len++) {   // cut anywhere before the end of the name
    EXPECT_FALSE(det::readNetwork(good.data(), len, network)) << "length " << len;
  }
  EXPECT_TRUE(det::readNetwork(good.data(), 36 + 2 + 12, network));   // what follows the name does not matter

  Bytes too_long = networkFrame(std::string(det::MAX_NETWORK_NAME_LEN + 1, 'x'));
  EXPECT_FALSE(readsAs(too_long, network));

  Bytes no_name(good.begin(), good.begin() + 36);
  no_name.insert(no_name.end(), { 0x03, 0x01, 0x06 });
  EXPECT_FALSE(readsAs(no_name, network));
}

TEST(NetworkFrames, RandomAndMutatedFramesAreSafe) {
  uint32_t state = 12345;
  auto next = [&state]() {
    state = state * 1664525u + 1013904223u;
    return (uint8_t)(state >> 24);
  };
  det::Network network;
  det::DroneMatch match;
  Bytes good = networkFrame("TELLO-5A3F21", DJI_DEVICE);

  for (int round = 0; round < 20000; round++) {
    Bytes frame = good;
    int changes = 1 + next() % 4;
    for (int i = 0; i < changes; i++) {
      frame[next() % frame.size()] = next();
    }
    frame.resize(next() % (frame.size() + 1));
    Bytes exact(frame);   // exactly sized, so reading past the end is caught by the sanitizer
    if (det::readNetwork(exact.data(), exact.size(), network)) {
      EXPECT_LE(strlen(network.name), det::MAX_NETWORK_NAME_LEN);
      det::matchDroneNetwork(network, match);
    }

    Bytes noise(next() % 80);
    for (uint8_t& byte : noise) {
      byte = next();
    }
    det::isPossibleDroneFrame(noise.data(), noise.size(), (uint8_t)(1 + next() % 13));
  }
}

TEST(PossibleDrones, NetworkWithADroneNameIsAnnounced) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receiveNetwork(networkFrame("TELLO-5A3F21"), -58);
  rig.advance(100);

  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "POSSIBLE DRONE: WiFi \"TELLO-5A3F21\" (DJI Tello) rssi -58");
  EXPECT_EQ(rig.run("det"), "detect ON, autostart off, running 0s\ncounting for 0s (clock not set), detecting 0s\n"
                            "wifi: 0 frames, 0 beacons, 0/s\n"
                            "ble: 0 adverts, 0/s\n"
                            "rid: 0 decoded, 0 rejected\n"
                            "now: 0 drones, 1 possible | alerts: 1");

  rig.hearNetworkFor(10000, networkFrame("TELLO-5A3F21"));   // it stays: no second announcement
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
}

TEST(PossibleDrones, MakerAloneIsEnoughAlsoWithAHiddenName) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receiveNetwork(networkFrame("Kamera-ogrod", DJI_DEVICE), -61);
  rig.backend.receiveNetwork(networkFrame("", PARROT_DEVICE), -70);
  rig.advance(100);

  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[0], "POSSIBLE DRONE: WiFi \"Kamera-ogrod\" (maker DJI) rssi -61");
  EXPECT_EQ(rig.sink.alerts()[1], "POSSIBLE DRONE: hidden WiFi A0:14:3D:01:02:03 (maker Parrot) rssi -70");
}

TEST(PossibleDrones, HiddenNetworkThatLaterTellsItsNameIsOneObject) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receiveNetwork(networkFrame("", DJI_DEVICE));
  rig.advance(100);
  rig.backend.receiveNetwork(networkFrame("TELLO-5A3F21", DJI_DEVICE, SUBTYPE_PROBE_RESPONSE));
  rig.backend.receiveNetwork(networkFrame("", DJI_DEVICE));   // beacons stay nameless
  rig.advance(100);

  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.tracker.visibleCount(), 1);
  EXPECT_EQ(rig.run("det list"), "1. possible \"TELLO-5A3F21\" (DJI Tello) rssi -61, 0s ago");
}

TEST(PossibleDrones, OrdinaryNetworksLeaveNoTrace) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receiveNetwork(networkFrame("HomeNet"));
  rig.backend.receiveNetwork(networkFrame("", PHONE_HOTSPOT));
  rig.backend.receiveNetwork(networkFrame("Propeller-Cafe", { { 0x00, 0x1A, 0x2B, 1, 2, 3 } }));
  rig.advance(100);
  rig.wait(120000);

  EXPECT_TRUE(rig.sink.alerts().empty());
  EXPECT_EQ(rig.tracker.visibleCount(), 0);
  EXPECT_EQ(rig.tracker.logCount(), 0);
  EXPECT_EQ(rig.run("det list"), "No drones heard now");
  EXPECT_EQ(rig.run("det log"), "No detections yet");
  EXPECT_EQ(rig.detector.rejectedFrames(), 0u);
}

TEST(PossibleDrones, UpdatesTellHowTheSignalChanged) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  Bytes tello = networkFrame("TELLO-5A3F21");
  rig.hearNetworkFor(30000, tello, -70);
  rig.hearNetworkFor(35000, tello, -50);   // it comes closer
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[0], "POSSIBLE DRONE: WiFi \"TELLO-5A3F21\" (DJI Tello) rssi -70");
  EXPECT_EQ(rig.sink.alerts()[1], "POSSIBLE DRONE \"TELLO-5A3F21\": rssi -50 (was -70), 1m 00s");

  rig.hearNetworkFor(60000, tello, -64);
  ASSERT_EQ(rig.sink.alerts().size(), 3u);
  EXPECT_EQ(rig.sink.alerts()[2], "POSSIBLE DRONE \"TELLO-5A3F21\": rssi -64 (was -50), 2m 00s");

  rig.run("det update off");
  rig.hearNetworkFor(180000, tello, -64);
  EXPECT_EQ(rig.sink.alerts().size(), 3u);
}

TEST(PossibleDrones, SignalStrengthIsSmoothed) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  Bytes tello = networkFrame("TELLO-5A3F21");
  rig.backend.receiveNetwork(tello, -60);
  rig.advance(100);
  rig.backend.receiveNetwork(tello, -80);   // one weak frame does not mean it moved away
  rig.advance(100);
  EXPECT_EQ(rig.tracker.visible(1)->rssi, -65);

  for (int i = 0; i < 30; i++) {            // a lasting change does show
    rig.backend.receiveNetwork(tello, -80);
    rig.advance(100);
  }
  EXPECT_EQ(rig.tracker.visible(1)->rssi, -80);
  EXPECT_EQ(rig.tracker.visible(1)->strongest_rssi, -60);
}

TEST(PossibleDrones, FramesHeardOnNeighbouringChannelsDoNotCount) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");
  Bytes tello = networkFrame("TELLO-5A3F21", PHONE_HOTSPOT, SUBTYPE_BEACON, 11);

  rig.backend.receiveNetwork(tello, -75, 9);    // the hopping reaches channel 9 first: not taken
  rig.advance(100);
  EXPECT_EQ(rig.tracker.visibleCount(), 0);

  rig.backend.receiveNetwork(tello, -40, 11);
  rig.advance(100);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "POSSIBLE DRONE: WiFi \"TELLO-5A3F21\" (DJI Tello) rssi -40");

  for (int round = 0; round < 10; round++) {    // weaker copies from next door change nothing
    rig.backend.receiveNetwork(tello, -70, 10);
    rig.backend.receiveNetwork(tello, -72, 12);
    rig.backend.receiveNetwork(tello, -40, 11);
    rig.advance(1000);
  }
  EXPECT_EQ(rig.tracker.visible(1)->rssi, -40);
  EXPECT_EQ(rig.tracker.visible(1)->channel, 11);
}

TEST(PossibleDrones, NetworkThatGoesSilentIsReportedLost) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");

  Bytes tello = networkFrame("TELLO-5A3F21");
  rig.hearNetworkFor(20000, tello, -70);
  rig.hearNetworkFor(10000, tello, -49);
  rig.hearNetworkFor(20000, tello, -75);
  rig.wait(det::LOST_AFTER_MILLIS + 1000);

  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1], "POSSIBLE DRONE \"TELLO-5A3F21\" lost after 49s, strongest rssi -50");
  EXPECT_EQ(rig.tracker.visibleCount(), 0);
  EXPECT_EQ(rig.run("det log"), "2m 20s ago possible \"TELLO-5A3F21\" for 49s");
}

TEST(PossibleDrones, ListDetailsAndLogMarkThemClearly) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon());
  rig.backend.receiveNetwork(networkFrame("TELLO-5A3F21", DJI_DEVICE, SUBTYPE_BEACON, 11), -58, 11);
  rig.backend.receiveNetwork(networkFrame("", PARROT_DEVICE, SUBTYPE_BEACON, 0), -70, 1);
  rig.advance(100);
  rig.advance(5000);

  EXPECT_EQ(rig.run("det list"), "1. TEST1234567890ABCDEF height 85 m, rssi -61, 5s ago\n"
                                 "2. possible \"TELLO-5A3F21\" (DJI Tello) rssi -58, 5s ago\n"
                                 "3. possible hidden A0:14:3D:01:02:03 (maker Parrot) rssi -70, 5s ago");
  EXPECT_EQ(rig.run("det list 2"), "possible drone: WiFi \"TELLO-5A3F21\" (DJI Tello)\n"
                                   "60:60:1F:5A:3F:21 ch 11, rssi -58, strongest -58\n"
                                   "tracked 0s, last 5s ago");
  EXPECT_EQ(rig.run("det list 3"), "possible drone: hidden WiFi (maker Parrot)\n"
                                   "A0:14:3D:01:02:03 ch 1, rssi -70, strongest -70\n"
                                   "tracked 0s, last 5s ago");
  EXPECT_EQ(rig.run("det log"), "5s ago possible hidden A0:14:3D:01:02:03, still here\n"
                                "5s ago possible \"TELLO-5A3F21\", still here\n"
                                "5s ago TEST1234567890ABCDEF, still here");
  EXPECT_NE(rig.run("det").find("now: 1 drone, 2 possible | alerts: 3"), std::string::npos);
}

TEST(PossibleDrones, CanBeSwitchedOffWithoutTouchingRemoteId) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");
  rig.backend.receiveNetwork(networkFrame("TELLO-5A3F21"));
  rig.advance(100);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);

  EXPECT_EQ(rig.run("det possible off"), "Possible-drone alerts off");
  EXPECT_FALSE(rig.store.stored.possible_enabled);
  EXPECT_EQ(rig.tracker.visibleCount(), 0);            // dropped at once ...
  rig.hearNetworkFor(5000, networkFrame("TELLO-5A3F21"));
  rig.wait(det::LOST_AFTER_MILLIS + 1000);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);             // ... with no "lost" and no new alert
  EXPECT_NE(rig.run("det").find("now: 0 drones (possible off) | alerts: 1"), std::string::npos);

  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon());   // Remote ID works as before
  rig.advance(100);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);
  EXPECT_EQ(rig.sink.alerts()[1].rfind("DRONE TEST1234567890ABCDEF", 0), 0u);

  EXPECT_EQ(rig.run("det possible on"), "Possible-drone alerts on");
  rig.backend.receiveNetwork(networkFrame("TELLO-5A3F21"));
  rig.advance(100);
  EXPECT_EQ(rig.sink.alerts().size(), 3u);

  EXPECT_EQ(rig.run("det possible"), "Usage: det possible on|off");
  rig.run("det off");
  rig.run("det possible off");
  EXPECT_EQ(rig.run("det"), "detect OFF, autostart off\nradios: wifi on, ble on | updates: 60 s | possible off");

  Rig after_reboot(store);                             // the choice survives a reboot
  EXPECT_FALSE(after_reboot.detector.settings().possible_enabled);
}

TEST(PossibleDrones, NeverDisplaceARemoteIdDrone) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");

  for (int i = 0; i < det::TRACK_CAPACITY; i++) {
    rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon("TEST-FULL-" + std::to_string(i)), (uint8_t)i, -80);
  }
  rig.advance(100);
  ASSERT_EQ(rig.tracker.visibleCount(det::TRACK_REMOTE_ID), det::TRACK_CAPACITY);

  rig.backend.receiveNetwork(networkFrame("TELLO-5A3F21"), -30);   // much stronger, still no room for it
  rig.advance(100);
  EXPECT_EQ(rig.tracker.visibleCount(det::TRACK_REMOTE_ID), det::TRACK_CAPACITY);
  EXPECT_EQ(rig.tracker.visibleCount(det::TRACK_NETWORK), 0);
  EXPECT_EQ(rig.tracker.ignoredFrames(), 1u);
  EXPECT_EQ(rig.sink.alerts().size(), 6u);             // the six allowed per minute, all of them drones
}

TEST(PossibleDrones, MakeRoomForARemoteIdDroneWhateverTheSignal) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");

  for (int i = 0; i < det::TRACK_CAPACITY - 1; i++) {
    rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon("TEST-FULL-" + std::to_string(i)), (uint8_t)i, -85);
  }
  rig.backend.receiveNetwork(networkFrame("TELLO-5A3F21"), -30);
  rig.advance(100);
  ASSERT_EQ(rig.tracker.visibleCount(), det::TRACK_CAPACITY);
  ASSERT_EQ(rig.tracker.visibleCount(det::TRACK_NETWORK), 1);

  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon("TEST-LATE"), 0x60, -90);   // weaker than everything
  rig.advance(100);
  EXPECT_EQ(rig.tracker.visibleCount(det::TRACK_REMOTE_ID), det::TRACK_CAPACITY);
  EXPECT_EQ(rig.tracker.visibleCount(det::TRACK_NETWORK), 0);
  EXPECT_NE(rig.run("det list").find("TEST-LATE"), std::string::npos);
}

TEST(PossibleDrones, WeakerPossibleDroneMakesRoomForAStrongerOne) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");

  for (int i = 0; i < det::TRACK_CAPACITY; i++) {
    Address address = { { 0x60, 0x60, 0x1F, 0x00, 0x00, (uint8_t)i } };
    rig.backend.receiveNetwork(networkFrame("TELLO-00000" + std::to_string(i), address), (int8_t)(-60 - i));
  }
  rig.advance(100);
  ASSERT_EQ(rig.tracker.visibleCount(det::TRACK_NETWORK), det::TRACK_CAPACITY);

  rig.backend.receiveNetwork(networkFrame("TELLO-WEAK00"), -90);
  rig.backend.receiveNetwork(networkFrame("TELLO-STRONG", DJI_DEVICE), -40);
  rig.advance(100);
  std::string list = rig.run("det list");
  EXPECT_EQ(list.find("TELLO-WEAK00"), std::string::npos);
  EXPECT_NE(list.find("TELLO-STRONG"), std::string::npos);
  EXPECT_EQ(list.find("TELLO-000007"), std::string::npos);   // the weakest one made room
}

TEST(PossibleDrones, NetworkOfAKnownRemoteIdDroneIsNotASecondObject) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  // the drone's Remote ID beacons and its control network come from the same address
  Bytes network = networkFrame("TELLO-5A3F21");
  det::Frame remote_id;
  memset(&remote_id, 0, sizeof(remote_id));
  Bytes beacon = wifiBeacon();
  remote_id.transport = det::TRANSPORT_WIFI;
  remote_id.rssi = -61;
  remote_id.channel = 6;
  memcpy(remote_id.address, PHONE_HOTSPOT.bytes, 6);
  remote_id.len = (uint16_t)beacon.size();
  memcpy(remote_id.data, beacon.data(), beacon.size());

  rig.backend.frames.push_back(remote_id);
  rig.advance(100);
  rig.hearNetworkFor(5000, network);

  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.tracker.visibleCount(det::TRACK_REMOTE_ID), 1);
  EXPECT_EQ(rig.tracker.visibleCount(det::TRACK_NETWORK), 0);
}

TEST(PossibleDrones, PossibleDroneThatIdentifiesItselfBecomesADrone) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.hearNetworkFor(5000, networkFrame("TELLO-5A3F21"));
  ASSERT_EQ(rig.sink.alerts().size(), 1u);

  det::Frame remote_id;
  memset(&remote_id, 0, sizeof(remote_id));
  Bytes beacon = wifiBeacon();
  remote_id.transport = det::TRANSPORT_WIFI;
  remote_id.rssi = -61;
  remote_id.channel = 6;
  memcpy(remote_id.address, PHONE_HOTSPOT.bytes, 6);
  remote_id.len = (uint16_t)beacon.size();
  memcpy(remote_id.data, beacon.data(), beacon.size());
  rig.backend.frames.push_back(remote_id);
  rig.advance(100);

  ASSERT_EQ(rig.sink.alerts().size(), 2u);                    // told again, now with everything it says
  EXPECT_EQ(rig.sink.alerts()[1].rfind("DRONE TEST1234567890ABCDEF (RID WiFi)", 0), 0u);
  EXPECT_EQ(rig.tracker.visibleCount(), 1);
  EXPECT_EQ(rig.tracker.visibleCount(det::TRACK_REMOTE_ID), 1);

  rig.hearNetworkFor(5000, networkFrame("TELLO-5A3F21"));     // its network no longer counts separately
  EXPECT_EQ(rig.tracker.visibleCount(), 1);
  EXPECT_EQ(rig.run("det log"), "5s ago TEST1234567890ABCDEF, still here\n"
                                "9s ago possible \"TELLO-5A3F21\" for 4s");
}

TEST(PossibleDrones, BackSoonAfterLostIsTrackedButReportedOnlyAfterAQuietMinute) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");
  Bytes tello = networkFrame("TELLO-5A3F21");

  rig.hearNetworkFor(10000, tello);
  rig.wait(det::LOST_AFTER_MILLIS + 1000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);                    // announced, lost

  rig.run("det update 10");
  rig.wait(20000);                                            // away a little longer, then back
  rig.hearNetworkFor(30000, tello);
  EXPECT_EQ(rig.sink.alerts().size(), 2u);                    // neither "new" nor updates yet
  EXPECT_EQ(rig.run("det list"), "1. possible \"TELLO-5A3F21\" (DJI Tello) rssi -61, 0s ago, quiet 9s");

  rig.hearNetworkFor(15000, tello);                           // the minute is over: reported
  ASSERT_EQ(rig.sink.alerts().size(), 3u);
  EXPECT_EQ(rig.sink.alerts()[2], "POSSIBLE DRONE: WiFi \"TELLO-5A3F21\" (DJI Tello) rssi -61");
  EXPECT_EQ(rig.run("det list"), "1. possible \"TELLO-5A3F21\" (DJI Tello) rssi -61, 0s ago");
}

TEST(PossibleDrones, BackAndGoneAgainWithinTheQuietMinuteIsStillReported) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");
  Bytes tello = networkFrame("TELLO-5A3F21");

  rig.hearNetworkFor(10000, tello);
  rig.wait(det::LOST_AFTER_MILLIS + 1000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);

  rig.wait(20000);
  rig.hearNetworkFor(5000, tello);                            // a short visit during the quiet time
  EXPECT_EQ(rig.sink.alerts().size(), 2u);

  rig.wait(det::QUIET_AFTER_LOST_MILLIS);                     // the user still learns that it was back
  ASSERT_EQ(rig.sink.alerts().size(), 3u);
  EXPECT_EQ(rig.sink.alerts()[2], "POSSIBLE DRONE: WiFi \"TELLO-5A3F21\" (DJI Tello) rssi -61");

  rig.wait(det::LOST_AFTER_MILLIS);
  ASSERT_EQ(rig.sink.alerts().size(), 4u);
  EXPECT_EQ(rig.sink.alerts()[3], "POSSIBLE DRONE \"TELLO-5A3F21\" lost after 4s, strongest rssi -61");
}

TEST(PossibleDrones, BackLongAfterLostIsReportedAtOnce) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");
  Bytes tello = networkFrame("TELLO-5A3F21");

  rig.hearNetworkFor(10000, tello);
  rig.wait(det::LOST_AFTER_MILLIS + 1000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);

  rig.wait(det::QUIET_AFTER_LOST_MILLIS);
  rig.backend.receiveNetwork(tello);
  rig.advance(100);
  ASSERT_EQ(rig.sink.alerts().size(), 3u);
  EXPECT_EQ(rig.sink.alerts()[2], "POSSIBLE DRONE: WiFi \"TELLO-5A3F21\" (DJI Tello) rssi -61");
}

TEST(PossibleDrones, StillThereWhenTheQuietTimeEndsIsReportedThen) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");
  Bytes tello = networkFrame("TELLO-5A3F21");

  rig.hearNetworkFor(10000, tello);
  rig.wait(det::LOST_AFTER_MILLIS + 1000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);

  rig.hearNetworkFor(det::QUIET_AFTER_LOST_MILLIS - 5000, tello);
  EXPECT_EQ(rig.sink.alerts().size(), 2u);
  rig.hearNetworkFor(10000, tello);
  ASSERT_EQ(rig.sink.alerts().size(), 3u);
  EXPECT_EQ(rig.sink.alerts()[2], "POSSIBLE DRONE: WiFi \"TELLO-5A3F21\" (DJI Tello) rssi -61");
}

TEST(PossibleDrones, SwitchingDetectionOffAndOnMakesEverythingNewAgain) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");
  Bytes tello = networkFrame("TELLO-5A3F21");

  rig.hearNetworkFor(10000, tello);
  rig.wait(det::LOST_AFTER_MILLIS + 1000);
  ASSERT_EQ(rig.sink.alerts().size(), 2u);

  rig.run("det off");
  rig.run("det on");
  rig.backend.receiveNetwork(tello);
  rig.advance(100);
  EXPECT_EQ(rig.sink.alerts().size(), 3u);
}

TEST(IgnoreList, IgnoredNetworkIsDroppedAndStaysSilent) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");
  Bytes camera = networkFrame("Kamera-ogrod", DJI_DEVICE);

  EXPECT_EQ(rig.run("det ignore"), "Ignore list is empty");
  rig.hearNetworkFor(5000, camera);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);

  EXPECT_EQ(rig.run("det ignore 1"), "Ignoring \"Kamera-ogrod\" from now on");
  EXPECT_EQ(rig.run("det list"), "No drones heard now");
  EXPECT_EQ(rig.run("det ignore"), "1. \"Kamera-ogrod\" 60:60:1F:5A:3F:21");

  rig.hearNetworkFor(30000, camera);                    // it keeps transmitting
  rig.wait(det::LOST_AFTER_MILLIS + 1000);              // and then stops
  EXPECT_EQ(rig.sink.alerts().size(), 1u);              // not a word about either
  EXPECT_EQ(rig.tracker.visibleCount(), 0);

  // another network of the same maker is still reported
  rig.backend.receiveNetwork(networkFrame("Kamera-ogrod", { { 0x60, 0x60, 0x1F, 0x00, 0x00, 0x99 } }));
  rig.advance(100);
  EXPECT_EQ(rig.sink.alerts().size(), 2u);
}

TEST(IgnoreList, SurvivesARebootAndCanBeCleared) {
  FakeStore store;
  {
    Rig rig(store);
    rig.run("det on");
    rig.backend.receiveNetwork(networkFrame("", PARROT_DEVICE));
    rig.advance(100);
    EXPECT_EQ(rig.run("det ignore 1"), "Ignoring hidden A0:14:3D:01:02:03 from now on");
  }

  Rig rig(store);
  EXPECT_EQ(rig.run("det ignore"), "1. hidden A0:14:3D:01:02:03");
  rig.run("det on");
  rig.hearNetworkFor(5000, networkFrame("", PARROT_DEVICE));
  EXPECT_TRUE(rig.sink.alerts().empty());

  EXPECT_EQ(rig.run("det ignore clear"), "Ignore list cleared");
  EXPECT_EQ(rig.run("det ignore"), "Ignore list is empty");
  rig.backend.receiveNetwork(networkFrame("", PARROT_DEVICE));
  rig.advance(100);
  EXPECT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(store.stored_ignore_list.count, 0);
}

TEST(IgnoreList, OnlyPossibleDronesCanBeIgnored) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");
  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon());
  rig.advance(100);

  EXPECT_EQ(rig.run("det ignore 1"), "Only a possible drone can be ignored, not one with Remote ID");
  EXPECT_EQ(rig.run("det ignore 2"), "No drone number 2 (see 'det list')");
  EXPECT_EQ(rig.run("det ignore x"), "No drone number x (see 'det list')");
  EXPECT_EQ(rig.detector.ignoreList().count, 0);
  EXPECT_EQ(rig.tracker.visibleCount(), 1);
}

TEST(IgnoreList, HoldsEightNetworksAndSaysWhenItIsFull) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");

  for (int i = 0; i <= det::IGNORE_CAPACITY; i++) {
    Address address = { { 0x60, 0x60, 0x1F, 0x00, 0x00, (uint8_t)i } };
    rig.backend.receiveNetwork(networkFrame("TELLO-00000" + std::to_string(i), address));
    rig.advance(100);
    std::string answer = rig.run("det ignore 1");
    if (i < det::IGNORE_CAPACITY) {
      EXPECT_EQ(answer, "Ignoring \"TELLO-00000" + std::to_string(i) + "\" from now on");
    } else {
      EXPECT_EQ(answer, "Ignore list is full (8). Use 'det ignore clear'");
    }
  }
  EXPECT_EQ(rig.detector.ignoreList().count, det::IGNORE_CAPACITY);
  EXPECT_EQ(rig.tracker.visibleCount(), 1);   // the ninth is still reported
}

TEST(IgnoreList, StorageFailureIsVisible) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");
  rig.backend.receiveNetwork(networkFrame("TELLO-5A3F21"));
  rig.advance(100);

  store.can_save = false;
  EXPECT_EQ(rig.run("det ignore 1"), "Ignoring \"TELLO-5A3F21\" from now on (NOT saved: storage error)");
  EXPECT_EQ(rig.run("det ignore clear"), "Ignore list cleared (NOT saved: storage error)");
}

TEST(IgnoreList, SelfTestIsNotAffected) {
  FakeStore store;
  store.has_ignore_list = true;
  store.stored_ignore_list.count = 1;
  const uint8_t selftest_address[6] = { 0x02, 0x54, 0x45, 0x53, 0x54, 0x01 };
  memcpy(store.stored_ignore_list.entries[0].address, selftest_address, 6);
  strcpy(store.stored_ignore_list.entries[0].name, "TELLO-SELFTEST");

  Rig rig(store);
  rig.run("det possible off");
  EXPECT_EQ(rig.run("det selftest").rfind("selftest OK", 0), 0u);
}

TEST(IgnoreList, RoundTripAndDamagedData) {
  det::IgnoreList original;
  original.count = 2;
  memcpy(original.entries[0].address, DJI_DEVICE.bytes, 6);
  strcpy(original.entries[0].name, std::string(32, 'n').c_str());
  memcpy(original.entries[1].address, PARROT_DEVICE.bytes, 6);
  strcpy(original.entries[1].name, "");

  uint8_t blob[det::IGNORE_BLOB_SIZE];
  det::encodeIgnoreList(original, blob);
  det::IgnoreList decoded;
  ASSERT_TRUE(det::decodeIgnoreList(blob, sizeof(blob), decoded));
  ASSERT_EQ(decoded.count, 2);
  EXPECT_EQ(memcmp(decoded.entries[0].address, DJI_DEVICE.bytes, 6), 0);
  EXPECT_EQ(std::string(decoded.entries[0].name), std::string(32, 'n'));
  EXPECT_EQ(memcmp(decoded.entries[1].address, PARROT_DEVICE.bytes, 6), 0);
  EXPECT_STREQ(decoded.entries[1].name, "");

  det::IgnoreList untouched;
  untouched.count = 5;
  EXPECT_FALSE(det::decodeIgnoreList(blob, sizeof(blob) - 1, untouched));   // truncated file
  uint8_t damaged[det::IGNORE_BLOB_SIZE];
  memcpy(damaged, blob, sizeof(blob));
  damaged[0] = 'X';
  EXPECT_FALSE(det::decodeIgnoreList(damaged, sizeof(damaged), untouched));
  memcpy(damaged, blob, sizeof(blob));
  damaged[3] = det::IGNORE_CAPACITY + 1;                                    // more entries than fit
  EXPECT_FALSE(det::decodeIgnoreList(damaged, sizeof(damaged), untouched));
  memcpy(damaged, blob, sizeof(blob));
  damaged[4 + 6 + 32] = 'x';                                                // a name without an end
  EXPECT_FALSE(det::decodeIgnoreList(damaged, sizeof(damaged), untouched));
  memcpy(damaged, blob, sizeof(blob));
  damaged[4 + 6 + 3] = 0x07;                                                // a name that cannot be shown
  EXPECT_FALSE(det::decodeIgnoreList(damaged, sizeof(damaged), untouched));
  EXPECT_EQ(untouched.count, 5);
}

/* ---------------------------------- the log in flash ---------------------------------- */

TEST(SavedLog, DetectionsSurviveARestart) {
  FakeStore store;
  {
    Rig rig(store);
    rig.clock.epoch = SOME_MORNING;
    rig.position.set(OWN_LAT_E7, OWN_LON_E7);
    rig.run("det update off");
    rig.run("det on");
    rig.hearBeaconFor(30000);                                 // a drone for half a minute ...
    rig.wait(det::LOST_AFTER_MILLIS + 1000);
    rig.hearNetworkFor(20000, networkFrame("TELLO-5A3F21"));  // ... and later a possible one
    rig.wait(det::LOST_AFTER_MILLIS + det::LOG_SAVE_INTERVAL_MILLIS);
    ASSERT_EQ(rig.run("det log"), "2m 19s ago possible \"TELLO-5A3F21\" for 19s\n"
                                  "4m 20s ago TEST1234567890ABCDEF for 29s, closest 300 m");
    EXPECT_GE(store.log_saves, 2);
  }
  int saves_before_restart = store.log_saves;

  Rig rig(store);                         // power cut and restart; one hour passes before anybody looks
  rig.clock.epoch = SOME_MORNING + 3600;
  // first heard 122 s and 1 s after the first start
  EXPECT_EQ(rig.run("det log"), "57m 58s ago possible \"TELLO-5A3F21\" for 19s\n"
                                "59m 59s ago TEST1234567890ABCDEF for 29s, closest 300 m");
  EXPECT_EQ(rig.tracker.visibleCount(), 0);
  EXPECT_TRUE(rig.sink.alerts().empty());
  rig.wait(2 * det::LOG_SAVE_INTERVAL_MILLIS);
  EXPECT_EQ(store.log_saves, saves_before_restart);   // reading it back is not a change
}

TEST(SavedLog, WithoutASetClockTheAgeIsNotInvented) {
  FakeStore store;
  {
    Rig rig(store);                       // the clock was never set
    rig.run("det update off");
    rig.run("det on");
    rig.hearNetworkFor(20000, networkFrame("TELLO-5A3F21"));
    rig.wait(det::LOST_AFTER_MILLIS + det::LOG_SAVE_INTERVAL_MILLIS);
  }
  {
    Rig rig(store);
    rig.clock.epoch = SOME_MORNING;       // set now, but it was not when the entry was made
    EXPECT_EQ(rig.run("det log"), "before restart: possible \"TELLO-5A3F21\" for 19s");
  }

  FakeStore second_store;
  {
    Rig rig(second_store);
    rig.clock.epoch = SOME_MORNING;       // set when the entry was made ...
    rig.run("det update off");
    rig.run("det on");
    rig.hearNetworkFor(20000, networkFrame("TELLO-5A3F21"));
    rig.wait(det::LOST_AFTER_MILLIS + det::LOG_SAVE_INTERVAL_MILLIS);
  }
  Rig rig(second_store);                  // ... but not yet after the restart
  EXPECT_EQ(rig.run("det log"), "before restart: possible \"TELLO-5A3F21\" for 19s");
  rig.clock.epoch = SOME_MORNING + 7200;  // the app connects and sets it
  EXPECT_EQ(rig.run("det log"), "1h 59m ago possible \"TELLO-5A3F21\" for 19s");
}

TEST(SavedLog, ClockSetAfterTheDetectionStillDatesIt) {
  FakeStore store;
  {
    Rig rig(store);
    rig.run("det update off");
    rig.run("det on");
    rig.hearNetworkFor(20000, networkFrame("TELLO-5A3F21"));  // heard while the clock was not set
    rig.clock.epoch = SOME_MORNING;                           // then the GPS gets a fix
    rig.wait(det::LOST_AFTER_MILLIS + det::LOG_SAVE_INTERVAL_MILLIS);
  }
  Rig rig(store);
  rig.clock.epoch = SOME_MORNING + 3600;
  EXPECT_EQ(rig.run("det log"), "1h 00m ago possible \"TELLO-5A3F21\" for 19s");
}

TEST(SavedLog, DroneStillThereAtThePowerCutIsKeptWithWhatWasKnown) {
  FakeStore store;
  {
    Rig rig(store);
    rig.clock.epoch = SOME_MORNING;
    rig.run("det update 60");
    rig.run("det on");
    rig.hearBeaconFor(200000);            // announced, three updates; then the power fails
    EXPECT_NE(rig.run("det log").find("still here"), std::string::npos);
  }
  Rig rig(store);
  rig.clock.epoch = SOME_MORNING + 600;
  // as of the last write, which followed the third update
  EXPECT_EQ(rig.run("det log"), "9m 59s ago TEST1234567890ABCDEF for 3m 02s");
}

TEST(SavedLog, IsWrittenOnlyWhenItChangesAndNotTooOften) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");

  rig.wait(300000);
  EXPECT_EQ(store.log_saves, 0);          // nothing detected, nothing written

  rig.backend.receiveNetwork(networkFrame("TELLO-5A3F21"));
  rig.advance(100);
  EXPECT_EQ(store.log_saves, 0);          // a moment is left for events that come together
  rig.hearNetworkFor(det::LOG_SAVE_DELAY_MILLIS + 1000, networkFrame("TELLO-5A3F21"));
  EXPECT_EQ(store.log_saves, 1);

  // a busy time: eight more networks come and go within half a minute
  for (int i = 0; i < 8; i++) {
    Address address = { { 0x60, 0x60, 0x1F, 0x00, 0x01, (uint8_t)i } };
    rig.backend.receiveNetwork(networkFrame("TELLO-00000" + std::to_string(i), address));
    rig.advance(2000);
  }
  EXPECT_EQ(store.log_saves, 1);          // still inside the interval
  rig.wait(det::LOG_SAVE_INTERVAL_MILLIS);
  EXPECT_EQ(store.log_saves, 2);          // one write for all of them

  rig.wait(det::LOST_AFTER_MILLIS + 2 * det::LOG_SAVE_INTERVAL_MILLIS);   // all of them gone and written
  rig.hearBeaconFor(60000);               // a drone appears and stays
  int saves_after_it_appeared = store.log_saves;
  rig.hearBeaconFor(120000);              // frames alone change nothing worth keeping
  EXPECT_EQ(store.log_saves, saves_after_it_appeared);
}

TEST(SavedLog, SwitchingDetectionOffSavesTheEndOfOpenEntries) {
  FakeStore store;
  {
    Rig rig(store);
    rig.clock.epoch = SOME_MORNING;
    rig.run("det update off");
    rig.run("det on");
    rig.hearNetworkFor(40000, networkFrame("TELLO-5A3F21"));
    rig.run("det off");
    rig.wait(det::LOG_SAVE_INTERVAL_MILLIS);   // detection is off, the log is still written
  }
  Rig rig(store);
  rig.clock.epoch = SOME_MORNING + 600;
  EXPECT_EQ(rig.run("det log"), "9m 59s ago possible \"TELLO-5A3F21\" for 39s");
}

TEST(SavedLog, CanBeCleared) {
  FakeStore store;
  {
    Rig rig(store);
    rig.run("det update off");
    rig.run("det on");
    rig.hearNetworkFor(20000, networkFrame("TELLO-5A3F21"));
    rig.wait(det::LOST_AFTER_MILLIS + det::LOG_SAVE_INTERVAL_MILLIS);
    EXPECT_EQ(rig.run("det log clear"), "Log cleared");
    EXPECT_EQ(rig.run("det log"), "No detections yet");
    rig.wait(det::LOG_SAVE_INTERVAL_MILLIS);
  }
  Rig rig(store);
  EXPECT_EQ(rig.run("det log"), "No detections yet");
}

TEST(SavedLog, NewDetectionsFollowTheRestoredOnes) {
  FakeStore store;
  {
    Rig rig(store);
    rig.clock.epoch = SOME_MORNING;
    rig.run("det update off");
    rig.run("det on");
    rig.hearNetworkFor(20000, networkFrame("TELLO-5A3F21"));
    rig.wait(det::LOST_AFTER_MILLIS + det::LOG_SAVE_INTERVAL_MILLIS);
  }
  Rig rig(store);
  rig.clock.epoch = SOME_MORNING + 3600;
  rig.run("det update off");
  rig.run("det on");
  rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon());
  rig.advance(100);
  EXPECT_EQ(rig.run("det log"), "0s ago TEST1234567890ABCDEF, still here\n"
                                "59m 59s ago possible \"TELLO-5A3F21\" for 19s");

  // twenty new detections push the old one out, as before
  for (int i = 0; i < det::LOG_CAPACITY; i++) {
    rig.backend.receive(det::TRANSPORT_WIFI, wifiBeacon("TEST-LOG-" + std::to_string(i)), (uint8_t)(0x20 + i));
    rig.wait(det::LOST_AFTER_MILLIS + 11000);
  }
  EXPECT_EQ(rig.run("det log all").find("TELLO-5A3F21"), std::string::npos);
}

TEST(SavedLog, DamagedDataGivesAnEmptyLog) {
  FakeStore store;
  {
    Rig rig(store);
    rig.clock.epoch = SOME_MORNING;
    rig.run("det update off");
    rig.run("det on");
    rig.hearNetworkFor(20000, networkFrame("TELLO-5A3F21"));
    rig.wait(det::LOST_AFTER_MILLIS + det::LOG_SAVE_INTERVAL_MILLIS);
  }
  ASSERT_EQ(store.stored_log.size(), det::LOG_BLOB_HEADER_SIZE + det::LOG_BLOB_ENTRY_SIZE);
  const Bytes good = store.stored_log;

  auto logAfterRestart = [&store](const Bytes& data) {
    store.stored_log = data;
    Rig rig(store);
    return rig.run("det log");
  };
  EXPECT_NE(logAfterRestart(good), "No detections yet");

  Bytes cut(good.begin(), good.end() - 1);
  EXPECT_EQ(logAfterRestart(cut), "No detections yet");
  Bytes wrong_magic = good;
  wrong_magic[0] = 'X';
  EXPECT_EQ(logAfterRestart(wrong_magic), "No detections yet");
  Bytes too_many = good;
  too_many[3] = det::LOG_CAPACITY + 1;
  EXPECT_EQ(logAfterRestart(too_many), "No detections yet");
  Bytes bad_label = good;
  bad_label[det::LOG_BLOB_HEADER_SIZE + 16 + 2] = 0x07;
  EXPECT_EQ(logAfterRestart(bad_label), "No detections yet");
  Bytes endless_label = good;
  for (size_t i = det::LOG_BLOB_HEADER_SIZE + 16; i < endless_label.size(); i++) {
    endless_label[i] = 'x';
  }
  EXPECT_EQ(logAfterRestart(endless_label), "No detections yet");

  uint32_t state = 4242;                  // random bytes never crash and never show nonsense
  for (int round = 0; round < 2000; round++) {
    Bytes noise = good;
    for (int k = 0; k < 4; k++) {
      state = state * 1664525u + 1013904223u;
      noise[(state >> 8) % noise.size()] = (uint8_t)(state >> 24);
    }
    store.stored_log = noise;
    Rig rig(store);
    std::string shown = rig.run("det log");
    for (char c : shown) {
      ASSERT_TRUE(c == '\n' || (c >= 0x20 && c < 0x7F)) << "round " << round;
    }
  }
}

TEST(SavedLog, StorageFailureIsVisible) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update off");
  rig.run("det on");
  store.can_save = false;
  rig.hearNetworkFor(10000, networkFrame("TELLO-5A3F21"));
  EXPECT_NE(rig.run("det").find("\nlog NOT saved: storage error"), std::string::npos);

  store.can_save = true;                  // the next change is written again
  rig.wait(det::LOST_AFTER_MILLIS + det::LOG_SAVE_INTERVAL_MILLIS);
  EXPECT_EQ(rig.run("det").find("log NOT saved"), std::string::npos);
  EXPECT_EQ(store.log_saves, 1);
}

/* -------------------------------------- settings -------------------------------------- */

TEST(DetectorSettings, RoundTrip) {
  const uint16_t intervals[] = { 0, 10, 60, 3600 };
  for (int bits = 0; bits < 16; bits++) {
    for (uint16_t interval : intervals) {
      Settings original;
      original.autostart = bits & 1;
      original.wifi_enabled = bits & 2;
      original.ble_enabled = bits & 4;
      original.possible_enabled = bits & 8;
      original.update_secs = interval;
      if (!original.wifi_enabled && !original.ble_enabled) {
        continue;   // not a state the module can reach
      }
      uint8_t blob[det::SETTINGS_BLOB_SIZE];
      det::encodeSettings(original, blob);

      Settings decoded;
      ASSERT_TRUE(det::decodeSettings(blob, sizeof(blob), decoded));
      EXPECT_EQ(decoded.autostart, original.autostart);
      EXPECT_EQ(decoded.wifi_enabled, original.wifi_enabled);
      EXPECT_EQ(decoded.ble_enabled, original.ble_enabled);
      EXPECT_EQ(decoded.update_secs, original.update_secs);
      EXPECT_EQ(decoded.possible_enabled, original.possible_enabled);
    }
  }
}

TEST(DetectorSettings, FileFromBeforePossibleDronesKeepsThemOn) {
  // stage C wrote version 2: update interval, but no "possible drone" switch
  const uint8_t version_2[det::SETTINGS_BLOB_SIZE] = { 'D', 'T', 2, 0x02 | 0x04, 30, 0 };
  Settings decoded;
  decoded.possible_enabled = false;
  ASSERT_TRUE(det::decodeSettings(version_2, sizeof(version_2), decoded));
  EXPECT_TRUE(decoded.possible_enabled);
  EXPECT_EQ(decoded.update_secs, 30);

  const uint8_t from_the_future[det::SETTINGS_BLOB_SIZE] = { 'D', 'T', 4, 0x02 | 0x04, 30, 0 };
  EXPECT_FALSE(det::decodeSettings(from_the_future, sizeof(from_the_future), decoded));
}

TEST(DetectorSettings, FileFromTheFirstVersionIsStillRead) {
  // stage A wrote version 1: no update interval
  const uint8_t version_1[det::SETTINGS_BLOB_SIZE] = { 'D', 'T', 1, 0x01 | 0x04 };
  Settings decoded;
  ASSERT_TRUE(det::decodeSettings(version_1, sizeof(version_1), decoded));
  EXPECT_TRUE(decoded.autostart);
  EXPECT_FALSE(decoded.wifi_enabled);
  EXPECT_TRUE(decoded.ble_enabled);
  EXPECT_EQ(decoded.update_secs, det::DEFAULT_UPDATE_SECS);
}

TEST(DetectorSettings, DamagedDataKeepsDefaults) {
  uint8_t blob[det::SETTINGS_BLOB_SIZE];
  Settings valid;
  valid.autostart = true;
  det::encodeSettings(valid, blob);

  Settings result;
  EXPECT_FALSE(det::decodeSettings(blob, 3, result));               // truncated file
  uint8_t wrong_magic[det::SETTINGS_BLOB_SIZE] = { 0xFF, 0xFF, 2, 1 };
  EXPECT_FALSE(det::decodeSettings(wrong_magic, sizeof(wrong_magic), result));
  uint8_t unknown_version[det::SETTINGS_BLOB_SIZE];
  memcpy(unknown_version, blob, sizeof(blob));
  unknown_version[2] = 99;
  EXPECT_FALSE(det::decodeSettings(unknown_version, sizeof(unknown_version), result));
  uint8_t no_radio[det::SETTINGS_BLOB_SIZE] = { 'D', 'T', 2, 0x01 };
  EXPECT_FALSE(det::decodeSettings(no_radio, sizeof(no_radio), result));
  uint8_t bad_interval[det::SETTINGS_BLOB_SIZE] = { 'D', 'T', 2, 0x06, 3, 0 };   // 3 s is below the minimum
  EXPECT_FALSE(det::decodeSettings(bad_interval, sizeof(bad_interval), result));

  EXPECT_FALSE(result.autostart);
  EXPECT_TRUE(result.wifi_enabled);
  EXPECT_TRUE(result.ble_enabled);
  EXPECT_EQ(result.update_secs, det::DEFAULT_UPDATE_SECS);
}

/* ------------------------------------ small helpers ------------------------------------ */

TEST(DetectorFormat, Durations) {
  char text[16];
  det::formatDuration(45, text, sizeof(text));
  EXPECT_STREQ(text, "45s");
  det::formatDuration(12 * 60 + 5, text, sizeof(text));
  EXPECT_STREQ(text, "12m 05s");
  det::formatDuration(3 * 3600 + 7 * 60, text, sizeof(text));
  EXPECT_STREQ(text, "3h 07m");
  det::formatDuration(2 * 86400 + 4 * 3600, text, sizeof(text));
  EXPECT_STREQ(text, "2d 04h");
}

TEST(DetectorFormat, Coordinates) {
  char text[16];
  det::formatCoordinate(522296756, text, sizeof(text));
  EXPECT_STREQ(text, "52.22968");
  det::formatCoordinate(-706482700, text, sizeof(text));
  EXPECT_STREQ(text, "-70.64827");
  det::formatCoordinate(50, text, sizeof(text));
  EXPECT_STREQ(text, "0.00001");
  det::formatCoordinate(1800000000, text, sizeof(text));
  EXPECT_STREQ(text, "180.00000");
  det::formatCoordinate(-2147483647 - 1, text, sizeof(text));   // must not overflow
  EXPECT_STREQ(text, "-214.74836");
}

TEST(DetectorFormat, Distances) {
  char text[16];
  det::formatDistance(7.4f, text, sizeof(text));
  EXPECT_STREQ(text, "7 m");
  det::formatDistance(84.0f, text, sizeof(text));
  EXPECT_STREQ(text, "84 m");
  det::formatDistance(297.8f, text, sizeof(text));
  EXPECT_STREQ(text, "300 m");
  det::formatDistance(664.2f, text, sizeof(text));
  EXPECT_STREQ(text, "660 m");
  det::formatDistance(1141.0f, text, sizeof(text));
  EXPECT_STREQ(text, "1.1 km");
  det::formatDistance(25340.0f, text, sizeof(text));
  EXPECT_STREQ(text, "25.3 km");
}

TEST(DetectorGeometry, DistanceAndBearing) {
  det::Position origin = { true, 0, 0 };
  det::Distance north = det::distanceTo(origin, 10000000, 0);          // one degree north
  ASSERT_TRUE(north.valid);
  EXPECT_NEAR(north.meters, 111320.0f, 1.0f);
  EXPECT_EQ(north.bearing_deg, 0);

  det::Position at_60_north = { true, 600000000, 0 };
  det::Distance east = det::distanceTo(at_60_north, 600000000, 10000000);   // one degree east at 60 N
  EXPECT_NEAR(east.meters, 55660.0f, 5.0f);
  EXPECT_EQ(east.bearing_deg, 90);

  det::Position warsaw = { true, OWN_LAT_E7, OWN_LON_E7 };
  det::Distance south_west = det::distanceTo(warsaw, 522200000, 210000000);
  EXPECT_NEAR(south_west.meters, 1141.3f, 1.0f);
  EXPECT_EQ(south_west.bearing_deg, 227);
  EXPECT_STREQ(det::compassPoint(south_west.bearing_deg), "SW");

  det::Position before_date_line = { true, 0, 1799990000 };
  det::Distance across = det::distanceTo(before_date_line, 0, -1799990000);   // 0.002 degrees further east
  EXPECT_NEAR(across.meters, 222.6f, 1.0f);
  EXPECT_EQ(across.bearing_deg, 90);

  det::Position unknown = { false, 0, 0 };
  EXPECT_FALSE(det::distanceTo(unknown, 10000000, 0).valid);
}

TEST(DetectorGeometry, CompassPoints) {
  EXPECT_STREQ(det::compassPoint(0), "N");
  EXPECT_STREQ(det::compassPoint(22), "N");
  EXPECT_STREQ(det::compassPoint(23), "NE");
  EXPECT_STREQ(det::compassPoint(90), "E");
  EXPECT_STREQ(det::compassPoint(135), "SE");
  EXPECT_STREQ(det::compassPoint(180), "S");
  EXPECT_STREQ(det::compassPoint(225), "SW");
  EXPECT_STREQ(det::compassPoint(270), "W");
  EXPECT_STREQ(det::compassPoint(315), "NW");
  EXPECT_STREQ(det::compassPoint(338), "N");
  EXPECT_STREQ(det::compassPoint(359), "N");
}

/* -------------------- the work moves to another board and back (cmdch::Module) -------------------- */

TEST(DetectorHandover, APausedDetectorNeitherListensNorStartsByItselfNorTakesCommands) {
  FakeStore store;
  store.has_data = true;
  store.stored.autostart = true;
  Rig rig(store);
  EXPECT_TRUE(rig.detector.wantsToWork());   // not listening yet, but it is to start: that moves along

  rig.detector.pause();
  rig.advance(60000);
  EXPECT_FALSE(rig.backend.wifi_on);
  EXPECT_TRUE(rig.sink.messages.empty());
  int saves = store.saves;
  EXPECT_EQ(rig.run("det autostart off"), "Detect is paused: the detector unit has taken over");
  EXPECT_EQ(store.saves, saves);   // the files are the other board's now

  rig.detector.resume(true);
  rig.advance(100);
  EXPECT_FALSE(rig.backend.wifi_on);   // a moment later, not in the call
  rig.advance(det::RESUME_DELAY_MILLIS);
  EXPECT_TRUE(rig.backend.wifi_on);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0], "Detect started: wifi scanning, ble scanning");   // (no "after reboot")
}

TEST(DetectorHandover, PausingStopsTheRadioAndWritesTheLogAtOnce) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");
  rig.hearBeaconFor(4000);
  ASSERT_EQ(rig.tracker.logCount(), 1);
  int log_saves = store.log_saves;
  EXPECT_TRUE(rig.detector.wantsToWork());

  rig.detector.pause();
  EXPECT_FALSE(rig.backend.wifi_on);
  EXPECT_FALSE(rig.backend.ble_on);
  EXPECT_EQ(store.log_saves, log_saves + 1);   // the entry was closed and written, without the usual delays
  rig.advance(120000);
  EXPECT_EQ(store.log_saves, log_saves + 1);   // and nothing is written while paused

  rig.detector.resume(false);   // the other board had it switched off
  rig.advance(60000);
  EXPECT_FALSE(rig.detector.isRunning());
  EXPECT_FALSE(rig.detector.wantsToWork());
  EXPECT_EQ(rig.tracker.logCount(), 1);   // read back from the store
  EXPECT_NE(rig.run("det log").find("TEST1234567890ABCDEF for "), std::string::npos);
}

TEST(DetectorHandover, ResumingTakesWhatIsStoredNowAndAutostartIsOnlyAboutARestart) {
  FakeStore store;
  Rig rig(store);
  rig.run("det update 120");
  rig.detector.pause();

  store.stored.update_secs = 300;   // the other board changed the settings meanwhile
  store.stored.autostart = true;
  store.stored_log.clear();
  rig.detector.resume(false);
  EXPECT_EQ(rig.detector.settings().update_secs, 300);
  EXPECT_TRUE(rig.detector.settings().autostart);
  rig.advance(60000);
  EXPECT_FALSE(rig.detector.isRunning());
  EXPECT_TRUE(rig.sink.alerts().empty());
}

TEST(DetectorHandover, AFailedStartAfterTakingOverIsToldAndTheWishStays) {
  FakeStore store;
  Rig rig(store);
  rig.detector.pause();
  rig.backend.wifi_can_start = false;
  rig.backend.ble_can_start = false;
  rig.detector.resume(true);
  rig.advance(100);
  rig.advance(det::RESUME_DELAY_MILLIS);
  ASSERT_EQ(rig.sink.alerts().size(), 1u);
  EXPECT_EQ(rig.sink.alerts()[0].rfind("Detect start FAILED: ", 0), 0u);
  EXPECT_FALSE(rig.detector.isRunning());
  EXPECT_TRUE(rig.detector.wantsToWork());   // another board may be able to
  rig.run("det off");
  EXPECT_FALSE(rig.detector.wantsToWork());
}
