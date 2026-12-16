#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../cmd_channel/CommandChannel.h"
#include "../guard/GuardEvents.h"
#include "LinkSession.h"

// The guard's log events on their way from the detector unit to the Heltec, which keeps the log
// ("guard log", guard::GuardLog).
//
// The unit keeps every event until the Heltec has said it has it. What was sent in a session
// that ended before the answer came goes again in the next one; the Heltec takes each event
// once (it knows them by the unit's run and a running number). With the link down the unit
// keeps up to EVENT_RELAY_CAPACITY of them, the oldest giving way. An event carries how long
// ago it happened, so the Heltec dates it right however late it arrives.
// No hardware dependencies.

namespace unitlink {

const uint8_t MSG_GUARD_EVENT = RELIABLE_FLAG | 0x60;    // unit -> host: run (4), number (4), age in ms (4),
                                                         // kind (1), text
const uint8_t MSG_GUARD_EVENT_HAVE = RELIABLE_FLAG | 0x61;   // host -> unit: run (4), all up to this number (4)
const size_t GUARD_EVENT_HEADER_SIZE = 13;
const int EVENT_RELAY_CAPACITY = 32;

// The unit's end: the guard there logs into this.
class EventRelay : public guard::EventLog {
public:
  // 'run': a number of this start of the unit (random), so that the Heltec does not take the
  // events of a restarted unit for ones it has.
  explicit EventRelay(uint32_t run);

  void tick(uint32_t now_millis) { _now = now_millis; }
  void record(uint8_t kind, const char* text, uint32_t age_millis) override;

  void pump(UnitSession& session);    // sends what has not gone in this session
  bool handle(const Frame& frame);    // the Heltec's answer; true when it was one
  void sessionChanged();              // what was sent but not answered goes again
  bool allSent() const;               // nothing waits to be sent in this session
  int waiting() const { return _count; }   // kept until the Heltec has it
  uint32_t dropped() const { return _dropped; }

private:
  struct Event {
    uint32_t number;
    uint32_t at_millis;
    uint8_t kind;
    bool sent;
    char text[cmdch::MAX_MESSAGE_LEN + 1];
  };

  Event _events[EVENT_RELAY_CAPACITY];
  int _first;
  int _count;
  uint32_t _next_number;
  uint32_t _run;
  uint32_t _now;
  uint32_t _dropped;
};

// The Heltec's end: takes each event into the log once, and answers.
class EventIntake {
public:
  explicit EventIntake(guard::EventLog& log);

  bool handle(const Frame& frame);     // true when it was an event
  void pump(HostSession& session);     // sends the answer that is due
  void sessionChanged() { _answer_due = false; }

private:
  guard::EventLog& _log;
  bool _known;            // an event of '_run' was taken
  uint32_t _run;
  uint32_t _number;       // the last one taken
  bool _answer_due;
};

}  // namespace unitlink
