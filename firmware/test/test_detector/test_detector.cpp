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

struct Message {
  std::string text;
  bool is_alert;
};

class CaptureSink : public cmdch::Sink {
public:
  std::vector<Message> messages;

  void deliver(const char* text, bool is_alert) override { messages.push_back({ text, is_alert }); }

  std::string last() const { return messages.empty() ? "" : messages.back().text; }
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

  template <size_t N>
  void receive(uint8_t transport, const uint8_t (&data)[N], uint8_t last_address_byte = 0xDC, int8_t rssi = -61,
               uint8_t channel = 6) {
    det::Frame frame;
    memset(&frame, 0, sizeof(frame));
    frame.transport = transport;
    frame.rssi = rssi;
    frame.channel = transport == det::TRANSPORT_WIFI ? channel : 0;
    const uint8_t address[6] = { 0x02, 0x45, 0x6D, 0xFF, 0xDD, last_address_byte };
    memcpy(frame.address, address, 6);
    frame.len = N;
    memcpy(frame.data, data, N);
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

// A module wired to a command channel, as in the firmware. The constructor runs the
// first main loop pass, which is when the firmware's boot timers start.
struct Rig {
  CaptureSink sink;
  FakeBackend backend;
  FakeStore& store;
  DetectorModule detector;
  CommandChannel channel;
  uint32_t now;

  explicit Rig(FakeStore& shared_store, uint32_t boot_time = 1000)
      : store(shared_store), detector(backend, shared_store), channel(sink, 154), now(boot_time) {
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
      answer += (answer.empty() ? "" : "\n") + sink.messages[i].text;
    }
    return answer;
  }

  void advance(uint32_t millis) {
    now += millis;
    channel.loop(now);
  }
};

}  // namespace

TEST(Detector, IsOffAfterBootByDefault) {
  FakeStore store;
  Rig rig(store);

  rig.advance(60000);
  EXPECT_FALSE(rig.detector.isRunning());
  EXPECT_FALSE(rig.backend.wifi_on);
  EXPECT_FALSE(rig.backend.ble_on);
  EXPECT_EQ(rig.run("det"), "detect OFF, autostart off\nradios: wifi on, ble on");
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
  EXPECT_EQ(after_reboot.run("det"), "detect OFF, autostart off\nradios: wifi on, ble off");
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
            "rid: 0 decoded, 0 rejected");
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
  EXPECT_EQ(rig.run("det frobnicate"), "Usage: det [on|off|rid|ch|selftest] | det autostart|wifi|ble on|off");
  EXPECT_EQ(rig.run("detect"), "Unknown command 'detect'. Send 'help'.");
}

TEST(Detector, HelpListsTheCommands) {
  FakeStore store;
  Rig rig(store);

  std::string help = rig.run("help");
  EXPECT_NE(help.find("det - detection state; det on|off"), std::string::npos);
  EXPECT_NE(help.find("det autostart on|off"), std::string::npos);
}

/* --------------------------- Remote ID through the detector --------------------------- */

TEST(DetectorRemoteId, NothingHeardYet) {
  FakeStore store;
  Rig rig(store);
  EXPECT_EQ(rig.run("det rid"), "No Remote ID heard yet");
}

TEST(DetectorRemoteId, BluetoothMessagesBuildUpOnePicture) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_BLE, rid_vectors::S1_BLE_LOCATION);
  rig.advance(100);
  EXPECT_EQ(rig.detector.decodedFrames(), 1u);
  EXPECT_EQ(rig.run("det rid"),
            "(identifier not heard yet)\n"
            "via BLE, rssi -61, 0s ago\n"
            "drone 52.22968,21.01223 height 85 m, 12.5 m/s, 215 deg");

  rig.backend.receive(det::TRANSPORT_BLE, rid_vectors::S1_BLE_BASIC_SERIAL);
  rig.backend.receive(det::TRANSPORT_BLE, rid_vectors::S1_BLE_SYSTEM);
  rig.backend.receive(det::TRANSPORT_BLE, rid_vectors::S1_BLE_OPERATOR_ID);
  rig.advance(100);
  rig.advance(3000);
  EXPECT_EQ(rig.detector.decodedFrames(), 4u);
  EXPECT_EQ(rig.run("det rid"),
            "TEST1234567890ABCDEF multirotor, airborne\n"
            "via BLE, rssi -61, 3s ago\n"
            "drone 52.22968,21.01223 height 85 m, 12.5 m/s, 215 deg\n"
            "takeoff 52.23100,21.00500\n"
            "operator POL1234567890ABC");
}

