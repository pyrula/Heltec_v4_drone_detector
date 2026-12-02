#ifdef WITH_DETECTOR

#include "DetectorSetup.h"

#include "DetectorModule.h"

#if defined(ESP32)

#include <SPIFFS.h>

#include "Esp32Scanner.h"

#define DETECTOR_SETTINGS_FILE "/detector.cfg"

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
};

static Esp32Scanner scanner;
static SpiffsSettingsStore settings_store;
static det::DetectorModule detector_module(scanner, settings_store);

cmdch::Module* setupDetectorModule() {
  detector_module.begin();
  return &detector_module;
}

#else

cmdch::Module* setupDetectorModule() {
  return NULL;   // no WiFi/Bluetooth scanner for this platform yet
}

#endif

#endif   // WITH_DETECTOR
