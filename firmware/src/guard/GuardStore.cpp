#include "GuardStore.h"

#include <string.h>

namespace guard {

/* ---------------------------------- the settings ---------------------------------- */

static const uint8_t SETTINGS_MAGIC_0 = 'G';
static const uint8_t SETTINGS_MAGIC_1 = 'S';
static const uint8_t SETTINGS_VERSION = 1;

static const uint8_t FLAG_AUTOSTART = 0x01;
static const uint8_t FLAGS_KNOWN = FLAG_AUTOSTART;

void encodeGuardSettings(const GuardSettings& src, uint8_t dest[GUARD_SETTINGS_BLOB_SIZE]) {
  memset(dest, 0, GUARD_SETTINGS_BLOB_SIZE);
  dest[0] = SETTINGS_MAGIC_0;
  dest[1] = SETTINGS_MAGIC_1;
  dest[2] = SETTINGS_VERSION;
  dest[3] = src.autostart ? FLAG_AUTOSTART : 0;
}

bool decodeGuardSettings(const uint8_t* src, size_t len, GuardSettings& dest) {
  if (len < GUARD_SETTINGS_BLOB_SIZE || src[0] != SETTINGS_MAGIC_0 || src[1] != SETTINGS_MAGIC_1 ||
      src[2] != SETTINGS_VERSION) {
    return false;
  }
  if ((src[3] & ~FLAGS_KNOWN) != 0) {
    return false;   // flags this version does not know: not written by it
  }
  dest.autostart = (src[3] & FLAG_AUTOSTART) != 0;
  return true;
}

/* ----------------------------------- the record ----------------------------------- */

static const size_t OFFSET_PARTS = 0;                     // which parts hold something
static const size_t OFFSET_SETTINGS = OFFSET_PARTS + 2;   // one spare byte after the flags

static const size_t OFFSET_WATCH_LIST = OFFSET_SETTINGS + GUARD_SETTINGS_BLOB_SIZE;

static const uint8_t PART_SETTINGS = 0x01;
static const uint8_t PART_WATCH_LIST = 0x02;

const char* const SealedGuardStore::SLOT_PATHS[2] = { "/guard.a", "/guard.b" };

SealedGuardStore::SealedGuardStore(det::BlobFiles& files, uint8_t* work, size_t work_size)
    : _record(files, SLOT_PATHS[0], SLOT_PATHS[1], work, work_size, GUARD_CONTENT_SIZE), _loaded(false),
      _damaged_found(false) {
}

void SealedGuardStore::reopen() {
  _loaded = false;
  _damaged_found = false;
  _record.forget();
}

bool SealedGuardStore::ensureLoaded() {
  if (!_record.usable()) {
    return false;
  }
  if (!_loaded) {
    _loaded = true;
    det::SealedLoad result = _record.load();
    _damaged_found = result == det::SEALED_DAMAGED;
    if (result != det::SEALED_LOADED) {
      _record.commit();   // so that the next start finds a file at once instead of searching for it
    }
  }
  return true;
}

bool SealedGuardStore::load(GuardSettings& dest) {
  if (!ensureLoaded() || (_record.content()[OFFSET_PARTS] & PART_SETTINGS) == 0) {
    return false;
  }
  if (!decodeGuardSettings(&_record.content()[OFFSET_SETTINGS], GUARD_SETTINGS_BLOB_SIZE, dest)) {
    _damaged_found = true;   // the checksum was right and the content is not ours
    return false;
  }
  return true;
}

bool SealedGuardStore::save(const GuardSettings& src) {
  if (!ensureLoaded()) {
    return false;
  }
  uint8_t* content = _record.content();
  encodeGuardSettings(src, &content[OFFSET_SETTINGS]);
  content[OFFSET_PARTS] |= PART_SETTINGS;
  return _record.commit();
}

bool SealedGuardStore::loadWatchList(WatchList& dest) {
  memset(&dest, 0, sizeof(dest));
  if (!ensureLoaded() || (_record.content()[OFFSET_PARTS] & PART_WATCH_LIST) == 0) {
    return false;
  }
  if (!decodeWatchList(&_record.content()[OFFSET_WATCH_LIST], WATCH_BLOB_SIZE, dest)) {
    _damaged_found = true;   // the checksum was right and the content is not ours
    return false;
  }
  return true;
}

bool SealedGuardStore::saveWatchList(const WatchList& src) {
  if (!ensureLoaded()) {
    return false;
  }
  uint8_t* content = _record.content();
  encodeWatchList(src, &content[OFFSET_WATCH_LIST]);
  content[OFFSET_PARTS] |= PART_WATCH_LIST;
  return _record.commit();
}

}  // namespace guard
