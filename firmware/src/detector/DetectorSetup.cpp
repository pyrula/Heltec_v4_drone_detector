#ifdef WITH_DETECTOR

#include "DetectorSetup.h"

#include "DetectorModule.h"

#if defined(ESP32)

#include <Arduino.h>
#include <SPIFFS.h>
#include <esp_heap_caps.h>
#include <new>
#include <target.h>   // sensors: where MeshCore keeps this node's position

#include "../guard/GuardModule.h"
#include "../guard/GuardStore.h"
#include "Esp32Scanner.h"
#include "FileLog.h"
#include "RadioShare.h"
#include "SealedStore.h"
#include "StatsStore.h"
#include "TimeZone.h"

// Our files live next to the companion's own, in the same file system.
// What goes into them, and how a save survives a power cut, is in SealedRecord.
class SpiffsFiles : public det::BlobFiles {
public:
  size_t read(const char* path, uint8_t* dest, size_t max_len) override {
    File file = SPIFFS.open(path, "r");
    if (!usableFile(file)) {
      return 0;
    }
    size_t len = file.read(dest, max_len);
    file.close();
    return len;
  }

  bool write(const char* path, const uint8_t* src, size_t len) override {
    // An existing file is overwritten in place: the record always has the same size.
    File file = SPIFFS.open(path, "r+");
    if (!usableFile(file)) {
      file = SPIFFS.open(path, "w", true);   // the first time: create it
    }
    if (!usableFile(file)) {
      return false;
    }
    size_t written = file.write(src, len);
    file.close();
    return written == len;
  }

  bool remove(const char* path) override { return SPIFFS.remove(path); }

private:
  // SPIFFS has no directories, and for that very reason opening a file that does not
  // exist for reading gives an object that claims to be an open directory. It is not a
  // file: nothing can be read from it or written to it.
  static bool usableFile(File& file) {
    if (!file) {
      return false;
    }
    if (file.isDirectory()) {
      file.close();
      return false;
    }
    return true;
  }
};

// The logs of the detector and the guard: files that only ever grow at their end, until they are removed.
class SpiffsLogFiles : public evlog::LogFiles {
public:
  // One pass through the file system's list instead of a look-up per file (each costs about 0.4 s).
  void sizes(const char* const* paths, int count, size_t* dest) override {
    for (int i = 0; i < count; i++) {
      dest[i] = 0;
    }
    File root = SPIFFS.open("/");
    if (!root) {
      return;
    }
    File file = root.openNextFile();
    while (file) {
      const char* path = file.path();
      for (int i = 0; i < count; i++) {
        if (path != NULL && strcmp(path, paths[i]) == 0) {
          dest[i] = file.size();
        }
      }
      file.close();
      file = root.openNextFile();
    }
    root.close();
  }

  size_t read(const char* path, size_t offset, uint8_t* dest, size_t len) override {
    File file = SPIFFS.open(path, "r");
    if (!file || file.isDirectory()) {
      return 0;
    }
    size_t got = file.seek(offset) ? file.read(dest, len) : 0;
    file.close();
    return got;
  }

  bool append(const char* path, const uint8_t* src, size_t len) override {
    File file = SPIFFS.open(path, "a", true);
    if (!file || file.isDirectory()) {
      return false;
    }
    size_t written = file.write(src, len);
    file.close();
    return written == len;
  }

