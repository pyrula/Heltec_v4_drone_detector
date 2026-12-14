#include "SealedRecord.h"

#include <string.h>

namespace det {

static const uint8_t SEALED_MAGIC_0 = 'D';
static const uint8_t SEALED_MAGIC_1 = 'F';
static const uint8_t SEALED_VERSION = 1;

static const size_t OFFSET_VERSION = 2;
static const size_t OFFSET_SEQUENCE = 4;
static const size_t OFFSET_CRC = 8;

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
static uint32_t recordChecksum(const uint8_t* record, size_t len) {
  uint32_t crc = crc32(&record[OFFSET_VERSION], OFFSET_CRC - OFFSET_VERSION);
  return crc32(&record[SEALED_HEADER_SIZE], len - SEALED_HEADER_SIZE, crc);
}

bool sealedRecordValid(const uint8_t* record, size_t len, size_t max_content, uint32_t& sequence) {
  if (len <= SEALED_HEADER_SIZE || len > SEALED_HEADER_SIZE + max_content) {
    return false;
  }
  if (record[0] != SEALED_MAGIC_0 || record[1] != SEALED_MAGIC_1 || record[OFFSET_VERSION] != SEALED_VERSION) {
    return false;
  }
  if (recordChecksum(record, len) != getU32(&record[OFFSET_CRC])) {
    return false;
  }
  sequence = getU32(&record[OFFSET_SEQUENCE]);
  return true;
}

SealedRecord::SealedRecord(BlobFiles& files, const char* path_a, const char* path_b, uint8_t* work, size_t work_size,
                           size_t content_size)
    : _files(files), _work(work), _record_size(SEALED_HEADER_SIZE + content_size),
      _usable(work != NULL && content_size > 0 && work_size >= workSize(content_size)), _loaded(false),
      _load_result(SEALED_NOTHING), _current_slot(-1) {
  _paths[0] = path_a;
  _paths[1] = path_b;
}

uint8_t* SealedRecord::content() {
  return _usable ? _work + SEALED_HEADER_SIZE : NULL;
}

SealedLoad SealedRecord::load() {
  if (_loaded || !_usable) {
    return _load_result;
  }
  _loaded = true;

  uint8_t* record = _work;
  uint8_t* other = _work + _record_size;
  size_t max_content = _record_size - SEALED_HEADER_SIZE;
  size_t len_a = _files.read(_paths[0], record, _record_size);
  size_t len_b = _files.read(_paths[1], other, _record_size);
  uint32_t sequence_a = 0;
  uint32_t sequence_b = 0;
  bool valid_a = sealedRecordValid(record, len_a, max_content, sequence_a);
  bool valid_b = sealedRecordValid(other, len_b, max_content, sequence_b);

  // the later of two valid records; the signed difference stays right if the counter ever wraps
  bool use_b = valid_b && (!valid_a || (int32_t)(sequence_b - sequence_a) > 0);
  if (use_b || valid_a) {
    size_t len = use_b ? len_b : len_a;
    if (use_b) {
      memcpy(record, other, len);
    }
    memset(&record[len], 0, _record_size - len);   // written with a shorter content: the rest is zero
    _current_slot = use_b ? 1 : 0;
    _load_result = SEALED_LOADED;
    return _load_result;
  }

  memset(record, 0, _record_size);
  record[0] = SEALED_MAGIC_0;
  record[1] = SEALED_MAGIC_1;
  record[OFFSET_VERSION] = SEALED_VERSION;
  _load_result = (len_a > 0 || len_b > 0) ? SEALED_DAMAGED : SEALED_NOTHING;
  return _load_result;
}

void SealedRecord::forget() {
  _loaded = false;
  _load_result = SEALED_NOTHING;
  _current_slot = -1;
}

bool SealedRecord::commit() {
  if (!_usable) {
    return false;
  }
  load();   // a commit before the first read must not skip over what is stored
  uint8_t* record = _work;
  putU32(&record[OFFSET_SEQUENCE], getU32(&record[OFFSET_SEQUENCE]) + 1);
  putU32(&record[OFFSET_CRC], recordChecksum(record, _record_size));

  int target = _current_slot == 0 ? 1 : 0;
  if (!_files.write(_paths[target], record, _record_size)) {
    return false;   // the file with the latest record has not been touched
  }
  // Read it back: storage can fail without saying so.
  uint8_t* check = _work + _record_size;
  size_t len = _files.read(_paths[target], check, _record_size);
  if (len != _record_size || memcmp(check, record, _record_size) != 0) {
    return false;
  }
  _current_slot = target;
  return true;
}

}  // namespace det
