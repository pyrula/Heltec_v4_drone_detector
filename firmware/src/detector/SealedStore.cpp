#include "SealedStore.h"

#include <string.h>

namespace det {

static const uint8_t STORE_MAGIC_0 = 'D';
static const uint8_t STORE_MAGIC_1 = 'F';
static const uint8_t STORE_VERSION = 1;

// header
static const size_t OFFSET_VERSION = 2;
static const size_t OFFSET_SEQUENCE = 4;
static const size_t OFFSET_CRC = 8;
// content
static const size_t OFFSET_PARTS = STORE_HEADER_SIZE;            // which parts hold something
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

uint32_t crc32(const uint8_t* data, size_t len, uint32_t previous) {
  uint32_t crc = ~previous;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; bit++) {
      crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
    }
  }
  return ~crc;
}

static void putU16(uint8_t* dest, size_t value) {
  dest[0] = (uint8_t)(value & 0xFF);
  dest[1] = (uint8_t)((value >> 8) & 0xFF);
}

static size_t getU16(const uint8_t* src) {
  return (size_t)src[0] | ((size_t)src[1] << 8);
}

static void putU32(uint8_t* dest, uint32_t value) {
  dest[0] = (uint8_t)value;
  dest[1] = (uint8_t)(value >> 8);
  dest[2] = (uint8_t)(value >> 16);
  dest[3] = (uint8_t)(value >> 24);
}

