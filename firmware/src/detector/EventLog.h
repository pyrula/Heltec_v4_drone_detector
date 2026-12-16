#pragma once

#include <stddef.h>
#include <stdint.h>

// What the drone detector and the WiFi guard hand to their logs ("det log", "guard log"): the
// beginning and the end of every detection or attack, what was still going on when a module
// stopped following it, restarts of watched networks, and when a module was switched on and off.
//
// The logs themselves are kept by the Heltec (evlog::FileLog). The modules on the detector unit
// hand their events to the link, which carries them there (unitlink::EventRelay).
// No hardware dependencies.

namespace evlog {

enum EventKind : uint8_t {
  EVENT_BEGINS = 1,        // a drone, an attack (or a tool nearby) was recognised
  EVENT_OVER = 2,          // ... it is gone, or over
  EVENT_INTERRUPTED = 3,   // ... it was still there when the module stopped following it
  EVENT_RESTART = 4,       // a watched network restarted
  EVENT_NOTE = 5,          // a module was switched on or off, the detector started
};

const int EVENT_KIND_LAST = EVENT_NOTE;

// The longest text of an event that is kept (an alert about a drone has three lines).
const size_t EVENT_TEXT_MAX = 234;

// The logs, as the link and the firmware number them.
enum LogId : uint8_t {
  LOG_DETECTOR = 0,
  LOG_GUARD = 1,
  LOG_COUNT = 2,
};

class EventSink {
public:
  virtual ~EventSink() { }
  // 'text' is what the user was (or would have been) told. 'age_millis': how long ago it
  // happened (an attack is logged when its alert goes out, which can be later than it began).
  virtual void record(uint8_t kind, const char* text, uint32_t age_millis) = 0;
};

}  // namespace evlog
