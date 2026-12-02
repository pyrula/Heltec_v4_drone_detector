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
  static det::Tracker tracker(tracks, det::TRACK_CAPACITY, log, det::LOG_CAPACITY);
  static det::DetectorModule detector_module(scanner, settings_store, tracker, node_position);

  detector_module.begin();
  return &detector_module;
}

#else

cmdch::Module* setupDetectorModule() {
  return NULL;   // no WiFi/Bluetooth scanner for this platform yet
}

#endif

#endif   // WITH_DETECTOR
