// Randomised robustness test ("fuzzing") of the detector code on a PC.
//
// Meant to be built with AddressSanitizer and UndefinedBehaviorSanitizer, so any read or
// write outside a buffer, integer overflow or misaligned access stops the program with a
// report. On top of that the harness checks properties of its own (see the CHECK lines).
//
// Three parts:
//   1. decoders  - damaged and random frames straight into every decoding function
//   2. blobs     - damaged and random data into the settings / ignore list / log readers
//   3. system    - the whole detector (module, tracker, command channel, stored data) driven
//                  with random frames, commands, time steps, storage faults and power cuts,
//                  over several "restarts" that share the same stored files
//
// As a unit test it does a short run with a fixed seed. For long runs build it with
// -DDETECTOR_FUZZ_STANDALONE (see tools/analysis/fuzz/run_fuzz.sh):
//   fuzz [seed] [iterations per part]

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <deque>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "../../src/cmd_channel/CommandChannel.h"
#include "../../src/detector/DetectorModule.h"
#include "../../src/detector/DronePatterns.h"
#include "../../src/detector/FileLog.h"
#include "../../src/detector/RemoteId.h"
#include "../../src/detector/RemoteIdSamples.h"
#include "../../src/detector/SealedStore.h"
#include "../../src/detector/Tracker.h"
#include "../../src/guard/GuardFrames.h"
#include "../../src/guard/GuardModule.h"
#include "../../src/guard/GuardStore.h"
#include "../test_remote_id/rid_test_vectors.h"

