#ifdef WITH_DETECTOR

#include "DetectorSetup.h"

#include "DetectorModule.h"

#if defined(ESP32)

#include <SPIFFS.h>
#include <esp_heap_caps.h>
#include <target.h>   // sensors: where MeshCore keeps this node's position

#include "Esp32Scanner.h"

#define DETECTOR_SETTINGS_FILE "/detector.cfg"
#define DETECTOR_IGNORE_FILE   "/detector.ign"
#define DETECTOR_LOG_FILE      "/detector.log"

// Keeps the detector settings in their own small file, next to the companion's files.
class SpiffsSettingsStore : public det::SettingsStore {
public:
  bool load(det::Settings& dest) override {
    File file = SPIFFS.open(DETECTOR_SETTINGS_FILE, "r");
    if (!file) {
      return false;
    }
    uint8_t blob[det::SETTINGS_BLOB_SIZE];
    size_t len = file.read(blob, sizeof(blob));
    file.close();
    return det::decodeSettings(blob, len, dest);
  }

  bool save(const det::Settings& src) override {
    uint8_t blob[det::SETTINGS_BLOB_SIZE];
    det::encodeSettings(src, blob);
    File file = SPIFFS.open(DETECTOR_SETTINGS_FILE, "w", true);
    if (!file) {
      return false;
    }
    size_t written = file.write(blob, sizeof(blob));
    file.close();
    return written == sizeof(blob);
  }

  bool loadIgnoreList(det::IgnoreList& dest) override {
    File file = SPIFFS.open(DETECTOR_IGNORE_FILE, "r");
    if (!file) {
      return false;
    }
    static uint8_t blob[det::IGNORE_BLOB_SIZE];   // too large for the stack of the main task to be comfortable
    size_t len = file.read(blob, sizeof(blob));
    file.close();
    return det::decodeIgnoreList(blob, len, dest);
  }

  bool saveIgnoreList(const det::IgnoreList& src) override {
    static uint8_t blob[det::IGNORE_BLOB_SIZE];
    det::encodeIgnoreList(src, blob);
    File file = SPIFFS.open(DETECTOR_IGNORE_FILE, "w", true);
    if (!file) {
      return false;
    }
    size_t written = file.write(blob, sizeof(blob));
    file.close();
    return written == sizeof(blob);
  }

  size_t loadLog(uint8_t* dest, size_t max_len) override {
    File file = SPIFFS.open(DETECTOR_LOG_FILE, "r");
    if (!file) {
      return 0;
    }
    size_t len = file.read(dest, max_len);
    file.close();
    return len;
  }

  bool saveLog(const uint8_t* src, size_t len) override {
    File file = SPIFFS.open(DETECTOR_LOG_FILE, "w", true);
    if (!file) {
      return false;
    }
    size_t written = file.write(src, len);
    file.close();
    return written == len;
  }
};

// The firmware's clock. After a power cut it starts from a fixed date in the past and
// runs from there until the app or the GPS sets it. A clock that shows a time before
// this program was built has therefore not been set.
class NodeClock : public det::TimeSource {
public:
  NodeClock() : _built_at(buildTime()) { }

  uint32_t epochSeconds() override {
    uint32_t now = rtc_clock.getCurrentTime();
    return now >= _built_at ? now : 0;
  }

private:
  // __DATE__ is "Dec  3 2026": the start of that day, seconds since 1970.
  static uint32_t buildTime() {
    static const char MONTHS[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char* date = __DATE__;
    int month = 1;
    for (int i = 0; i < 12; i++) {
      if (memcmp(date, &MONTHS[i * 3], 3) == 0) {
        month = i + 1;
      }
    }
    int day = atoi(&date[4]);
    int year = atoi(&date[7]);

    // days since 1970-01-01 (civil calendar)
    int y = month <= 2 ? year - 1 : year;
    int era = y / 400;
    int year_of_era = y - era * 400;
    int day_of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    int day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
    long days = (long)era * 146097 + day_of_era - 719468;
    return (uint32_t)days * 86400UL;
  }

  uint32_t _built_at;
};

// MeshCore keeps the node's position in 'sensors': the GPS fix when there is one,
// otherwise the position set in the app. 0/0 means "not set".
class NodePosition : public det::PositionSource {
public:
  det::Position ownPosition() override {
    det::Position position;
    position.valid = sensors.node_lat != 0.0 || sensors.node_lon != 0.0;
    position.lat_e7 = (int32_t)lround(sensors.node_lat * 1e7);
    position.lon_e7 = (int32_t)lround(sensors.node_lon * 1e7);
    return position;
  }
};

// External RAM when the board has it: the internal heap is the scarce one.
static void* allocateTable(size_t size) {
  void* memory = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return memory != NULL ? memory : malloc(size);
}

cmdch::Module* setupDetectorModule() {
  det::Track* tracks = (det::Track*)allocateTable(sizeof(det::Track) * det::TRACK_CAPACITY);
  det::LogEntry* log = (det::LogEntry*)allocateTable(sizeof(det::LogEntry) * det::LOG_CAPACITY);
  if (tracks == NULL || log == NULL) {
    return NULL;   // no detector rather than a crash
  }

  static Esp32Scanner scanner;
  static SpiffsSettingsStore settings_store;
  static NodePosition node_position;
  static NodeClock node_clock;
  static det::Tracker tracker(tracks, det::TRACK_CAPACITY, log, det::LOG_CAPACITY);
  static det::DetectorModule detector_module(scanner, settings_store, tracker, node_position, node_clock);

  detector_module.begin();
  return &detector_module;
}

#else

cmdch::Module* setupDetectorModule() {
  return NULL;   // no WiFi/Bluetooth scanner for this platform yet
}

#endif

#endif   // WITH_DETECTOR
