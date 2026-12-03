#pragma once

#include <stdint.h>
#include <string.h>

// A limit on unsolicited messages, shared by the modules that raise alerts, so that a
// busy sky and a WiFi attack together still cannot flood the message queue.

namespace cmdch {

const int ALERTS_PER_MINUTE = 6;
const uint32_t ALERT_WINDOW_MILLIS = 60000;

class AlertBudget {
public:
  AlertBudget() : _next(0), _recorded(0) { memset(_times, 0, sizeof(_times)); }

  // May an alert go out now? True counts it. Whoever is refused tries again later.
  bool allow(uint32_t now_millis) {
    if (_recorded >= ALERTS_PER_MINUTE && now_millis - _times[_next] < ALERT_WINDOW_MILLIS) {
      return false;   // the oldest of the last alerts is still inside the window
    }
    _times[_next] = now_millis;
    _next = (_next + 1) % ALERTS_PER_MINUTE;
    if (_recorded < ALERTS_PER_MINUTE) {
      _recorded++;
    }
    return true;
  }

private:
  uint32_t _times[ALERTS_PER_MINUTE];   // when the latest alerts went out (ring)
  int _next;
  int _recorded;
};

}  // namespace cmdch
