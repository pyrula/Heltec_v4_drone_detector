#include "RunSummary.h"

#include <stdio.h>
#include <string.h>

#include "TwinFile.h"   // fileChecksum()

namespace cmdch {

static const uint8_t RUN_MAGIC_0 = 'R';
static const uint8_t RUN_MAGIC_1 = 'S';
static const uint8_t RUN_VERSION = 1;

static const size_t RUN_HEADER_SIZE = 4;
static const size_t RUN_CHECKED_SIZE = RUN_SUMMARY_BLOB_SIZE - 4;   // everything before the checksum

static void putU32(uint8_t* dest, uint32_t value) {
  dest[0] = (uint8_t)(value & 0xFF);
  dest[1] = (uint8_t)((value >> 8) & 0xFF);
  dest[2] = (uint8_t)((value >> 16) & 0xFF);
  dest[3] = (uint8_t)((value >> 24) & 0xFF);
}

static uint32_t getU32(const uint8_t* src) {
  return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

void encodeRunSummary(const RunSummary& src, uint8_t dest[RUN_SUMMARY_BLOB_SIZE]) {
  memset(dest, 0, RUN_SUMMARY_BLOB_SIZE);
  dest[0] = RUN_MAGIC_0;
  dest[1] = RUN_MAGIC_1;
  dest[2] = RUN_VERSION;
  putU32(&dest[RUN_HEADER_SIZE], src.uptime_secs);
  putU32(&dest[RUN_HEADER_SIZE + 4], src.heap_min);
  putU32(&dest[RUN_HEADER_SIZE + 8], src.stack_min);
  putU32(&dest[RUN_HEADER_SIZE + 12], src.alerts);
  putU32(&dest[RUN_CHECKED_SIZE], fileChecksum(dest, RUN_CHECKED_SIZE));
}

bool decodeRunSummary(const uint8_t* src, size_t len, RunSummary& dest) {
  if (len != RUN_SUMMARY_BLOB_SIZE || src[0] != RUN_MAGIC_0 || src[1] != RUN_MAGIC_1 || src[2] != RUN_VERSION) {
    return false;
  }
  if (getU32(&src[RUN_CHECKED_SIZE]) != fileChecksum(src, RUN_CHECKED_SIZE)) {
    return false;
  }
  dest.uptime_secs = getU32(&src[RUN_HEADER_SIZE]);
  dest.heap_min = getU32(&src[RUN_HEADER_SIZE + 4]);
  dest.stack_min = getU32(&src[RUN_HEADER_SIZE + 8]);
  dest.alerts = getU32(&src[RUN_HEADER_SIZE + 12]);
  return true;
}

void describePreviousRun(const RunSummary& run, char* dest, size_t dest_size) {
  char lasted[24];
  uint32_t minutes = run.uptime_secs / 60;
  uint32_t days = minutes / (24 * 60);
  uint32_t hours = (minutes / 60) % 24;
  if (days > 0) {
    snprintf(lasted, sizeof(lasted), "%ud %uh %02um", (unsigned)days, (unsigned)hours, (unsigned)(minutes % 60));
  } else if (hours > 0) {
    snprintf(lasted, sizeof(lasted), "%uh %02um", (unsigned)hours, (unsigned)(minutes % 60));
  } else {
    snprintf(lasted, sizeof(lasted), "%um", (unsigned)minutes);
  }
  snprintf(dest, dest_size, "previous run: at least %s, heap min %u k, stack min %u, alerts %u", lasted,
           (unsigned)(run.heap_min / 1024), (unsigned)run.stack_min, (unsigned)run.alerts);
}

RunClock::RunClock()
    : _started(false), _last_millis(0), _carry_millis(0), _uptime_secs(0), _since_note_millis(0), _noted_once(false) {
}

bool RunClock::tick(uint32_t now_millis) {
  if (!_started) {
    _started = true;
    _last_millis = now_millis;
    // what passed before the first call belongs to the run as well (the firmware's start)
    _uptime_secs = now_millis / 1000;
    _carry_millis = now_millis % 1000;
    _since_note_millis = now_millis;
  }
  uint32_t passed = now_millis - _last_millis;   // unsigned: right across the wrap-around
  _last_millis = now_millis;

  _carry_millis += passed;
  _uptime_secs += _carry_millis / 1000;
  _carry_millis %= 1000;

  // (a pause of the main loop longer than the interval gives one note, not several)
  uint32_t due_after = _noted_once ? RUN_NOTE_INTERVAL_MILLIS : RUN_FIRST_NOTE_MILLIS;
  if (0xFFFFFFFFu - _since_note_millis < passed) {
    _since_note_millis = 0xFFFFFFFFu;
  } else {
    _since_note_millis += passed;
  }
  if (_since_note_millis < due_after) {
    return false;
  }
  _since_note_millis = 0;
  _noted_once = true;
  return true;
}

}  // namespace cmdch
