#pragma once

#include <stddef.h>
#include <stdint.h>

// A few figures about the current run, noted down every now and then so that the next run
// can tell them: after a restart the counters start at zero, and what a night of work looked
// like (how long it ran, how little memory was left at the worst moment) would be gone.
// No hardware dependencies; where the note is kept is up to the firmware glue.

namespace cmdch {

struct RunSummary {
  uint32_t uptime_secs;   // how long the run had lasted when this was noted
  uint32_t heap_min;      // least free internal memory since its start, bytes
  uint32_t stack_min;     // least free stack of the main task since its start, bytes
  uint32_t alerts;        // alerts of the modules (drones, attacks) since its start
};

// Fixed-size, versioned record with a checksum. Unknown or damaged data decodes to false.
const size_t RUN_SUMMARY_BLOB_SIZE = 24;
void encodeRunSummary(const RunSummary& src, uint8_t dest[RUN_SUMMARY_BLOB_SIZE]);
bool decodeRunSummary(const uint8_t* src, size_t len, RunSummary& dest);

// "previous run: at least 9h 15m, heap min 47 k, stack min 4332, alerts 0"
// ("at least": the run went on for up to RUN_NOTE_INTERVAL_MILLIS after its last note).
void describePreviousRun(const RunSummary& run, char* dest, size_t dest_size);

// The first note comes early, so that a short run leaves one too; then at a steady pace.
// (ESP32: a note is one small value in the chip's settings area, which spreads its writes;
// at this pace the flash outlives the device many times over.)
const uint32_t RUN_FIRST_NOTE_MILLIS = 5UL * 60UL * 1000UL;
const uint32_t RUN_NOTE_INTERVAL_MILLIS = 15UL * 60UL * 1000UL;

// Tells when a note is due and how long the run has lasted. Counts the seconds itself, so
// the figure stays right when the millisecond counter wraps around (after 49 days).
class RunClock {
public:
  RunClock();

  // Call on every pass of the main loop. True when a note is due now.
  bool tick(uint32_t now_millis);

  uint32_t uptimeSecs() const { return _uptime_secs; }

private:
  bool _started;
  uint32_t _last_millis;
  uint32_t _carry_millis;     // milliseconds not yet counted as a whole second
  uint32_t _uptime_secs;
  uint32_t _since_note_millis;
  bool _noted_once;
};

}  // namespace cmdch