TEST(DetectorRemoteId, WifiBeaconAndNanCarryEverythingAtOnce) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_WIFI, rid_vectors::S1_WIFI_BEACON, 0xDC, -72, 11);
  rig.advance(100);
  EXPECT_EQ(rig.run("det rid"),
            "TEST1234567890ABCDEF multirotor, airborne\n"
            "via WiFi ch 11, rssi -72, 0s ago\n"
            "drone 52.22968,21.01223 height 85 m, 12.5 m/s, 215 deg\n"
            "takeoff 52.23100,21.00500\n"
            "operator POL1234567890ABC");

  rig.backend.receive(det::TRANSPORT_WIFI, rid_vectors::S1_WIFI_NAN);
  rig.advance(100);
  EXPECT_EQ(rig.detector.decodedFrames(), 2u);
  EXPECT_NE(rig.run("det rid").find("via WiFi ch 6, rssi -61"), std::string::npos);
}

TEST(DetectorRemoteId, AnotherTransmitterStartsAFreshPicture) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  rig.backend.receive(det::TRANSPORT_BLE, rid_vectors::S1_BLE_BASIC_SERIAL, 0x01);
  rig.backend.receive(det::TRANSPORT_BLE, rid_vectors::S1_BLE_LOCATION, 0x02);   // a different address
  rig.advance(100);

  const det::LastSeen& last = rig.detector.lastSeen();
  EXPECT_EQ(last.address[5], 0x02);
  EXPECT_FALSE(last.has_id);          // the identifier belonged to the other transmitter
  EXPECT_TRUE(last.has_location);
}

TEST(DetectorRemoteId, DamagedFramesAreCountedAndChangeNothing) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");

  uint8_t damaged[sizeof(rid_vectors::S1_BLE_LOCATION)];
  memcpy(damaged, rid_vectors::S1_BLE_LOCATION, sizeof(damaged));
  int32_t impossible_latitude = 950000000;
  memcpy(&damaged[6 + 5], &impossible_latitude, 4);   // 6 bytes of advertisement header, then the message
  rig.backend.receive(det::TRANSPORT_BLE, damaged);
  rig.advance(100);

  EXPECT_EQ(rig.detector.decodedFrames(), 0u);
  EXPECT_EQ(rig.detector.rejectedFrames(), 1u);
  EXPECT_FALSE(rig.detector.lastSeen().valid);
  EXPECT_NE(rig.run("det").find("rid: 0 decoded, 1 rejected"), std::string::npos);
}

TEST(DetectorRemoteId, StatusShowsCountsAndAgeOfTheLastFrame) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");
  rig.backend.receive(det::TRANSPORT_WIFI, rid_vectors::S1_WIFI_BEACON);
  rig.backend.counters.dropped_frames = 3;
  rig.advance(100);
  rig.advance(42000);

  std::string status = rig.run("det");
  EXPECT_NE(status.find("rid: 1 decoded, 0 rejected, last 42s ago"), std::string::npos);
  EXPECT_NE(status.find("dropped: 3 frames"), std::string::npos);
}

TEST(DetectorRemoteId, ABurstIsWorkedOffOverSeveralPasses) {
  FakeStore store;
  Rig rig(store);
  rig.run("det on");
  for (int i = 0; i < 3 * det::MAX_FRAMES_PER_PASS; i++) {
    rig.backend.receive(det::TRANSPORT_BLE, rid_vectors::S1_BLE_LOCATION);
  }

  rig.advance(10);
  EXPECT_EQ(rig.detector.decodedFrames(), (uint32_t)det::MAX_FRAMES_PER_PASS);   // the main loop stays responsive
  rig.advance(10);
  rig.advance(10);
  EXPECT_EQ(rig.detector.decodedFrames(), (uint32_t)(3 * det::MAX_FRAMES_PER_PASS));
  EXPECT_TRUE(rig.backend.frames.empty());
}

