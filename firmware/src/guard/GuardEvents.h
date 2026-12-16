#pragma once

#include <stdint.h>

// What the WiFi guard hands to its log ("guard log"): the beginning and the end of every attack
// and of every attack tool nearby, attacks it stopped following before they were over, restarts
// of watched networks, and when watching was switched on and off.
//
// The log itself is kept by the Heltec (guard::GuardLog). The guard on the detector unit hands
// its events to the link, which carries them there (unitlink::EventRelay).
// No hardware dependencies.

namespace guard {

enum EventKind : uint8_t {
  EVENT_BEGINS = 1,        // an attack (or a tool nearby) was recognised
  EVENT_OVER = 2,          // ... it is over
  EVENT_INTERRUPTED = 3,   // ... it was still going on when the guard stopped following it
  EVENT_RESTART = 4,       // a watched network restarted
  EVENT_NOTE = 5,          // watching was switched on or off
};

const int EVENT_KIND_LAST = EVENT_NOTE;

class EventLog {
public:
  virtual ~EventLog() { }
  // 'text' is what the user was (or would have been) told. 'age_millis': how long ago it
  // happened (an attack is logged when its alert goes out, which can be later than it began).
  virtual void record(uint8_t kind, const char* text, uint32_t age_millis) = 0;
};

}  // namespace guard
