#include "StatsStore.h"

#include <string.h>

namespace det {

static const uint8_t PART_MAGIC = 'S';
static const uint8_t PART_VERSION = 1;

void encodeStatsPart(const uint32_t* src, int count, uint8_t dest[STATS_PART_SIZE]) {
  memset(dest, 0, STATS_PART_SIZE);
  dest[0] = PART_MAGIC;
  dest[1] = PART_VERSION;
  if (count > STATS_PART_WORDS) {
    count = STATS_PART_WORDS;
  }
  for (int i = 0; i < count; i++) {
    uint8_t* word = &dest[4 + 4 * i];
    word[0] = (uint8_t)(src[i] & 0xFF);
    word[1] = (uint8_t)((src[i] >> 8) & 0xFF);
    word[2] = (uint8_t)((src[i] >> 16) & 0xFF);
    word[3] = (uint8_t)(src[i] >> 24);
  }
}

bool decodeStatsPart(const uint8_t* src, uint32_t* dest, int count) {
  memset(dest, 0, sizeof(uint32_t) * (size_t)count);
  if (src[0] != PART_MAGIC || src[1] < 1) {
    return false;   // empty (all zero) or not ours
  }
  // (a later version only appends numbers: read what we know of)
  int known = count < STATS_PART_WORDS ? count : STATS_PART_WORDS;
  for (int i = 0; i < known; i++) {
    const uint8_t* word = &src[4 + 4 * i];
    dest[i] = (uint32_t)word[0] | ((uint32_t)word[1] << 8) | ((uint32_t)word[2] << 16) | ((uint32_t)word[3] << 24);
  }
  return true;
}

const char* const SealedStatsStore::SLOT_PATHS[2] = { "/stats.a", "/stats.b" };

SealedStatsStore::SealedStatsStore(BlobFiles& files, uint8_t* work, size_t work_size)
    : _record(files, SLOT_PATHS[0], SLOT_PATHS[1], work, work_size, STATS_CONTENT_SIZE), _loaded(false),
      _damaged_found(false) {
}

void SealedStatsStore::reopen() {
  _loaded = false;
  _damaged_found = false;
  _record.forget();
}

bool SealedStatsStore::ensureLoaded() {
  if (!_record.usable()) {
    return false;
  }
  if (!_loaded) {
    _loaded = true;
    _damaged_found = _record.load() == SEALED_DAMAGED;
  }
  return true;
}

bool SealedStatsStore::load(int part, uint32_t* dest, int count) {
  if (part < 0 || part >= STATS_PART_COUNT || !ensureLoaded()) {
    memset(dest, 0, sizeof(uint32_t) * (size_t)count);
    return false;
  }
  return decodeStatsPart(&_record.content()[part * STATS_PART_SIZE], dest, count);
}

bool SealedStatsStore::save(int part, const uint32_t* src, int count) {
  if (part < 0 || part >= STATS_PART_COUNT || !ensureLoaded()) {
    return false;
  }
  encodeStatsPart(src, count, &_record.content()[part * STATS_PART_SIZE]);
  return _record.commit();
}

void CountingStart::begin(uint32_t now_millis, uint32_t now_epoch) {
  epoch = now_epoch;
  pending = now_epoch == 0;
  began_millis = now_millis;
}

bool CountingStart::settle(uint32_t now_millis, uint32_t now_epoch) {
  if (!pending || now_epoch == 0) {
    return false;
  }
  pending = false;
  uint32_t ago = (now_millis - began_millis) / 1000;
  epoch = now_epoch > ago ? now_epoch - ago : 1;
  return true;
}

}  // namespace det