TEST(DetectorRemoteId, FramesAreNotFetchedWhileDetectionIsOff) {
  FakeStore store;
  Rig rig(store);
  rig.backend.receive(det::TRANSPORT_BLE, rid_vectors::S1_BLE_LOCATION);
  rig.advance(1000);
  EXPECT_EQ(rig.detector.decodedFrames(), 0u);
  EXPECT_EQ(rig.backend.frames.size(), 1u);
}

TEST(DetectorRemoteId, SelfTestPassesWithoutRadioAndLeavesNoTrace) {
  FakeStore store;
  Rig rig(store);

  EXPECT_EQ(rig.run("det selftest"),
            "selftest OK\n"
            "ble ok, wifi beacon ok, wifi nan ok\n"
            "damaged frame rejected");
  EXPECT_FALSE(rig.detector.isRunning());
  EXPECT_EQ(rig.detector.decodedFrames(), 0u);
  EXPECT_EQ(rig.detector.rejectedFrames(), 0u);
  EXPECT_EQ(rig.run("det rid"), "No Remote ID heard yet");

  // with real data present, the self-test must not disturb it
  rig.run("det on");
  rig.backend.receive(det::TRANSPORT_WIFI, rid_vectors::S1_WIFI_BEACON, 0x77);
  rig.advance(100);
  std::string before = rig.run("det rid");
  rig.run("det selftest");
  EXPECT_EQ(rig.run("det rid"), before);
  EXPECT_EQ(rig.detector.decodedFrames(), 1u);
  EXPECT_EQ(rig.detector.lastSeen().address[5], 0x77);
}

TEST(DetectorFormat, Coordinates) {
  char text[16];
  det::formatCoordinate(522296756, text, sizeof(text));
  EXPECT_STREQ(text, "52.22968");
  det::formatCoordinate(-706482700, text, sizeof(text));
  EXPECT_STREQ(text, "-70.64827");
  det::formatCoordinate(50, text, sizeof(text));
  EXPECT_STREQ(text, "0.00001");
  det::formatCoordinate(-49, text, sizeof(text));
  EXPECT_STREQ(text, "-0.00000");
  det::formatCoordinate(1800000000, text, sizeof(text));
  EXPECT_STREQ(text, "180.00000");
  det::formatCoordinate(-2147483647 - 1, text, sizeof(text));   // must not overflow
  EXPECT_STREQ(text, "-214.74836");
}

TEST(DetectorSettings, RoundTrip) {
  for (int bits = 0; bits < 8; bits++) {
    Settings original;
    original.autostart = bits & 1;
    original.wifi_enabled = bits & 2;
    original.ble_enabled = bits & 4;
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
  }
}

TEST(DetectorSettings, DamagedDataKeepsDefaults) {
  uint8_t blob[det::SETTINGS_BLOB_SIZE];
  Settings valid;
  valid.autostart = true;
  det::encodeSettings(valid, blob);

  Settings result;
  EXPECT_FALSE(det::decodeSettings(blob, 3, result));               // truncated file
  uint8_t wrong_magic[det::SETTINGS_BLOB_SIZE] = { 0xFF, 0xFF, 1, 1 };
  EXPECT_FALSE(det::decodeSettings(wrong_magic, sizeof(wrong_magic), result));
  blob[2] = 99;                                                     // unknown version
  EXPECT_FALSE(det::decodeSettings(blob, sizeof(blob), result));
  uint8_t no_radio[det::SETTINGS_BLOB_SIZE] = { 'D', 'T', 1, 0x01 };
  EXPECT_FALSE(det::decodeSettings(no_radio, sizeof(no_radio), result));

  EXPECT_FALSE(result.autostart);
  EXPECT_TRUE(result.wifi_enabled);
  EXPECT_TRUE(result.ble_enabled);
}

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