static uint32_t getU32(const uint8_t* src) {
  return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

// Everything except the magic and the checksum itself.
static uint32_t recordChecksum(const uint8_t* record) {
  uint32_t crc = crc32(&record[OFFSET_VERSION], OFFSET_CRC - OFFSET_VERSION);
  return crc32(&record[STORE_HEADER_SIZE], STORE_RECORD_SIZE - STORE_HEADER_SIZE, crc);
}

bool storeRecordValid(const uint8_t* record, size_t len, uint32_t& sequence) {
  if (len != STORE_RECORD_SIZE || record[0] != STORE_MAGIC_0 || record[1] != STORE_MAGIC_1 ||
      record[OFFSET_VERSION] != STORE_VERSION) {
    return false;
  }
  if (recordChecksum(record) != getU32(&record[OFFSET_CRC])) {
    return false;
  }
  if ((record[OFFSET_PARTS] & ~PART_ALL) != 0 || getU16(&record[OFFSET_LOG_LEN]) > LOG_BLOB_MAX_SIZE) {
    return false;   // checksum right, content impossible: not written by this code
  }
  sequence = getU32(&record[OFFSET_SEQUENCE]);
  return true;
}

SealedStore::SealedStore(BlobFiles& files, uint8_t* work, size_t work_size)
    : _files(files), _work(work), _usable(work != NULL && work_size >= STORE_WORK_SIZE), _loaded(false),
      _current_slot(-1), _damaged_found(false) {
}

void SealedStore::ensureLoaded() {
  if (_loaded || !_usable) {
    return;
  }
  _loaded = true;

  size_t len_a = _files.read(SLOT_PATHS[0], record(), STORE_RECORD_SIZE);
  size_t len_b = _files.read(SLOT_PATHS[1], scratch(), STORE_RECORD_SIZE);
  uint32_t sequence_a = 0;
  uint32_t sequence_b = 0;
  bool valid_a = storeRecordValid(record(), len_a, sequence_a);
  bool valid_b = storeRecordValid(scratch(), len_b, sequence_b);

  // the later of two valid records; the signed difference stays right if the counter ever wraps
  bool use_b = valid_b && (!valid_a || (int32_t)(sequence_b - sequence_a) > 0);
  if (use_b) {
    memcpy(record(), scratch(), STORE_RECORD_SIZE);
    _current_slot = 1;
    return;
  }
  if (valid_a) {
    _current_slot = 0;
    return;
  }

  // Nothing usable: a first start, a start after an update from older firmware, or damage.
  memset(record(), 0, STORE_RECORD_SIZE);
  record()[0] = STORE_MAGIC_0;
  record()[1] = STORE_MAGIC_1;
  record()[OFFSET_VERSION] = STORE_VERSION;
  bool old_files_found = takeOverOldFiles();
  if (!old_files_found && (len_a > 0 || len_b > 0)) {
    _damaged_found = true;
  }
  // Write the record now: the next start then finds it at once, and the old files can go.
  if (commit() && old_files_found) {
    _files.remove(OLD_SETTINGS_PATH);
    _files.remove(OLD_IGNORE_PATH);
    _files.remove(OLD_LOG_PATH);
  }
}

// The separate files of earlier firmware, which had no header: the content as it is.
bool SealedStore::takeOverOldFiles() {
  uint8_t parts = 0;
  if (_files.read(OLD_SETTINGS_PATH, scratch(), STORE_RECORD_SIZE) == SETTINGS_BLOB_SIZE) {
    memcpy(&record()[OFFSET_SETTINGS], scratch(), SETTINGS_BLOB_SIZE);
    parts |= PART_SETTINGS;
  }
  if (_files.read(OLD_IGNORE_PATH, scratch(), STORE_RECORD_SIZE) == IGNORE_BLOB_SIZE) {
    memcpy(&record()[OFFSET_IGNORE], scratch(), IGNORE_BLOB_SIZE);
    parts |= PART_IGNORE;
  }
  size_t log_len = _files.read(OLD_LOG_PATH, scratch(), STORE_RECORD_SIZE);
  if (log_len > 0 && log_len <= LOG_BLOB_MAX_SIZE) {
    memcpy(&record()[OFFSET_LOG], scratch(), log_len);
    putU16(&record()[OFFSET_LOG_LEN], log_len);
    parts |= PART_LOG;
  }
  record()[OFFSET_PARTS] = parts;
  return parts != 0;
}

// Writes the record in memory to the file that does not hold the latest one.
bool SealedStore::commit() {
  putU32(&record()[OFFSET_SEQUENCE], getU32(&record()[OFFSET_SEQUENCE]) + 1);
  putU32(&record()[OFFSET_CRC], recordChecksum(record()));

  int target = _current_slot == 0 ? 1 : 0;
  if (!_files.write(SLOT_PATHS[target], record(), STORE_RECORD_SIZE)) {
    return false;   // the file with the latest record has not been touched
  }
  // Read it back: storage can fail without saying so.
  size_t len = _files.read(SLOT_PATHS[target], scratch(), STORE_RECORD_SIZE);
  if (len != STORE_RECORD_SIZE || memcmp(scratch(), record(), STORE_RECORD_SIZE) != 0) {
    return false;
  }
  _current_slot = target;
  return true;
}

bool SealedStore::load(Settings& dest) {
  ensureLoaded();
  if (!_usable || (record()[OFFSET_PARTS] & PART_SETTINGS) == 0) {
    return false;
  }
  return decodeSettings(&record()[OFFSET_SETTINGS], SETTINGS_BLOB_SIZE, dest);
}

bool SealedStore::save(const Settings& src) {
  ensureLoaded();
  if (!_usable) {
    return false;
  }
  encodeSettings(src, &record()[OFFSET_SETTINGS]);
  record()[OFFSET_PARTS] |= PART_SETTINGS;
  return commit();
}

bool SealedStore::loadIgnoreList(IgnoreList& dest) {
  ensureLoaded();
  if (!_usable || (record()[OFFSET_PARTS] & PART_IGNORE) == 0) {
    return false;
  }
  return decodeIgnoreList(&record()[OFFSET_IGNORE], IGNORE_BLOB_SIZE, dest);
}

bool SealedStore::saveIgnoreList(const IgnoreList& src) {
  ensureLoaded();
  if (!_usable) {
    return false;
  }
  encodeIgnoreList(src, &record()[OFFSET_IGNORE]);
  record()[OFFSET_PARTS] |= PART_IGNORE;
  return commit();
}

size_t SealedStore::loadLog(uint8_t* dest, size_t max_len) {
  ensureLoaded();
  if (!_usable || (record()[OFFSET_PARTS] & PART_LOG) == 0) {
    return 0;
  }
  size_t len = getU16(&record()[OFFSET_LOG_LEN]);
  if (len > max_len) {
    return 0;
  }
  memcpy(dest, &record()[OFFSET_LOG], len);
  return len;
}

bool SealedStore::saveLog(const uint8_t* src, size_t len) {
  ensureLoaded();
  if (!_usable || len > LOG_BLOB_MAX_SIZE) {
    return false;
  }
  memset(&record()[OFFSET_LOG], 0, LOG_BLOB_MAX_SIZE);   // nothing of a longer, older log stays behind
  memcpy(&record()[OFFSET_LOG], src, len);
  putU16(&record()[OFFSET_LOG_LEN], len);
  record()[OFFSET_PARTS] |= PART_LOG;
  return commit();
}

}  // namespace det
