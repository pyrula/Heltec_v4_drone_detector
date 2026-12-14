#pragma once

#include <stdint.h>

// Staying on a WiFi channel after a frame that may be part of an attack.
//
// A radio that visits many channels is on each of them for a tenth of a second every few
// seconds. A flood of disconnect frames that is thin (a few dozen a second) leaves two or
// three frames in such a visit: too few to tell an attack from a router that sends a phone
// away, however long it goes on. So the first disconnect frame makes the radio stay where it
// is for HOLD_MILLIS: a flood shows itself in that time, and a single frame costs two seconds
// on one channel.
//
// Whoever sends such frames on purpose must not be able to keep the radio on his channel and
// away from all the others: after a hold the radio hops as usual for HOLD_PAUSE_MILLIS,
// whatever arrives. At worst it spends a tenth of its time held. An attack that was found goes
// on being followed by the usual visits.
//
// suspect() is called where the frames arrive (the radio task), left() by the timer that
// changes the channel. The two may meet: the worst that comes of it is one hold more or less.
// No hardware dependencies.

namespace det {

const uint32_t HOLD_MILLIS = 2000;
const uint32_t HOLD_PAUSE_MILLIS = 20000;

class ChannelHold {
public:
  ChannelHold() : _held(false), _until(0), _free_at(0), _holds(0) { }

  // Nothing is held and the next suspect frame holds at once (the radio starts anew).
  void clear() { _held = false; }

  // A frame that may be part of an attack arrived. True: the radio stays where it is from now.
  bool suspect(uint32_t now_millis) {
    if (_held && (int32_t)(now_millis - _free_at) < 0) {
      return false;   // holding already, or hopping for a while after the last hold
    }
    _until = now_millis + HOLD_MILLIS;
    _free_at = _until + HOLD_PAUSE_MILLIS;
    _held = true;
    _holds = _holds + 1;
    return true;
  }

  // How long the radio is to stay on its channel yet; 0: it may go on.
  uint32_t left(uint32_t now_millis) {
    if (!_held) {
      return 0;
    }
    if ((int32_t)(now_millis - _free_at) >= 0) {
      _held = false;   // (so that the millisecond counter can wrap around any number of times before the next one)
      return 0;
    }
    int32_t left_millis = (int32_t)(_until - now_millis);
    return left_millis > 0 ? (uint32_t)left_millis : 0;
  }

  uint32_t holds() const { return _holds; }   // since the start

private:
  volatile bool _held;         // a hold or the pause after it is under way
  volatile uint32_t _until;    // the hold ends
  volatile uint32_t _free_at;  // the pause after it ends
  volatile uint32_t _holds;
};

}  // namespace det