  bool remove(const char* path) override { return SPIFFS.remove(path); }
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

// An object that lives as long as the firmware runs, in external RAM too: the modules are
// used by the main loop only and take a few kilobytes each. NULL when there is no memory.
template <typename T, typename... Args>
static T* createForGood(Args&... args) {
  void* memory = allocateTable(sizeof(T));
  return memory != NULL ? new (memory) T(args...) : NULL;
}

static SpiffsFiles& storedFiles() {
  static SpiffsFiles files;
  return files;
}

static NodePosition& ownPosition() {
  static NodePosition position;
  return position;
}

static NodeClock& ownClock() {
  static NodeClock clock;
  return clock;
}

det::BlobFiles* moduleFiles() {
  return &storedFiles();
}

det::PositionSource* nodePosition() {
  return &ownPosition();
}

det::TimeSource* nodeClock() {
  return &ownClock();
}

// The radio is one; the drone detector and the WiFi guard share it, and the limit on
// alerts as well.
static det::RadioShare& radioShare() {
  static Esp32Scanner scanner;
  static det::RadioShare share(scanner);
  return share;
}

static cmdch::AlertBudget& alertBudget() {
  static cmdch::AlertBudget budget;
  return budget;
}

static const uint8_t RADIO_USER_DETECTOR = 0x01;
static const uint8_t RADIO_USER_GUARD = 0x02;
static const uint8_t RADIO_USER_UNIT_FRAMES = 0x04;
static const uint8_t RADIO_USER_UNIT_PLAIN = 0x08;

// The counters of both modules, kept across restarts in one small record.
static det::StatsStore* statsStore() {
  static det::SealedStatsStore* store = NULL;
  static bool tried = false;
  if (!tried) {
    tried = true;
    uint8_t* work = (uint8_t*)allocateTable(det::STATS_STORE_WORK_SIZE);
    if (work != NULL) {
      store = createForGood<det::SealedStatsStore>(storedFiles(), work, det::STATS_STORE_WORK_SIZE);
    }
  }
  return store;
}

// A log of events, read from its files when it is made. NULL: no memory for it.
static evlog::FileLog* makeLog(const char* const* paths, int index_capacity) {
  static SpiffsLogFiles files;
  evlog::LogEntryInfo* index = (evlog::LogEntryInfo*)allocateTable(sizeof(evlog::LogEntryInfo) * index_capacity);
  uint8_t* pending = (uint8_t*)allocateTable(evlog::LOG_PENDING_SIZE);
  uint8_t* cache = (uint8_t*)allocateTable(evlog::LOG_CACHE_SIZE);
  void* memory = allocateTable(sizeof(evlog::FileLog));
  if (index == NULL || pending == NULL || cache == NULL || memory == NULL) {
    return NULL;
  }
  static uint16_t run = (uint16_t)(esp_random() & 0xFFFF);   // this start of the board, the same for both logs
  evlog::FileLog* log = new (memory) evlog::FileLog(files, paths, ownClock(), index, index_capacity, pending,
                                                    evlog::LOG_PENDING_SIZE, cache, evlog::LOG_CACHE_SIZE, run);
  log->begin(millis());
  return log;
}

evlog::FileLog* guardLog() {
  static evlog::FileLog* log = NULL;
  static bool tried = false;
  if (!tried) {
    tried = true;
    log = makeLog(evlog::FileLog::GUARD_PATHS, evlog::LOG_INDEX_CAPACITY);
  }
  return log;
}

evlog::FileLog* detectorLog() {
  static evlog::FileLog* log = NULL;
  static bool tried = false;
  if (!tried) {
    tried = true;
    log = makeLog(evlog::FileLog::DETECTOR_PATHS, evlog::LOG_INDEX_CAPACITY_SMALL);
  }
  return log;
}

cmdch::Module* setupTimeZoneModule() {
  uint8_t* work = (uint8_t*)allocateTable(det::TIME_ZONE_WORK_SIZE);
  det::TimeZoneStore* store =
      work != NULL ? createForGood<det::TimeZoneStore>(storedFiles(), work, det::TIME_ZONE_WORK_SIZE) : NULL;
  det::TimeZoneModule* module = createForGood<det::TimeZoneModule>(store, ownClock());
  if (module != NULL) {
    module->begin();   // the stored zone, before anything shows a time
  }
  return module;
}

cmdch::Module* setupLogCommands() {
  evlog::LogCommands* commands = createForGood<evlog::LogCommands>(ownClock());
  if (commands == NULL) {
    return NULL;
  }
  if (detectorLog() != NULL) {
    commands->addLog("det", "det log", "Detect log", *detectorLog());
  }
  if (guardLog() != NULL) {
    commands->addLog("guard", "guard log", "Guard log", *guardLog());
  }
  return commands;
}

det::ScanBackend* lentRadio(bool with_frames) {
  static det::RadioUser fetching(radioShare(), RADIO_USER_UNIT_FRAMES, true);
  static det::RadioUser plain(radioShare(), RADIO_USER_UNIT_PLAIN, false);
  return with_frames ? &fetching : &plain;
}

cmdch::Module* setupDetectorModule() {
  det::Track* tracks = (det::Track*)allocateTable(sizeof(det::Track) * det::TRACK_CAPACITY);
  uint8_t* store_work = (uint8_t*)allocateTable(det::STORE_WORK_SIZE);
  if (tracks == NULL || store_work == NULL) {
    return NULL;   // no detector rather than a crash
  }

  static det::RadioUser radio(radioShare(), RADIO_USER_DETECTOR, true);
  static det::SealedStore settings_store(storedFiles(), store_work, det::STORE_WORK_SIZE);
  static det::Tracker tracker(tracks, det::TRACK_CAPACITY);
  static det::DetectorModule* detector_module =
      createForGood<det::DetectorModule>(radio, settings_store, tracker, ownPosition(), ownClock());
  if (detector_module == NULL) {
    return NULL;
  }

  detector_module->shareAlertBudget(alertBudget());
  if (statsStore() != NULL) {
    detector_module->attachStats(*statsStore());
  }
  if (detectorLog() != NULL) {
    detector_module->attachEventLog(*detectorLog());
  }
  detector_module->begin();
  // The log tells every start of the detector (a unit may take the work over before detection
  // here starts by itself): gaps in listening can be told from quiet times.
  if (detectorLog() != NULL) {
    detectorLog()->record(evlog::EVENT_NOTE,
                          detector_module->settings().autostart ? "Detector started, det autostart on"
                                                                : "Detector started, det autostart off",
                          0);
  }
  return detector_module;
}

cmdch::Module* setupGuardModule() {
  uint8_t* store_work = (uint8_t*)allocateTable(guard::GUARD_STORE_WORK_SIZE);
  if (store_work == NULL) {
    return NULL;
  }
  static det::RadioUser radio(radioShare(), RADIO_USER_GUARD, false);   // counts in the radio task, fetches no frames
  static guard::SealedGuardStore guard_store(storedFiles(), store_work, guard::GUARD_STORE_WORK_SIZE);
  static guard::GuardModule* guard_module = createForGood<guard::GuardModule>(radio, guard_store);
  if (guard_module == NULL) {
    return NULL;
  }

  guard_module->shareAlertBudget(alertBudget());
  if (statsStore() != NULL) {
    guard_module->attachStats(*statsStore(), ownClock());
  }
  if (guardLog() != NULL) {
    guard_module->attachEventLog(*guardLog());
  }
  guard_module->begin();
  // The log tells every start of the detector (a unit may take the work over before the guard
  // here starts by itself): gaps in watching can be told from quiet times.
  if (guardLog() != NULL) {
    guardLog()->record(evlog::EVENT_NOTE,
                       guard_module->settings().autostart ? "Detector started, guard autostart on"
                                                          : "Detector started, guard autostart off",
                       0);
  }
  return guard_module;
}

#else

cmdch::Module* setupDetectorModule() {
  return NULL;   // no WiFi/Bluetooth scanner for this platform yet
}

cmdch::Module* setupGuardModule() {
  return NULL;
}

cmdch::Module* setupLogCommands() {
  return NULL;
}

cmdch::Module* setupTimeZoneModule() {
  return NULL;
}

evlog::FileLog* guardLog() {
  return NULL;
}

evlog::FileLog* detectorLog() {
  return NULL;
}

det::BlobFiles* moduleFiles() {
  return NULL;
}

det::PositionSource* nodePosition() {
  return NULL;
}

det::TimeSource* nodeClock() {
  return NULL;
}

det::ScanBackend* lentRadio(bool) {
  return NULL;
}

#endif

#endif   // WITH_DETECTOR
