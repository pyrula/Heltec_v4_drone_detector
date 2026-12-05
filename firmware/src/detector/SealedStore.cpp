#include "SealedStore.h"

#include <string.h>

namespace det {

// places within the content
static const size_t OFFSET_PARTS = 0;                            // which parts hold something
static const size_t OFFSET_SETTINGS = OFFSET_PARTS + 2;          // one spare byte after the flags
static const size_t OFFSET_IGNORE = OFFSET_SETTINGS + SETTINGS_BLOB_SIZE;
static const size_t OFFSET_LOG_LEN = OFFSET_IGNORE + IGNORE_BLOB_SIZE;
static const size_t OFFSET_LOG = OFFSET_LOG_LEN + 2;

static const uint8_t PART_SETTINGS = 0x01;
static const uint8_t PART_IGNORE = 0x02;
static const uint8_t PART_LOG = 0x04;
static const uint8_t PART_ALL = PART_SETTINGS | PART_IGNORE | PART_LOG;

const char* const SealedStore::SLOT_PATHS[2] = { "/detector.a", "/detector.b" };
const char* const SealedStore::OLD_SETTINGS_PATH = "/detector.cfg";
const char* const SealedStore::OLD_IGNORE_PATH = "/detector.ign";
const char* const SealedStore::OLD_LOG_PATH = "/detector.log";

static void putU16(uint8_t* dest, size_t value) {
  dest[0] = (uint8_t)(value & 0xFF);
  dest[1] = (uint8_t)((value >> 8) & 0xFF);
}

static size_t getU16(const uint8_t* src) {
  return (size_t)src[0] | ((size_t)src[1] << 8);
}

// Checksum right, content impossible: not written by this code.
static bool contentPossible(const uint8_t* content) {
  return (content[OFFSET_PARTS] & ~PART_ALL) == 0 && getU16(&content[OFFSET_LOG_LEN]) <= LOG_BLOB_MAX_SIZE;
}

bool storeRecordValid(const uint8_t* record, size_t len, uint32_t& sequence) {
  return len == STORE_RECORD_SIZE && sealedRecordValid(record, len, STORE_CONTENT_SIZE, sequence) &&
         contentPossible(&record[STORE_HEADER_SIZE]);
}

SealedStore::SealedStore(BlobFiles& files, uint8_t* work, size_t work_size)
    : _record(files, SLOT_PATHS[0], SLOT_PATHS[1], work, work_size, STORE_CONTENT_SIZE), _loaded(false),
      _damaged_found(false) {
}

void SealedStore::reopen() {
  _loaded = false;
  _damaged_found = false;
  _record.forget();
}

bool SealedStore::ensureLoaded() {
  if (!_record.usable()) {
    return false;
  }
  if (_loaded) {
    return true;
  }
  _loaded = true;

  SealedLoad result = _record.load();
  uint8_t* content = _record.content();
  if (result == SEALED_LOADED) {
    if (contentPossible(content)) {
      return true;
    }
    memset(content, 0, STORE_CONTENT_SIZE);
    result = SEALED_DAMAGED;
  }

  // Nothing usable: a first start, a start after an update from older firmware, or damage.
  bool old_files_found = takeOverOldFiles();
  if (!old_files_found && result == SEALED_DAMAGED) {
    _damaged_found = true;
  }
  // Write the record now: the next start then finds it at once, and the old files can go.
  if (_record.commit() && old_files_found) {
    _record.files().remove(OLD_SETTINGS_PATH);
    _record.files().remove(OLD_IGNORE_PATH);
    _record.files().remove(OLD_LOG_PATH);
  }
  return true;
}

// The separate files of earlier firmware, which had no header: the content as it is.
bool SealedStore::takeOverOldFiles() {
  BlobFiles& files = _record.files();
  uint8_t* content = _record.content();
  uint8_t* scratch = _record.scratch();
  size_t scratch_size = _record.scratchSize();
  uint8_t parts = 0;
  if (files.read(OLD_SETTINGS_PATH, scratch, scratch_size) == SETTINGS_BLOB_SIZE) {
    memcpy(&content[OFFSET_SETTINGS], scratch, SETTINGS_BLOB_SIZE);
    parts |= PART_SETTINGS;
  }
  if (files.read(OLD_IGNORE_PATH, scratch, scratch_size) == IGNORE_BLOB_SIZE) {
    memcpy(&content[OFFSET_IGNORE], scratch, IGNORE_BLOB_SIZE);
    parts |= PART_IGNORE;
  }
  size_t log_len = files.read(OLD_LOG_PATH, scratch, scratch_size);
  if (log_len > 0 && log_len <= LOG_BLOB_MAX_SIZE) {
    memcpy(&content[OFFSET_LOG], scratch, log_len);
    putU16(&content[OFFSET_LOG_LEN], log_len);
    parts |= PART_LOG;
  }
  content[OFFSET_PARTS] = parts;
  return parts != 0;
}

bool SealedStore::load(Settings& dest) {
  if (!ensureLoaded() || (_record.content()[OFFSET_PARTS] & PART_SETTINGS) == 0) {
    return false;
  }
  return decodeSettings(&_record.content()[OFFSET_SETTINGS], SETTINGS_BLOB_SIZE, dest);
}

bool SealedStore::save(const Settings& src) {
  if (!ensureLoaded()) {
    return false;
  }
  uint8_t* content = _record.content();
  encodeSettings(src, &content[OFFSET_SETTINGS]);
  content[OFFSET_PARTS] |= PART_SETTINGS;
  return _record.commit();
}

bool SealedStore::loadIgnoreList(IgnoreList& dest) {
  if (!ensureLoaded() || (_record.content()[OFFSET_PARTS] & PART_IGNORE) == 0) {
    return false;
  }
  return decodeIgnoreList(&_record.content()[OFFSET_IGNORE], IGNORE_BLOB_SIZE, dest);
}

bool SealedStore::saveIgnoreList(const IgnoreList& src) {
  if (!ensureLoaded()) {
    return false;
  }
  uint8_t* content = _record.content();
  encodeIgnoreList(src, &content[OFFSET_IGNORE]);
  content[OFFSET_PARTS] |= PART_IGNORE;
  return _record.commit();
}

size_t SealedStore::loadLog(uint8_t* dest, size_t max_len) {
  if (!ensureLoaded() || (_record.content()[OFFSET_PARTS] & PART_LOG) == 0) {
    return 0;
  }
  const uint8_t* content = _record.content();
  size_t len = getU16(&content[OFFSET_LOG_LEN]);
  if (len > max_len) {
    return 0;
  }
  memcpy(dest, &content[OFFSET_LOG], len);
  return len;
}

bool SealedStore::saveLog(const uint8_t* src, size_t len) {
  if (!ensureLoaded() || len > LOG_BLOB_MAX_SIZE) {
    return false;
  }
  uint8_t* content = _record.content();
  memset(&content[OFFSET_LOG], 0, LOG_BLOB_MAX_SIZE);   // nothing of a longer, older log stays behind
  memcpy(&content[OFFSET_LOG], src, len);
  putU16(&content[OFFSET_LOG_LEN], len);
  content[OFFSET_PARTS] |= PART_LOG;
  return _record.commit();
}

}  // namespace det
