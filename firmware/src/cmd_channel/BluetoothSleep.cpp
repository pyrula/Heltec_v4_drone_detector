#include "BluetoothSleep.h"

#include <stdio.h>
#include <string.h>

namespace btsleep {

SleepModule::SleepModule(Controller& controller, Settings& settings)
    : _controller(controller), _settings(settings), _wanted(true), _stack_started(false), _prepared(false),
      _allowed(false), _refused(false), _scanning(false), _start_failed(false), _notice_sent(false),
      _clock_known(false), _started_at(0) {
}

void SleepModule::begin() {
  bool stored = true;
  _wanted = _settings.loadSleep(stored) ? stored : true;
}

void SleepModule::stackStarts() {
  if (_stack_started) {
    return;
  }
  _stack_started = true;
  if (!_wanted) {
    return;   // the firmware starts Bluetooth its own way
  }
  _prepared = _controller.startWithSleep();
  _allowed = _prepared;   // a controller started with its sleep sleeps from the start
  _start_failed = !_prepared;
  apply();
}

void SleepModule::scanning(bool on) {
  _scanning = on;
  apply();
}

// Tells the controller what follows from the setting and from the listening, when that is
// something else than it was last told.
void SleepModule::apply() {
  if (!_prepared) {
    return;
  }
  bool allow = _wanted && !_scanning;
  if (allow == _allowed) {
    _refused = false;   // it is as it should be, whatever was refused before
    return;
  }
  if (_controller.allowSleep(allow)) {
    _allowed = allow;
    _refused = false;
  } else {
    _refused = true;
  }
}

void SleepModule::help(cmdch::Reply& reply) {
  reply.line("bt - Bluetooth radio: does it sleep");
  reply.line("bt sleep on|off - Bluetooth radio sleeps between its events (saves battery)");
}

bool SleepModule::describeState(char* text, size_t size) const {
  if (!_wanted) {
    snprintf(text, size, "BT sleep OFF");
  } else if (_refused || _start_failed) {
    snprintf(text, size, "BT sleep NOT WORKING");
  } else if (_stack_started && !_prepared) {
    snprintf(text, size, "BT sleep ON after restart");   // switched on in a run that started without it
  } else {
    snprintf(text, size, "BT sleep ON");
  }
  return true;
}

bool SleepModule::handleCommand(const char* command, const char* args, cmdch::Reply& reply) {
  if (strcmp(command, "bt") != 0) {
    return false;
  }

  if (*args == 0) {
    if (!_wanted) {
      reply.line("Bluetooth sleep OFF: the radio stays awake");
      reply.line("'bt sleep on' saves battery");
    } else if (_refused) {
      reply.line("Bluetooth sleep ON, but NOT working: the radio did not take the change");
    } else if (_stack_started && !_prepared) {
      if (_start_failed) {
        reply.line("Bluetooth sleep ON, but NOT working: the radio could not be started with it");
      } else {
        reply.line("Bluetooth sleep ON, working after a restart");
      }
    } else if (!_stack_started) {
      reply.line("Bluetooth sleep ON (Bluetooth is not in use yet)");
    } else if (_scanning) {
      reply.line("Bluetooth sleep ON, awake now: the board itself listens for Bluetooth");
    } else {
      reply.line("Bluetooth sleep ON: the radio sleeps between its events");
    }
    return true;
  }

  if (strcmp(args, "sleep off") == 0) {
    bool stored = _settings.saveSleep(false);
    _wanted = false;
    apply();
    if (_refused) {
      reply.line("Bluetooth sleep OFF, but the radio did NOT take the change; it does after a restart");
    } else {
      reply.line("Bluetooth sleep OFF: the radio stays awake (uses more battery)");
    }
    if (!stored) {
      reply.line("could NOT be stored: after a restart it sleeps again");
    }
    return true;
  }

  if (strcmp(args, "sleep on") == 0) {
    bool stored = _settings.saveSleep(true);
    _wanted = true;
    apply();
    if (_refused) {
      reply.line("Bluetooth sleep ON, but the radio did NOT take the change; it does after a restart");
    } else if (_stack_started && !_prepared) {
      reply.line("Bluetooth sleep ON after a restart (the radio was started without it)");
    } else {
      reply.line("Bluetooth sleep ON");
    }
    if (!stored) {
      reply.line("could NOT be stored: after a restart it is off again");
    }
    return true;
  }

  reply.line("Usage: bt | bt sleep on|off");
  return true;
}

void SleepModule::loop(cmdch::CommandChannel& channel, uint32_t now_millis) {
  if (!_clock_known) {
    _clock_known = true;
    _started_at = now_millis;
  }
  if (_start_failed && !_notice_sent && now_millis - _started_at >= START_NOTICE_DELAY_MILLIS) {
    _notice_sent = true;
    channel.alert("Bluetooth sleep is NOT working: the radio could not be started with it. "
                  "The board works as usual but uses more battery");
  }
}

}  // namespace btsleep
