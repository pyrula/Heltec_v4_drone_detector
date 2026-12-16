#pragma once

#include <stddef.h>

#include "../detector/SealedStore.h"
#include "../detector/StatsStore.h"
#include "../guard/GuardStore.h"
#include "LinkFiles.h"

// What the Heltec and the detector unit must have in common about the modules whose work
// moves between them: which modules, in which order, and which stored files travel along.
// Both boards build from this one description.

namespace unitlink {

// The modules, in the order of the list each board attaches: the drone detector, then the
// WiFi guard. The Heltec hands the commands of these words over while a unit works.
const int SWITCHED_MODULE_COUNT = 2;
static const char* const SWITCHED_COMMANDS[SWITCHED_MODULE_COUNT] = { "det", "guard" };

// Their stored files: two copies of each module's record (see det::SealedRecord), and two of
// the record with the counters of both, which the unit writes every few seconds (deferred).
const size_t GUARD_RECORD_SIZE = det::SEALED_HEADER_SIZE + guard::GUARD_CONTENT_SIZE;
const int MIRRORED_FILE_COUNT = 6;
const size_t MIRRORED_LARGEST = det::STORE_RECORD_SIZE > GUARD_RECORD_SIZE ? det::STORE_RECORD_SIZE : GUARD_RECORD_SIZE;
const size_t MIRRORED_TOTAL = 2 * det::STORE_RECORD_SIZE + 2 * GUARD_RECORD_SIZE + 2 * det::STATS_RECORD_SIZE;
const size_t MIRRORED_DEFERRED_TOTAL = 2 * det::STATS_RECORD_SIZE;

inline const MirroredFile* mirroredFiles() {
  static const MirroredFile FILES[MIRRORED_FILE_COUNT] = {
    { det::SealedStore::SLOT_PATHS[0], det::STORE_RECORD_SIZE, false },
    { det::SealedStore::SLOT_PATHS[1], det::STORE_RECORD_SIZE, false },
    { guard::SealedGuardStore::SLOT_PATHS[0], GUARD_RECORD_SIZE, false },
    { guard::SealedGuardStore::SLOT_PATHS[1], GUARD_RECORD_SIZE, false },
    { det::SealedStatsStore::SLOT_PATHS[0], det::STATS_RECORD_SIZE, true },
    { det::SealedStatsStore::SLOT_PATHS[1], det::STATS_RECORD_SIZE, true },
  };
  return FILES;
}

}  // namespace unitlink
