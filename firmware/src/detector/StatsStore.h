#pragma once

#include <stddef.h>
#include <stdint.h>

#include "SealedRecord.h"

// The counters of the drone detector and of the WiFi guard, kept so that they survive a
// restart, a power cut and the work moving between the Heltec and the detector unit. They
// go back to zero only when the user says so ("det stats reset", "guard stats reset").
//
// One sealed record (two files, sequence number, checksum: see det::SealedRecord) with one
// part per module. It is small and written often (every few minutes; on the detector unit
// every few seconds, to a copy in memory that the Heltec stores at its own pace), apart from
// the records with the settings and the detection log, which would cost far more to write.
//
// A part is a format byte, a version, two spare bytes and then numbers of four bytes each
// (least significant byte first). A part of all zeros holds nothing. A later version may
// append numbers: an earlier part is read with those as zero.
//
// No hardware dependencies.

namespace det {

const int STATS_PART_DETECTOR = 0;
const int STATS_PART_GUARD = 1;
const int STATS_PART_COUNT = 2;
const size_t STATS_PART_SIZE = 64;
const int STATS_PART_WORDS = (int)((STATS_PART_SIZE - 4) / 4);
const size_t STATS_CONTENT_SIZE = STATS_PART_COUNT * STATS_PART_SIZE;
const size_t STATS_RECORD_SIZE = SEALED_HEADER_SIZE + STATS_CONTENT_SIZE;
const size_t STATS_STORE_WORK_SIZE = 2 * STATS_RECORD_SIZE;

// How often the counters are written while a module works. On the detector unit they go to
// the Heltec's memory, which stores them at the long interval: lost with the unit are at
// most the last few seconds, lost with the power of the whole detector the last minutes.
const uint32_t STATS_SAVE_MILLIS = 300000;
const uint32_t STATS_SAVE_MILLIS_ON_UNIT = 10000;

class StatsStore {
public:
  virtual ~StatsStore() { }
  // The numbers of one part, 'count' of them at most. False: nothing stored (or nothing usable),
  // 'dest' is all zero.
  virtual bool load(int part, uint32_t* dest, int count) = 0;
  virtual bool save(int part, const uint32_t* src, int count) = 0;
  // True when stored data was found damaged and was ignored.
  virtual bool damagedDataFound() const { return false; }
  // What is stored may have been changed by another board: read it anew on the next use.
  virtual void reopen() { }
};

// Encoding of one part, for the store and the tests.
void encodeStatsPart(const uint32_t* src, int count, uint8_t dest[STATS_PART_SIZE]);
bool decodeStatsPart(const uint8_t* src, uint32_t* dest, int count);   // false: empty or not ours

class SealedStatsStore : public StatsStore {
public:
  // 'work' must hold STATS_STORE_WORK_SIZE bytes and stay valid.
  SealedStatsStore(BlobFiles& files, uint8_t* work, size_t work_size);

  bool load(int part, uint32_t* dest, int count) override;
  bool save(int part, const uint32_t* src, int count) override;
  bool damagedDataFound() const override { return _damaged_found; }
  void reopen() override;

  static const char* const SLOT_PATHS[2];

private:
  bool ensureLoaded();

  SealedRecord _record;
  bool _loaded;
  bool _damaged_found;
};

// Where a module's counting began, when the clock was not set at that moment: found out
// later, once the clock is set within the same run of the board. Shared by both modules.
struct CountingStart {
  uint32_t epoch;            // seconds since 1970; 0 = not known
  bool pending;              // began in this run while the clock was not set
  uint32_t began_millis;     // ... at this time of the board's run

  // A fresh count from now on.
  void begin(uint32_t now_millis, uint32_t now_epoch);
  // The clock may have been set meanwhile: true when 'epoch' was found out just now.
  bool settle(uint32_t now_millis, uint32_t now_epoch);
};

}  // namespace det
