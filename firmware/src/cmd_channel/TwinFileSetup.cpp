#ifdef WITH_CMD_CHANNEL

// Glue: gives MeshCore's contacts and channels files their twins (see TwinFile.h) on the
// ESP32, with the files in SPIFFS and the state in the chip's settings area (NVS).

#include "TwinFileHooks.h"

#include <Arduino.h>
#include <string.h>

#include "TwinFile.h"

#if defined(ESP32)

#include <Preferences.h>
#include <SPIFFS.h>

// NVS replaces a value as a whole and survives a power cut at any moment; a write takes
// milliseconds. A file in SPIFFS would cost about half a second per look-up of its name.
static const char* const STATE_NAMESPACE = "twinfiles";

class Esp32TwinStorage : public cmdch::TwinStorage {
public:
  bool exists(const char* path) override { return SPIFFS.exists(path); }

  bool measure(const char* path, uint32_t& size, uint32_t& checksum) override {
    File file = SPIFFS.open(path, "r");
    if (!file) {
      return false;
    }
    static uint8_t chunk[512];
    size = 0;
    checksum = 0;
    while (true) {
      int got = file.read(chunk, sizeof(chunk));
      if (got <= 0) {
        break;
      }
      checksum = cmdch::fileChecksum(chunk, (size_t)got, checksum);
      size += (uint32_t)got;
    }
    file.close();
    return true;
  }

  bool readState(const char* key, uint64_t& state) override {
    Preferences settings;
    if (!settings.begin(STATE_NAMESPACE, true)) {   // read only; fails while nothing was ever stored
      return false;
    }
    bool found = settings.isKey(key);
    if (found) {
      state = settings.getULong64(key, 0);
    }
    settings.end();
    return found;
  }

  bool writeState(const char* key, uint64_t state) override {
    Preferences settings;
    if (!settings.begin(STATE_NAMESPACE, false)) {
      return false;
    }
    bool stored = settings.putULong64(key, state) == sizeof(state);
    settings.end();
    return stored;
  }
};

static Esp32TwinStorage twin_storage;
static cmdch::TwinFile contacts_file(twin_storage, "/contacts3", "/contacts3.b", "contacts");
static cmdch::TwinFile channels_file(twin_storage, "/channels2", "/channels2.b", "channels");

struct KeptFile {
  const char* name;
  const char* path;   // the name MeshCore uses
  cmdch::TwinFile* file;
  uint32_t write_started;
  uint32_t last_save_millis;
  bool interruption_told;
};

static KeptFile kept_files[] = {
  { "contacts", "/contacts3", &contacts_file, 0, 0, false },
  { "channels", "/channels2", &channels_file, 0, 0, false },
};
static const int KEPT_FILES = sizeof(kept_files) / sizeof(kept_files[0]);

static KeptFile* findKept(const char* path) {
  for (int i = 0; i < KEPT_FILES; i++) {
    if (strcmp(kept_files[i].path, path) == 0) {
      return &kept_files[i];
    }
  }
  return NULL;
}

const char* twinFileToRead(const char* path) {
  KeptFile* kept = findKept(path);
  return kept ? kept->file->pathToRead() : path;
}

const char* twinFileToWrite(const char* path) {
  KeptFile* kept = findKept(path);
  if (!kept) {
    return path;
  }
  kept->write_started = millis();
  return kept->file->pathToWrite();
}

void twinFileWritten(const char* path, bool complete) {
  KeptFile* kept = findKept(path);
  if (kept) {
    kept->file->written(complete);
    kept->last_save_millis = millis() - kept->write_started;
  }
}

int twinFileCount() {
  return KEPT_FILES;
}

bool twinFileReport(int index, TwinFileReport& dest) {
  if (index < 0 || index >= KEPT_FILES) {
    return false;
  }
  KeptFile& kept = kept_files[index];
  dest.name = kept.name;
  dest.copy = kept.file->currentCopy();
  dest.saves = kept.file->saves();
  dest.failed_saves = kept.file->failedSaves();
  dest.last_save_millis = kept.last_save_millis;
  dest.interrupted = kept.file->start() == cmdch::TWIN_SAVE_INTERRUPTED && !kept.interruption_told;
  dest.unprotected = kept.file->unprotected();
  return true;
}

void twinFileInterruptionTold(int index) {
  if (index >= 0 && index < KEPT_FILES) {
    kept_files[index].interruption_told = true;
    kept_files[index].file->interruptionReported();
  }
}

#else   // other platforms: MeshCore's files as they are

const char* twinFileToRead(const char* path) { return path; }
const char* twinFileToWrite(const char* path) { return path; }
void twinFileWritten(const char* path, bool complete) { (void)path; (void)complete; }
int twinFileCount() { return 0; }
bool twinFileReport(int index, TwinFileReport& dest) { (void)index; (void)dest; return false; }
void twinFileInterruptionTold(int index) { (void)index; }

#endif

#endif   // WITH_CMD_CHANNEL