namespace {

#define CHECK(condition, ...)                                   \
  do {                                                          \
    if (!(condition)) {                                         \
      fprintf(stderr, "CHECK FAILED %s:%d: %s\n  ", __FILE__, __LINE__, #condition); \
      fprintf(stderr, __VA_ARGS__);                             \
      fprintf(stderr, "\n");                                    \
      abort();                                                  \
    }                                                           \
  } while (0)

static std::mt19937 rng;

static uint32_t randomBelow(uint32_t limit) {
  return limit == 0 ? 0 : (uint32_t)(rng() % limit);
}

static bool chance(uint32_t one_in) {
  return randomBelow(one_in) == 0;
}

typedef std::vector<uint8_t> Bytes;

static long watch_lists_read = 0;   // damaged records of watched networks that still read as a list
static long pwnagotchis_read = 0;   // frames of the decoder test that were read as a Pwnagotchi's

/* ------------------------------------ seed frames ------------------------------------ */

struct Seed {
  uint8_t transport;
  Bytes data;
};

#define SEED(transport, array) { transport, Bytes(array, array + sizeof(array)) }

static const uint8_t NETWORK_BEACON[] = {
  0x80, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x60, 0x60, 0x1F, 0x53, 0x54, 0x01,
  0x60, 0x60, 0x1F, 0x53, 0x54, 0x01, 0x00, 0x00, 0,    0,    0,    0,    0,    0,    0,    0,
  0x64, 0x00, 0x01, 0x04, 0x00, 14,   'T',  'E',  'L',  'L',  'O',  '-',  'F',  'U',  'Z',  'Z',
  '0',  '0',  '0',  '1',  0x03, 0x01, 0x06,
};

// A Pwnagotchi announcing itself: its fixed sender address, its description as element 222.
static const uint8_t PWNAGOTCHI_BEACON[] = {
  0x80, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xDE, 0xAD, 0xBE, 0xEF, 0xDE, 0xAD,
  0xB8, 0x27, 0xEB, 0x12, 0x34, 0x56, 0x00, 0x00, 0,    0,    0,    0,    0,    0,    0,    0,
  0x64, 0x00, 0x11, 0x04, 224,  4,    'i',  'd',  'i',  'd',  222,  27,   '{',  '"',  'n',  'a',
  'm',  'e',  '"',  ':',  '"',  'f',  'u',  'z',  'z',  'y',  '"',  ',',  '"',  'v',  '"',  ':',
  '"',  '1',  '.',  '5',  '"',  '}',  ' ',
};

static std::vector<Seed> makeSeeds() {
  std::vector<Seed> seeds = {
    SEED(det::TRANSPORT_WIFI, rid_vectors::S1_WIFI_BEACON),
    SEED(det::TRANSPORT_WIFI, rid_vectors::S1_WIFI_NAN),
    SEED(det::TRANSPORT_WIFI, rid_vectors::NAN_SYNC_BEACON),
    SEED(det::TRANSPORT_BLE, rid_vectors::S1_BLE_BASIC_SERIAL),
    SEED(det::TRANSPORT_BLE, rid_vectors::S1_BLE_LOCATION),
    SEED(det::TRANSPORT_BLE, rid_vectors::S1_BLE_SYSTEM),
    SEED(det::TRANSPORT_BLE, rid_vectors::S1_BLE_OPERATOR_ID),
    SEED(det::TRANSPORT_WIFI, rid_samples::WIFI_BEACON),
    SEED(det::TRANSPORT_WIFI, rid_samples::WIFI_NAN),
    SEED(det::TRANSPORT_BLE, rid_samples::BLE_BASIC_ID),
    SEED(det::TRANSPORT_BLE, rid_samples::BLE_LOCATION),
    SEED(det::TRANSPORT_WIFI, NETWORK_BEACON),
    SEED(det::TRANSPORT_WIFI, PWNAGOTCHI_BEACON),
  };
  return seeds;
}

// Damages a frame the way a radio link or a hostile sender would.
static Bytes mutate(const Bytes& original) {
  Bytes data = original;
  int rounds = 1 + (int)randomBelow(4);
  for (int round = 0; round < rounds; round++) {
    switch (randomBelow(8)) {
      case 0:   // flip one bit
        if (!data.empty()) {
          data[randomBelow((uint32_t)data.size())] ^= (uint8_t)(1u << randomBelow(8));
        }
        break;
      case 1:   // set one byte to an interesting value
        if (!data.empty()) {
          static const uint8_t VALUES[] = { 0x00, 0x01, 0x7F, 0x80, 0xFF, 0xFE, 0x19, 0x18, 0x1A, 0xDD, 0x0D };
          data[randomBelow((uint32_t)data.size())] = VALUES[randomBelow(sizeof(VALUES))];
        }
        break;
      case 2:   // random byte
        if (!data.empty()) {
          data[randomBelow((uint32_t)data.size())] = (uint8_t)rng();
        }
        break;
      case 3:   // cut the end off
        data.resize(randomBelow((uint32_t)data.size() + 1));
        break;
      case 4:   // cut a piece out of the middle
        if (data.size() > 2) {
          size_t start = randomBelow((uint32_t)data.size());
          size_t count = 1 + randomBelow((uint32_t)(data.size() - start));
          data.erase(data.begin() + (long)start, data.begin() + (long)(start + count));
        }
        break;
      case 5: {   // insert random bytes
        size_t at = randomBelow((uint32_t)data.size() + 1);
        size_t count = 1 + randomBelow(40);
        Bytes extra(count);
        for (size_t i = 0; i < count; i++) {
          extra[i] = (uint8_t)rng();
        }
        data.insert(data.begin() + (long)at, extra.begin(), extra.end());
        break;
      }
      case 6:   // overwrite a run with one value (zeroes, 0xFF ...)
        if (!data.empty()) {
          size_t start = randomBelow((uint32_t)data.size());
          size_t count = 1 + randomBelow((uint32_t)(data.size() - start));
          memset(&data[start], chance(2) ? 0x00 : (int)(rng() & 0xFF), count);
        }
        break;
      default:   // repeat the frame after itself (longer than any buffer expects)
        if (data.size() < 300) {
          data.insert(data.end(), original.begin(), original.end());
        }
        break;
    }
  }
  if (data.size() > 1600) {
    data.resize(1600);
  }
  return data;
}

static Bytes randomBytes(size_t max_len) {
  Bytes data(randomBelow((uint32_t)max_len + 1));
  for (size_t i = 0; i < data.size(); i++) {
    data[i] = (uint8_t)rng();
  }
  return data;
}

// A copy in a heap block of exactly the right size: the sanitizer then sees a read of
// even one byte past the end. (A zero-length frame gets a 1-byte block it must not touch.)
struct ExactCopy {
  explicit ExactCopy(const Bytes& data) : len(data.size()) {
    block = (uint8_t*)malloc(len > 0 ? len : 1);
    if (len > 0) {
      memcpy(block, data.data(), len);
    }
  }
  ~ExactCopy() { free(block); }
  uint8_t* block;
  size_t len;
};

/* ------------------------------------ part 1: decoders ------------------------------------ */

static void checkText(const char* text, size_t buffer_size, const char* what) {
  size_t len = strnlen(text, buffer_size);
  CHECK(len < buffer_size, "%s is not terminated", what);
  for (size_t i = 0; i < len; i++) {
    CHECK(text[i] >= 0x20 && text[i] <= 0x7E, "%s holds byte 0x%02X", what, (unsigned)(uint8_t)text[i]);
  }
}

static void checkReport(const rid::Report& report) {
  CHECK(report.basic_id_count <= rid::MAX_BASIC_IDS, "count %d", report.basic_id_count);
  for (int i = 0; i < report.basic_id_count; i++) {
    checkText(report.basic_ids[i].id, sizeof(report.basic_ids[i].id), "basic id");
    CHECK(report.basic_ids[i].id[0] != 0 || report.basic_ids[i].id_type > rid::ID_TYPE_CAA_REGISTRATION, "empty text id");
  }
  if (report.present & rid::HAS_LOCATION) {
    const rid::Location& location = report.location;
    CHECK(location.lat_e7 >= -900000000 && location.lat_e7 <= 900000000, "lat %d", location.lat_e7);
    CHECK(location.lon_e7 >= -1800000000 && location.lon_e7 <= 1800000000, "lon %d", location.lon_e7);
    CHECK(!location.direction_valid || location.direction_deg < 360, "direction %u", location.direction_deg);
  }
  if (report.present & rid::HAS_OPERATOR_ID) {
    checkText(report.operator_id.id, sizeof(report.operator_id.id), "operator id");
  }
  if (report.present & rid::HAS_SELF_ID) {
    checkText(report.self_id.text, sizeof(report.self_id.text), "self id");
  }
}

static void fuzzDecoders(const std::vector<Seed>& seeds, long iterations, long counts[3]) {
  for (long i = 0; i < iterations; i++) {
    Bytes data = chance(5) ? randomBytes(450) : mutate(seeds[randomBelow((uint32_t)seeds.size())].data);
    ExactCopy copy(data);
    rid::Report report;

    rid::Result wifi = rid::decodeWifiFrame(copy.block, copy.len, report);
    counts[wifi]++;
    if (wifi == rid::DECODED) {
      checkReport(report);
    }
    bool wifi_selected = rid::isWifiRemoteId(copy.block, copy.len);
    CHECK(wifi_selected == (wifi != rid::NOT_REMOTE_ID), "pre-selection %d disagrees with decoder %d", wifi_selected, wifi);

    rid::Result ble = rid::decodeBleAdvertisement(copy.block, copy.len, report);
    if (ble == rid::DECODED) {
      checkReport(report);
    }
    CHECK(rid::isBleRemoteId(copy.block, copy.len) == (ble != rid::NOT_REMOTE_ID), "BLE pre-selection disagrees");

    rid::clear(report);
    if (rid::decodeMessage(copy.block, copy.len, report) == rid::DECODED) {
      checkReport(report);
    }
    rid::clear(report);
    if (rid::decodeMessagePack(copy.block, copy.len, report) == rid::DECODED) {
      checkReport(report);
    }

    const uint8_t* source = rid::wifiSourceAddress(copy.block, copy.len);
    CHECK((source != NULL) == (copy.len >= 24), "source address for %zu bytes", copy.len);

    det::Network network;
    if (det::readNetwork(copy.block, copy.len, network)) {
      checkText(network.name, sizeof(network.name), "network name");
      det::DroneMatch match;
      if (det::matchDroneNetwork(network, match)) {
        CHECK(match.label != NULL && match.label[0] != 0, "match without a label");
      }
    }
    det::isPossibleDroneFrame(copy.block, copy.len, (uint8_t)randomBelow(16));

    guard::Disconnect disconnect;
    if (guard::readDisconnect(copy.block, copy.len, disconnect)) {
      CHECK(copy.len >= 24, "a disconnect frame of %zu bytes", copy.len);
      CHECK(disconnect.kind <= guard::DISCONNECT_DISASSOC, "kind %u", disconnect.kind);
    }

    uint8_t security = guard::readSecurity(copy.block, copy.len);
    CHECK(security <= guard::SECURITY_WPA3, "security %u", security);

    guard::Beacon beacon;
    memset(&beacon, 0xEE, sizeof(beacon));
    if (guard::readBeacon(copy.block, copy.len, beacon)) {
      CHECK(copy.len >= 36, "a beacon of %zu bytes", copy.len);
      checkText(beacon.name, sizeof(beacon.name), "beacon name");

      guard::Announcement announcement;
      memset(&announcement, 0xEE, sizeof(announcement));
      guard::readAnnouncement(copy.block, copy.len, beacon, announcement);
      checkText(announcement.name, sizeof(announcement.name), "announcement name");
      checkText(announcement.unit_name, sizeof(announcement.unit_name), "unit name");
      CHECK(announcement.pwnagotchi || announcement.unit_name[0] == 0, "a unit name without a unit");
      if (announcement.pwnagotchi) {
        pwnagotchis_read++;
      }
    }
  }
}

/* ------------------------------------- part 2: blobs ------------------------------------- */

// The files of a log, in memory.
class FuzzLogFiles : public evlog::LogFiles {
public:
  std::map<std::string, Bytes> files;
  void sizes(const char* const* paths, int count, size_t* dest) override {
    for (int i = 0; i < count; i++) {
      auto found = files.find(paths[i]);
      dest[i] = found == files.end() ? 0 : found->second.size();
    }
  }
  size_t read(const char* path, size_t offset, uint8_t* dest, size_t len) override {
    auto found = files.find(path);
    if (found == files.end() || offset >= found->second.size()) {
      return 0;
    }
    size_t got = found->second.size() - offset < len ? found->second.size() - offset : len;
    memcpy(dest, &found->second[offset], got);
    return got;
  }
  bool append(const char* path, const uint8_t* src, size_t len) override {
    files[path].insert(files[path].end(), src, src + len);
    return true;
  }
  bool remove(const char* path) override { return files.erase(path) > 0; }
};

class LogFuzzClock : public det::TimeSource {
public:
  uint32_t epoch = 0;
  uint32_t epochSeconds() override { return epoch; }
};

static void fuzzBlobs(long iterations, long accepted[3]) {

  for (long i = 0; i < iterations; i++) {
    // settings
    det::Settings settings;
    settings.autostart = chance(2);
    settings.wifi_enabled = true;
    settings.ble_enabled = chance(2);
    settings.update_secs = (uint16_t)(chance(4) ? 0 : 10 + randomBelow(3591));
    settings.possible_enabled = chance(2);
    uint8_t settings_blob[det::SETTINGS_BLOB_SIZE];
    det::encodeSettings(settings, settings_blob);
    det::Settings read_back;
    CHECK(det::decodeSettings(settings_blob, sizeof(settings_blob), read_back), "own settings rejected");
    CHECK(read_back.autostart == settings.autostart && read_back.ble_enabled == settings.ble_enabled &&
              read_back.update_secs == settings.update_secs && read_back.possible_enabled == settings.possible_enabled,
          "settings changed in a round trip");

    Bytes blob = chance(3) ? randomBytes(16) : mutate(Bytes(settings_blob, settings_blob + sizeof(settings_blob)));
    {
      ExactCopy copy(blob);
      det::Settings loaded;
      if (det::decodeSettings(copy.block, copy.len, loaded)) {
        accepted[0]++;
        CHECK(loaded.wifi_enabled || loaded.ble_enabled, "both radios off");
        CHECK(loaded.update_secs == 0 || (loaded.update_secs >= det::MIN_UPDATE_SECS && loaded.update_secs <= det::MAX_UPDATE_SECS),
              "update interval %u", loaded.update_secs);
      }
    }

    // ignore list
    det::IgnoreList list;
    list.count = (uint8_t)randomBelow(det::IGNORE_CAPACITY + 1);
    for (int k = 0; k < det::IGNORE_CAPACITY; k++) {
      memset(&list.entries[k], 0, sizeof(list.entries[k]));
      for (int b = 0; b < 6; b++) {
        list.entries[k].address[b] = (uint8_t)rng();
      }
      size_t name_len = randomBelow(det::IGNORED_NAME_SIZE);
      for (size_t c = 0; c < name_len; c++) {
        list.entries[k].name[c] = (char)(0x20 + randomBelow(0x5F));
      }
    }
    static uint8_t ignore_blob[det::IGNORE_BLOB_SIZE];
    det::encodeIgnoreList(list, ignore_blob);
    det::IgnoreList list_back;
    CHECK(det::decodeIgnoreList(ignore_blob, sizeof(ignore_blob), list_back), "own ignore list rejected");
    CHECK(list_back.count == list.count, "ignore count changed");
    for (int k = 0; k < list.count; k++) {
      CHECK(memcmp(list_back.entries[k].address, list.entries[k].address, 6) == 0, "ignore address changed");
      CHECK(strcmp(list_back.entries[k].name, list.entries[k].name) == 0, "ignore name changed");
    }

    blob = chance(4) ? randomBytes(det::IGNORE_BLOB_SIZE + 20) : mutate(Bytes(ignore_blob, ignore_blob + sizeof(ignore_blob)));
    {
      ExactCopy copy(blob);
      det::IgnoreList loaded;
      if (det::decodeIgnoreList(copy.block, copy.len, loaded)) {
        accepted[1]++;
        CHECK(loaded.count <= det::IGNORE_CAPACITY, "ignore count %u", loaded.count);
        for (int k = 0; k < loaded.count; k++) {
          checkText(loaded.entries[k].name, sizeof(loaded.entries[k].name), "ignored name");
        }
      }
    }

    // log: a file of a few entries, damaged, read back by a log that starts on it
    if (i % 8 == 0) {
      Bytes file;
      int entries = 1 + (int)randomBelow(6);
      for (int k = 0; k < entries; k++) {
        std::string text(1 + randomBelow(300), 'x');
        for (char& c : text) {
          c = (char)(0x20 + randomBelow(0x5F));
        }
        uint8_t entry[evlog::LOG_ENTRY_MAX_SIZE];
        size_t len = evlog::encodeLogEntry((uint32_t)k + 1, chance(2) ? 0 : 1700000000u, (uint16_t)randomBelow(65536),
                                           (uint32_t)randomBelow(100000), (uint8_t)(1 + randomBelow(5)), text.c_str(),
                                           entry, sizeof(entry));
        file.insert(file.end(), entry, entry + len);
      }
      FuzzLogFiles log_files;
      log_files.files[evlog::FileLog::GUARD_PATHS[randomBelow(evlog::LOG_FILE_COUNT)]] =
          chance(4) ? randomBytes(2000) : mutate(file);
      LogFuzzClock log_clock;
      log_clock.epoch = chance(2) ? 0 : 1700000000u;
      std::vector<evlog::LogEntryInfo> index(16);
      std::vector<uint8_t> pending(evlog::LOG_PENDING_SIZE);
      std::vector<uint8_t> cache(evlog::LOG_ENTRY_MAX_SIZE + randomBelow(1000));
      evlog::FileLog log(log_files, evlog::FileLog::GUARD_PATHS, log_clock, index.data(), (int)index.size(),
                         pending.data(), pending.size(), cache.data(), cache.size(), 7);
      log.begin(1000);
      CHECK(log.count() <= (int)index.size(), "log count %d", log.count());
      for (int rank = 0; rank < log.count(); rank++) {
        evlog::LogLine line;
        CHECK(log.readLine(rank, line), "log entry %d of %d missing", rank, log.count());
        if (!line.damaged) {
          accepted[2]++;
          checkText(line.text, sizeof(line.text), "log text");
        }
      }
      log.record(evlog::EVENT_NOTE, "after", 0);   // and it goes on
      CHECK(log.flush(), "log not written");
    }
    // watched networks
    guard::WatchList watched;
    memset(&watched, 0, sizeof(watched));
    watched.count = (uint8_t)randomBelow(guard::WATCH_CAPACITY + 1);
    for (int k = 0; k < watched.count; k++) {
      guard::WatchedNetwork& network = watched.networks[k];
      size_t name_len = 1 + randomBelow(sizeof(network.name) - 1);
      for (size_t c = 0; c < name_len; c++) {
        network.name[c] = (char)(0x20 + randomBelow(0x5F));
      }
      network.security = (uint8_t)randomBelow(guard::SECURITY_WPA3 + 1);
      network.transmitter_count = (uint8_t)(1 + randomBelow(guard::WATCH_TRANSMITTERS));
      for (int t = 0; t < network.transmitter_count; t++) {
        for (int b = 0; b < 6; b++) {
          network.transmitters[t][b] = (uint8_t)rng();
        }
      }
    }
    static uint8_t watch_blob[guard::WATCH_BLOB_SIZE];
    guard::encodeWatchList(watched, watch_blob);
    guard::WatchList watched_back;
    CHECK(guard::decodeWatchList(watch_blob, sizeof(watch_blob), watched_back), "own watch list rejected");
    CHECK(memcmp(&watched_back, &watched, sizeof(watched)) == 0, "watch list changed in a round trip");

    blob = chance(4) ? randomBytes(guard::WATCH_BLOB_SIZE + 20) : mutate(Bytes(watch_blob, watch_blob + sizeof(watch_blob)));
    {
      ExactCopy copy(blob);
      guard::WatchList loaded;
      if (guard::decodeWatchList(copy.block, copy.len, loaded)) {
        watch_lists_read++;
        CHECK(loaded.count <= guard::WATCH_CAPACITY, "watch count %u", loaded.count);
        for (int k = 0; k < loaded.count; k++) {
          checkText(loaded.networks[k].name, sizeof(loaded.networks[k].name), "watched name");
          CHECK(loaded.networks[k].name[0] != 0, "watched network without a name");
          CHECK(loaded.networks[k].security <= guard::SECURITY_WPA3, "watched security %u", loaded.networks[k].security);
          CHECK(loaded.networks[k].transmitter_count >= 1 &&
                    loaded.networks[k].transmitter_count <= guard::WATCH_TRANSMITTERS,
                "watched transmitters %u", loaded.networks[k].transmitter_count);
        }
      }
    }
  }
}

/* ------------------------------------ part 3: the system ------------------------------------ */

class CheckingSink : public cmdch::Sink {
public:
  explicit CheckingSink(size_t max_len)
      : _max_len(max_len), messages(0), alerts(0), flood_alerts(0), karma_alerts(0), tool_alerts(0),
        fake_alerts(0), twin_alerts(0), longest(0) { }

  void deliver(const char* text, bool is_alert) override {
    size_t len = strlen(text);
    CHECK(len > 0, "empty message");
    CHECK(len <= _max_len, "message of %zu bytes: %s", len, text);
    for (size_t i = 0; i < len; i++) {
      uint8_t c = (uint8_t)text[i];
      bool degree_sign = (c == 0xC2 && (uint8_t)text[i + 1] == 0xB0) || (c == 0xB0 && i > 0 && (uint8_t)text[i - 1] == 0xC2);
      // The echo of an unknown command may hold the bytes the user typed; everything
      // that comes from the radio must be printable ASCII.
      bool echo = strncmp(text, "Unknown command", 15) == 0 || strncmp(text, "No drone number", 15) == 0 ||
                  strncmp(text, "Usage:", 6) == 0;
      CHECK((c >= 0x20 && c <= 0x7E) || c == '\n' || degree_sign || echo, "byte 0x%02X in: %s", c, text);
    }
    messages++;
    if (is_alert) {
      alerts++;
      if (strstr(text, "network flood") != NULL) {
        flood_alerts++;
      }
      if (strstr(text, "karma") != NULL) {
        karma_alerts++;
      }
      if (strncmp(text, "WIFI TOOL", 9) == 0) {
        tool_alerts++;
      }
      if (strstr(text, "fake networks") != NULL) {
        fake_alerts++;
      }
      if (strstr(text, "evil twin") != NULL) {
        twin_alerts++;
      }
    }
    if (len > longest) {
      longest = len;
    }
  }

  size_t _max_len;
  long messages;
  long alerts;
  long flood_alerts;
  long karma_alerts;
  long tool_alerts;
  long fake_alerts;
  long twin_alerts;
  size_t longest;
};

class FuzzBackend : public det::ScanBackend {
public:
  FuzzBackend() : fail_wifi(false), fail_ble(false) { watch.setScanTable(scan_table, SCAN_PLACES); }
  bool startWifi() override { return !fail_wifi; }
  void stopWifi() override { }
  bool startBle() override { return !fail_ble; }
  void stopBle() override { }
  const char* wifiError() const override { return fail_wifi ? "WiFi is used for the app connection" : ""; }
  const char* bleError() const override { return fail_ble ? "scan setup failed, code 259" : ""; }
  void loop(uint32_t) override { }
  void readCounters(det::ScanCounters& dest) const override { dest = counters; }
  // the guard's counts: whatever the test put into 'collector' since the last visit
  bool takeDisconnects(guard::DisconnectReport& dest) override {
    collector.take(dest);
    return true;
  }
  guard::DisconnectCollector collector;

  // ... and its table of networks, small enough to be full most of the time
  bool takeNetworks(guard::NetworkReport& dest, uint32_t now_millis) override {
    networks.take(dest, now_millis);
    return true;
  }
  void newNetworkCrowd(bool was_a_flood) override { networks.newCrowd(was_a_flood); }
  void setGuardListening(bool on) override {
    if (on) {
      networks.setTable(network_table, NETWORK_PLACES);
      networks.clear();
      tools.clear();
      watch.clear();
    }
  }
  // ... and the networks it watches, with a scan table too small for what is on the air
  void setWatchList(const guard::WatchList& list) override { watch.setWatchList(list); }
  bool startNetworkScan() override {
    watch.startScan();
    return true;
  }
  void finishNetworkScan(guard::ScanList& dest) override { watch.finishScan(dest); }
  bool takeWatch(guard::WatchReport& dest) override {
    watch.take(dest);
    return true;
  }
  static const int SCAN_PLACES = 12;
  guard::ScanEntry scan_table[SCAN_PLACES];
  guard::WatchCollector watch;
  // ... and its look-out for the traces of attack tools
  bool takeTools(guard::ToolReport& dest, uint32_t now_millis) override {
    tools.take(dest, now_millis);
    return true;
  }
  guard::ToolCollector tools;
  static const int NETWORK_PLACES = 64;
  guard::KnownNetwork network_table[NETWORK_PLACES];
  guard::NetworkCollector networks;

  bool pollFrame(det::Frame& dest) override {
    if (queue.empty()) {
      return false;
    }
    const det::Frame& next = queue.front();
    memcpy(&dest, &next, offsetof(det::Frame, data) + next.len);
    queue.pop_front();
    return true;
  }

  std::deque<det::Frame> queue;
  det::ScanCounters counters;
  bool fail_wifi;
  bool fail_ble;
};

// Storage that misbehaves: writes that fail, writes that store something else, and power
// cuts in the middle of a write (after which nothing works until the next "restart").
class FuzzFiles : public det::BlobFiles {
public:
  FuzzFiles() : fail_writes(false), dead(false), cuts(0) { }

  size_t read(const char* path, uint8_t* dest, size_t max_len) override {
    auto found = files.find(path);
    if (dead || found == files.end()) {
      return 0;
    }
    size_t len = found->second.size() < max_len ? found->second.size() : max_len;
    if (len > 0) {
      memcpy(dest, found->second.data(), len);
    }
    return len;
  }

  bool write(const char* path, const uint8_t* src, size_t len) override {
    if (dead || fail_writes) {
      return false;
    }
    if (chance(60)) {   // the power goes after some of the bytes
      dead = true;
      cuts++;
      Bytes& file = files[path];
      size_t kept = randomBelow((uint32_t)len + 1);
      if (file.size() < kept) {
        file.resize(kept);
      }
      memcpy(file.data(), src, kept);   // in place: the rest of the old content stays
      return false;
    }
    files[path] = Bytes(src, src + len);
    if (chance(80) && len > 0) {
      files[path][randomBelow((uint32_t)len)] ^= (uint8_t)(1u << randomBelow(8));   // stored wrongly, silently
    }
    return true;
  }

  bool remove(const char* path) override { return !dead && files.erase(path) > 0; }

  // What can happen to the files while the module is off.
  void restart() {
    dead = false;
    fail_writes = false;
    if (chance(5)) {
      for (auto& entry : files) {
        if (chance(2)) {
          entry.second = mutate(entry.second);
        }
      }
    }
    if (chance(25)) {
      files.clear();
    }
  }

  std::map<std::string, Bytes> files;
  bool fail_writes;
  bool dead;
  long cuts;
};

class FuzzPosition : public det::PositionSource {
public:
  det::Position ownPosition() override {
    det::Position position;
    position.valid = !chance(4);
    position.lat_e7 = (int32_t)((int64_t)(rng() % 1800000001u) - 900000000);
    position.lon_e7 = (int32_t)((int64_t)(rng() % 3600000001u) - 1800000000);
    if (chance(2)) {   // usually somewhere near the sample drones
      position.lat_e7 = 524025820 + (int32_t)randomBelow(2000000) - 1000000;
      position.lon_e7 = 208830940 + (int32_t)randomBelow(2000000) - 1000000;
    }
    return position;
  }
};

class FuzzClock : public det::TimeSource {
public:
  uint32_t epochSeconds() override { return chance(3) ? 0 : 1700000000u + randomBelow(100000000); }
};

// A valid Remote ID advertisement or beacon with random content: reaches the tracker.
static det::Frame makeDroneFrame(const std::vector<Seed>& seeds) {
  det::Frame frame;
  memset(&frame, 0, sizeof(frame));
  const Seed& seed = seeds[randomBelow((uint32_t)seeds.size())];
  Bytes data = seed.data;

  if (chance(3)) {   // damaged in transit
    data = mutate(data);
  } else if (chance(2)) {
    // change bytes inside the payload only: a different drone, position or pilot
    int changes = 1 + (int)randomBelow(6);
    for (int i = 0; i < changes && data.size() > 40; i++) {
      size_t at = data.size() - 1 - randomBelow((uint32_t)(data.size() < 240 ? data.size() - 8 : 232));
      data[at] = chance(2) ? (uint8_t)('0' + randomBelow(43)) : (uint8_t)rng();
    }
  }
  if (data.size() > det::MAX_FRAME_LEN) {
    data.resize(det::MAX_FRAME_LEN);
  }
  frame.transport = seed.transport;
  frame.rssi = (int8_t)(-20 - (int)randomBelow(80));
  frame.channel = seed.transport == det::TRANSPORT_WIFI ? (uint8_t)(chance(8) ? randomBelow(256) : 6) : 0;
  // a handful of transmitters, so frames meet in the same tracks; sometimes a brand new one
  uint32_t transmitter = chance(6) ? rng() : randomBelow(12);
  frame.address[0] = chance(3) ? 0x60 : 0x02;   // 60:60:1F is a DJI prefix
  frame.address[1] = chance(3) ? 0x60 : 0x45;
  frame.address[2] = chance(3) ? 0x1F : 0x6D;
  frame.address[3] = (uint8_t)(transmitter >> 16);
  frame.address[4] = (uint8_t)(transmitter >> 8);
  frame.address[5] = (uint8_t)transmitter;
  if (seed.transport == det::TRANSPORT_WIFI && data.size() >= 16 && chance(2)) {
    memcpy(&data[10], frame.address, 6);   // the frame's own source field, as on the air
  }
  frame.len = (uint16_t)data.size();
  if (!data.empty()) {
    memcpy(frame.data, data.data(), data.size());
  }
  return frame;
}

static std::string makeCommand() {
  static const char* const COMMANDS[] = {
    "help", "?", "ping", "det", "det on", "det off", "det list", "det list 1", "det list 2", "det list 9",
    "det log", "det log all", "det log clear", "det autostart on", "det autostart off", "det update 10",
    "det update 3600", "det update off", "det update 5", "det wifi on", "det wifi off", "det ble on", "det ble off",
    "det possible on", "det possible off", "det ignore", "det ignore 1", "det ignore 2", "det ignore clear",
    "det ch", "det selftest", "DET LIST", "/det", "!det list 1", "det  list   3 ", "det list -1",
    "guard", "guard on", "guard off", "guard list", "guard bogus", "GUARD LIST",
    "guard autostart on", "guard autostart off", "guard autostart", "guard autostart x y z",
    "guard scan", "guard scan", "guard watch", "guard watch 1", "guard watch 2", "guard watch 3", "guard watch 16",
    "guard watch 0", "guard watch 99999999999999999999", "guard unwatch 1", "guard unwatch 4", "guard unwatch 9",
    "guard unwatch", "guard learn 1", "guard learn 2", "guard learn", "guard learn x",
    "det list 99999999999999999999", "det update 99999999999999999999", "det ignore 0", "det bogus",
  };
  if (!chance(6)) {
    return COMMANDS[randomBelow(sizeof(COMMANDS) / sizeof(COMMANDS[0]))];
  }
  // garbage: random bytes (no NUL), sometimes very long, sometimes starting like a command
  std::string text = chance(2) ? "det " : "";
  size_t len = randomBelow(chance(4) ? 400 : 40);
  for (size_t i = 0; i < len; i++) {
    text += (char)(1 + randomBelow(255));
  }
  return text;
}

struct SystemTotals {
  long frames;
  long commands;
  long messages;
  long alerts;
  long flood_alerts;
  long karma_alerts;
  long tool_alerts;
  long fake_alerts;
  long twin_alerts;
  size_t longest;
  uint32_t decoded;
  uint32_t rejected;
};

static void fuzzSystem(const std::vector<Seed>& seeds, long steps, FuzzFiles& files, SystemTotals& totals) {
  const size_t max_message_len = 154;   // as in the firmware: 160 minus the "node: " prefix
  CheckingSink sink(max_message_len);
  FuzzBackend backend;
  FuzzPosition position;
  FuzzClock clock;

  // What is in flash at this start: what the session before left behind, possibly damaged
  // while the module was off; now and then the files of firmware from before the sealed store.
  files.restart();
  if (files.files.empty() && chance(3)) {
    files.files[det::SealedStore::OLD_SETTINGS_PATH] = randomBytes(12);
    files.files[det::SealedStore::OLD_IGNORE_PATH] = randomBytes(det::IGNORE_BLOB_SIZE + 8);
    files.files[det::SealedStore::OLD_LOG_PATH] = randomBytes(det::STORE_OLD_LOG_SIZE + 8);
  }
  uint8_t* store_work = (uint8_t*)malloc(det::STORE_WORK_SIZE);
  backend.fail_wifi = chance(10);
  backend.fail_ble = chance(10);

  det::Track* tracks = (det::Track*)malloc(sizeof(det::Track) * det::TRACK_CAPACITY);
  {
    det::Tracker tracker(tracks, det::TRACK_CAPACITY);
    det::SealedStore store(files, store_work, det::STORE_WORK_SIZE);
    det::DetectorModule detector(backend, store, tracker, position, clock);
    uint8_t guard_work[guard::GUARD_STORE_WORK_SIZE];
    guard::SealedGuardStore guard_store(files, guard_work, sizeof(guard_work));
    guard::GuardModule guard_module(backend, guard_store);
    guard_module.begin();
    cmdch::AlertBudget budget;
    detector.shareAlertBudget(budget);
    guard_module.shareAlertBudget(budget);
    cmdch::CommandChannel channel(sink, max_message_len);
    channel.addModule(&detector);
    channel.addModule(&guard_module);
    detector.begin();

    // start close to the point where the millisecond counter wraps around, half the time
    uint32_t now = chance(2) ? 0xFFFFFFFFu - randomBelow(600000) : randomBelow(100000);
    channel.submit("det on", 6);
    channel.submit("guard on", 8);

    for (long step = 0; step < steps; step++) {
      uint32_t kind = randomBelow(100);
      if (kind < 70) {
        int burst = 1 + (int)randomBelow(chance(20) ? 300 : 6);
        for (int i = 0; i < burst; i++) {
          backend.queue.push_back(makeDroneFrame(seeds));
          backend.counters.wifi_frames += 1 + randomBelow(50);
          backend.counters.ble_adverts += randomBelow(200);
          totals.frames++;
        }
        if (chance(4)) {   // disconnect frames, from a single one to a flood over many networks
          int count = 1 + (int)randomBelow(chance(10) ? 3000 : 12);
          for (int i = 0; i < count; i++) {
            guard::Disconnect disconnect;
            memset(&disconnect, 0, sizeof(disconnect));
            disconnect.kind = (uint8_t)randomBelow(2);
            disconnect.to_everyone = chance(3);
            disconnect.from_network = chance(2);
            disconnect.marked_repeat = chance(3);
            disconnect.sequence = (uint16_t)randomBelow(chance(2) ? 4 : 65536);
            disconnect.reason = (uint16_t)randomBelow(chance(2) ? 3 : 65536);
            memset(disconnect.network, 0x02, 6);
            disconnect.network[5] = (uint8_t)randomBelow(chance(5) ? 200 : 3);
            memset(disconnect.sender, 0x02, 6);
            disconnect.sender[5] = (uint8_t)randomBelow(chance(5) ? 200 : 4);
            backend.collector.add(disconnect, (int8_t)(rng() & 0xFF), (uint8_t)randomBelow(16));
          }
        }
        if (chance(3)) {   // networks announcing themselves: a few known ones, or a flood of new ones
          int count = 1 + (int)randomBelow(chance(10) ? 3000 : 40);
          uint32_t different = chance(3) ? 0xFFFFFF : chance(2) ? 300 : 20;
          // their clocks: one for all (one transmitter), a few, or anything at all
          uint32_t clocks = chance(3) ? 1 : chance(2) ? 5 : 0xFFFFFFFF;
          for (int i = 0; i < count; i++) {
            guard::Beacon beacon;
            uint32_t number = randomBelow(different);
            memset(beacon.network, 0x02, 6);
            beacon.network[3] = (uint8_t)(number >> 16);
            beacon.network[4] = (uint8_t)(number >> 8);
            beacon.network[5] = (uint8_t)number;
            // names: anything, or one of a few (so that an address is seen under several)
            size_t name_len = chance(2) ? 1 + randomBelow(2) : randomBelow(sizeof(beacon.name));
            for (size_t c = 0; c < name_len; c++) {
              beacon.name[c] = (char)(0x20 + randomBelow(0x5F));
            }
            beacon.name[name_len] = 0;
            uint32_t heard_at = now + randomBelow(8000);
            beacon.clock = chance(20) ? ((uint64_t)rng() << 32) | rng()
                                      : (uint64_t)randomBelow(clocks) * 7919000 + (uint64_t)heard_at * 1000;
            backend.networks.add(beacon, (int8_t)(rng() & 0xFF), (uint8_t)randomBelow(16), heard_at,
                                 heard_at * 1000 + randomBelow(chance(4) ? 5000 : 50));

            // the same announcement for the look-out for tools: a running number that runs,
            // stands still or is a known tool's; now and then a name a tool would use
            static const char* const TOOL_NAMES[] = {
              "pwned", "MarauderOTA", "GhostNet", "01 Never gonna give you up", "02 Never gonna let you down",
              "03 Never gonna run around", "04 and desert you", "Loading...", "Get Off My LAN", "Titanic Syncing",
            };
            guard::Announcement announcement;
            memset(&announcement, 0, sizeof(announcement));
            memcpy(announcement.network, beacon.network, 6);
            memcpy(announcement.name, beacon.name, sizeof(announcement.name));
            if (chance(6)) {
              snprintf(announcement.name, sizeof(announcement.name), "%s",
                       TOOL_NAMES[randomBelow(sizeof(TOOL_NAMES) / sizeof(TOOL_NAMES[0]))]);
            }
            announcement.sequence = chance(3) ? 0x6CC0 : chance(2) ? 0x0550 : (uint16_t)rng();
            announcement.marked_repeat = chance(10);
            if (chance(50)) {
              announcement.pwnagotchi = true;
              size_t unit_len = randomBelow(sizeof(announcement.unit_name));
              for (size_t c = 0; c < unit_len; c++) {
                announcement.unit_name[c] = (char)(0x20 + randomBelow(0x5F));
              }
              announcement.unit_name[unit_len] = 0;
            }
            backend.tools.add(announcement, (int8_t)(rng() & 0xFF), (uint8_t)randomBelow(16), heard_at);
          }
        }
        if (chance(3)) {   // a few names from a few transmitters: the real ones, strangers, copies
          static const char* const WATCH_NAMES[] = { "Home", "Cafe", "Office", "Guest", "Lab", "x" };
          int count = 1 + (int)randomBelow(chance(10) ? 2000 : 30);
          uint32_t transmitters = chance(4) ? 60 : 4;
          uint32_t clocks = chance(2) ? 1 : 3;   // one clock each, or copies with clocks of their own
          for (int i = 0; i < count; i++) {
            guard::Sighting sighting;
            memset(&sighting, 0, sizeof(sighting));
            memset(sighting.network, 0x02, 6);
            sighting.network[5] = (uint8_t)randomBelow(transmitters);
            snprintf(sighting.name, sizeof(sighting.name), "%s",
                     WATCH_NAMES[randomBelow(sizeof(WATCH_NAMES) / sizeof(WATCH_NAMES[0]))]);
            // protection: mostly one kind, now and then another, rarely nothing the radio would say
            sighting.security = chance(50) ? (uint8_t)rng()
                                           : chance(5) ? (uint8_t)randomBelow(guard::SECURITY_WPA3 + 1)
                                                       : (uint8_t)guard::SECURITY_WPA2;
            uint32_t heard_at = now + randomBelow(8000);
            sighting.received_micros = heard_at * 1000 + randomBelow(50);
            sighting.clock = chance(30) ? ((uint64_t)rng() << 32) | rng()
                                        : (uint64_t)randomBelow(clocks) * 7919000 + sighting.received_micros;
            backend.watch.add(sighting, (int8_t)(rng() & 0xFF), (uint8_t)randomBelow(16), heard_at);
          }
        }
      } else if (kind < 85) {
        std::string command = makeCommand();
        channel.submit(command.data(), command.size());
        totals.commands++;
      } else if (kind < 90) {
        files.fail_writes = !files.fail_writes && chance(3);
      }

      // time: mostly a few milliseconds, sometimes the pause of a contact file write,
      // sometimes long enough for every drone to count as lost
      uint32_t advance = 1 + randomBelow(50);
      if (chance(40)) {
        advance = 2000 + randomBelow(6000);
      } else if (chance(200)) {
        advance = 60000 + randomBelow(120000);
      }
      now += advance;
      channel.loop(now);

      int visible = tracker.visibleCount();
      CHECK(visible >= 0 && visible <= det::TRACK_CAPACITY, "visible %d", visible);
      int attacks = guard_module.attacksNow();
      CHECK(attacks >= 0 && attacks <= guard::INCIDENT_CAPACITY + 4 + guard::WATCH_CAPACITY * guard::TWIN_SIGN_COUNT, "attacks %d", attacks);
      int tools_nearby = guard_module.toolsNearby();
      CHECK(tools_nearby >= 0 && tools_nearby <= guard::TOOL_CAPACITY, "tools nearby %d", tools_nearby);
      for (int i = 0; i < tracker.capacity(); i++) {
        const det::Track& track = tracker.at(i);
        CHECK(track.state <= det::TRACK_LOST, "track state %u", track.state);
        if (track.state != det::TRACK_FREE) {
          CHECK(track.address_count >= 1 && track.address_count <= det::MAX_TRACK_ADDRESSES, "addresses %u", track.address_count);
          checkText(track.network_name, sizeof(track.network_name), "track network name");
          if (track.has_id) {
            checkText(track.id.id, sizeof(track.id.id), "track id");
          }
          if (track.kind == det::TRACK_NETWORK) {
            CHECK(track.match_label != NULL, "possible drone without a label");
          }
        }
      }
    }
    // a clean stop, then one more pass so the log is written
    channel.submit("det off", 7);
    for (int i = 0; i < 8; i++) {
      now += 40000;
      channel.loop(now);
    }
    totals.decoded += detector.decodedFrames();
    totals.rejected += detector.rejectedFrames();
  }
  free(tracks);
  free(store_work);

  totals.messages += sink.messages;
  totals.alerts += sink.alerts;
  totals.flood_alerts += sink.flood_alerts;
  totals.karma_alerts += sink.karma_alerts;
  totals.tool_alerts += sink.tool_alerts;
  totals.fake_alerts += sink.fake_alerts;
  totals.twin_alerts += sink.twin_alerts;
  if (sink.longest > totals.longest) {
    totals.longest = sink.longest;
  }
}

void runAll(uint32_t seed, long iterations, int sessions) {
  rng.seed(seed);
  std::vector<Seed> seeds = makeSeeds();

  long decoder_counts[3] = { 0, 0, 0 };
  fuzzDecoders(seeds, iterations, decoder_counts);
  printf("decoders: %ld frames -> %ld not Remote ID, %ld decoded, %ld rejected as damaged\n", iterations,
         decoder_counts[rid::NOT_REMOTE_ID], decoder_counts[rid::DECODED], decoder_counts[rid::MALFORMED]);

  long accepted[3] = { 0, 0, 0 };
  fuzzBlobs(iterations / 4, accepted);
  printf("blobs: %ld rounds -> damaged content accepted by the content readers alone: settings %ld, ignore list %ld; "
         "log entries read intact from damaged files %ld\n",
         iterations / 4, accepted[0], accepted[1], accepted[2]);

  SystemTotals totals;
  memset(&totals, 0, sizeof(totals));
  FuzzFiles files;   // shared by the sessions: each one starts with what the last one stored
  for (int session = 0; session < sessions; session++) {
    fuzzSystem(seeds, iterations / sessions, files, totals);
  }
  printf("system: %d sessions, %ld frames (%u decoded, %u rejected), %ld commands, %ld power cuts during a save -> "
         "%ld messages (%ld alerts, %ld of them about network floods, %ld about karma, %ld about tools nearby, "
         "%ld about fake networks, %ld about evil twins), longest %zu bytes\n",
         sessions, totals.frames, (unsigned)totals.decoded, (unsigned)totals.rejected, totals.commands, files.cuts,
         totals.messages, totals.alerts, totals.flood_alerts, totals.karma_alerts, totals.tool_alerts,
         totals.fake_alerts, totals.twin_alerts, totals.longest);
  printf("tools: %ld damaged frames read as a Pwnagotchi's announcement\n", pwnagotchis_read);
  printf("watch: %ld damaged records read as a list of watched networks\n", watch_lists_read);
  printf("OK seed %u\n", (unsigned)seed);
}

}  // namespace

#ifdef DETECTOR_FUZZ_STANDALONE

int main(int argc, char** argv) {
  uint32_t seed = argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 10) : 1;
  long iterations = argc > 2 ? strtol(argv[2], NULL, 10) : 200000;
  runAll(seed, iterations, 40);
  return 0;
}

#else

#include <gtest/gtest.h>

// A short run with a fixed seed, so the result is the same every time. A failed check or
// a memory error ends the test program on the spot, with the reason printed.
TEST(DetectorFuzz, RandomFramesCommandsStorageFaultsAndPowerCuts) {
  runAll(20261203, 20000, 20);
  SUCCEED();
}

#endif
