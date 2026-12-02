#include <gtest/gtest.h>

#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "../../examples/companion_radio/cmd_channel/CommandChannel.h"
#include "../../examples/companion_radio/detector/DetectorModule.h"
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
};

class FakePosition : public det::PositionSource {
public:
  det::Position position = { false, 0, 0 };

  det::Position ownPosition() override { return position; }

  void set(int32_t lat_e7, int32_t lon_e7) { position = { true, lat_e7, lon_e7 }; }
};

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
  std::vector<det::Track> tracks;
  std::vector<det::LogEntry> log;
  det::Tracker tracker;
  DetectorModule detector;
  CommandChannel channel;
  uint32_t now;

  explicit Rig(FakeStore& shared_store, uint32_t boot_time = 1000)
      : store(shared_store), tracks(det::TRACK_CAPACITY), log(det::LOG_CAPACITY),
        tracker(tracks.data(), det::TRACK_CAPACITY, log.data(), det::LOG_CAPACITY),
        detector(backend, shared_store, tracker, position), channel(sink, 154), now(boot_time) {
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
    channel.loop(now);
  }

  // Lets time pass in small steps, as the main loop does.
  void wait(uint32_t millis, uint32_t step = 500) {
    for (uint32_t passed = 0; passed < millis; passed += step) {
      advance(step);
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
            "detect ON, autostart off, running 10s\n"
            "wifi: 1500 frames, 900 beacons, 300/s\n"
            "ble: 250 adverts, 50/s\n"
            "rid: 0 decoded, 0 rejected\n"
            "now: 0 drones | alerts: 0");
  EXPECT_GT(rig.backend.loops, 0);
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

TEST(Detector, CommandParsingIsForgiving) {
  FakeStore store;
  Rig rig(store);

  EXPECT_EQ(rig.run("Det  ON "), "Detect ON: wifi scanning, ble scanning");
  EXPECT_EQ(rig.run("/det Autostart ON"), "Autostart on");
  EXPECT_EQ(rig.run("det autostart"), "Usage: det autostart on|off");
  EXPECT_EQ(rig.run("det autostart maybe"), "Usage: det autostart on|off");
  EXPECT_EQ(rig.run("det frobnicate"),
            "Usage: det [on|off|list|log|ch|selftest] | det autostart|wifi|ble on|off | det update <s>|off");
  EXPECT_EQ(rig.run("detect"), "Unknown command 'detect'. Send 'help'.");
}

TEST(Detector, HelpListsTheCommands) {
  FakeStore store;
  Rig rig(store);

  std::string help = rig.run("help");
  EXPECT_NE(help.find("det - detection state; det on|off"), std::string::npos);
  EXPECT_NE(help.find("det list [n] - drones heard now"), std::string::npos);
  EXPECT_NE(help.find("det log [all] - past detections"), std::string::npos);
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
            "300 m N of you | takeoff 660 m NW");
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
            "1. TEST-ALPHA 300 m N, height 85 m, rssi -55, 2s ago\n"
            "2. TEST-BRAVO 570 m NE, height 85 m, rssi -80, 2s ago");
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
  EXPECT_EQ(rig.sink.alerts()[1], "DRONE TEST1234567890ABCDEF: 300 m N, height 85 m, rssi -61");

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

  EXPECT_EQ(rig.run("det list"), "1. TEST1234567890ABCDEF 300 m N, height 85 m, rssi -72, 7s ago");
  EXPECT_EQ(rig.run("det list 1"),
            "TEST1234567890ABCDEF multirotor, airborne\n"
            "RID WiFi ch 11, rssi -72, tracked 0s, last 7s ago\n"
            "drone 52.22968,21.01223 height 85 m, 12.5 m/s, 215 deg\n"
            "takeoff 52.23100,21.00500\n"
            "300 m N of you | takeoff 660 m NW\n"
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

/* -------------------------------------- settings -------------------------------------- */

TEST(DetectorSettings, RoundTrip) {
  const uint16_t intervals[] = { 0, 10, 60, 3600 };
  for (int bits = 0; bits < 8; bits++) {
    for (uint16_t interval : intervals) {
      Settings original;
      original.autostart = bits & 1;
      original.wifi_enabled = bits & 2;
      original.ble_enabled = bits & 4;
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
    }
  }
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
