#include "LinkNodes.h"

#include <stdio.h>
#include <string.h>

namespace unitlink {

/* ---------------------------------------- the host ---------------------------------------- */

HostNode::HostNode(Port& port, uint8_t* queue, size_t queue_size, const char* own_version,
                   uint16_t max_message_len, uint8_t first_session, cmdch::Sink& sink)
    : _session(port, queue, queue_size, own_version, max_message_len, first_session), _line(_session),
      _radio(NULL), _sink(sink), _events(NULL), _alerts(0),
      _session_alerts(0), _files(NULL), _position(NULL), _clock(NULL), _context_sent(false), _context_at(0),
      _modules(NULL),
      _module_count(0), _unit_work(0), _reported(false), _resting(false) {
  _report.reset_reason = UNIT_RESET_UNKNOWN;
  _report.faults = 0;
  _report.psram_kb = 0;
}

bool unitReportAbnormal(const UnitReport& report) {
  return report.faults != 0 || report.reset_reason == UNIT_RESET_PANIC ||
         report.reset_reason == UNIT_RESET_WATCHDOG || report.reset_reason == UNIT_RESET_BROWNOUT;
}

static const char* resetReasonName(uint8_t reason) {
  switch (reason) {
    case UNIT_RESET_POWER_ON:
      return "power on";
    case UNIT_RESET_SOFTWARE:
      return "software";
    case UNIT_RESET_PANIC:
      return "crash";
    case UNIT_RESET_WATCHDOG:
      return "watchdog";
    case UNIT_RESET_BROWNOUT:
      return "brownout";
    default:
      return "unknown";
  }
}

void describeUnitReport(const UnitReport& report, char* dest, size_t dest_size) {
  if (report.faults == 0) {
    snprintf(dest, dest_size, "self-test OK, last restart: %s, psram %u k", resetReasonName(report.reset_reason),
             (unsigned)report.psram_kb);
    return;
  }
  static const struct {
    uint8_t fault;
    const char* name;
  } FAULTS[] = {
    { UNIT_FAULT_MEMORY, "memory" },
    { UNIT_FAULT_WIFI_24, "wifi 2.4 GHz" },
    { UNIT_FAULT_WIFI_5, "wifi 5 GHz" },
    { UNIT_FAULT_BLE, "bluetooth" },
  };
  char failed[64];
  size_t used = 0;
  failed[0] = 0;
  uint8_t known = 0;
  for (size_t i = 0; i < sizeof(FAULTS) / sizeof(FAULTS[0]); i++) {
    known |= FAULTS[i].fault;
    if ((report.faults & FAULTS[i].fault) != 0 && used < sizeof(failed)) {
      int written = snprintf(&failed[used], sizeof(failed) - used, "%s%s", used > 0 ? ", " : "", FAULTS[i].name);
      used += written > 0 ? (size_t)written : 0;
    }
  }
  if ((report.faults & ~known) != 0 && used < sizeof(failed)) {   // a fault a later version of the unit knows
    snprintf(&failed[used], sizeof(failed) - used, "%sother", used > 0 ? ", " : "");
  }
  snprintf(dest, dest_size, "self-test FAILED: %s; last restart: %s", failed, resetReasonName(report.reset_reason));
}

void HostNode::attachModules(cmdch::Module* const* modules, int count) {
  _modules = modules;
  _module_count = count < 0 ? 0 : count > MAX_SWITCHED_MODULES ? MAX_SWITCHED_MODULES : count;
}

void HostNode::sendContext(uint32_t now_millis) {
  if (_position == NULL || _clock == NULL) {
    return;
  }
  uint8_t context[CONTEXT_SIZE];
  encodeContext(_position->ownPosition(), _clock->epochSeconds(), context);
  _session.send(MSG_CONTEXT, context, sizeof(context));
  _context_sent = true;
  _context_at = now_millis;
}

bool HostNode::sendCommand(const char* command, const char* args) {
  char line[cmdch::MAX_COMMAND_LEN + 1];
  size_t command_len = strlen(command);
  size_t args_len = args != NULL ? strlen(args) : 0;
  if (command_len == 0 || command_len + (args_len > 0 ? 1 + args_len : 0) > cmdch::MAX_COMMAND_LEN) {
    return false;
  }
  memcpy(line, command, command_len);
  size_t len = command_len;
  if (args_len > 0) {
    line[len++] = ' ';
    memcpy(&line[len], args, args_len);
    len += args_len;
  }
  return _session.send(MSG_COMMAND, (const uint8_t*)line, len);
}

bool HostNode::describeRadio(char* dest, size_t dest_size) const {
  if (_radio == NULL) {
    return false;
  }
  if (_radio->listening()) {
    snprintf(dest, dest_size, "this board's radio: listens for the unit (WiFi 2.4 GHz%s)",
             _radio->guardListening() ? ", guard" : "");
  } else if (_radio->error()[0] != 0) {
    snprintf(dest, dest_size, "this board's radio: NOT used (%s)", _radio->error());
  } else {
    snprintf(dest, dest_size, "this board's radio: not asked for");
  }
  return true;
}

bool HostNode::askToRest() {
  uint8_t nothing = 0;
  return _session.send(MSG_REST, &nothing, 1);
}

void HostNode::rest(uint32_t now_millis) {
  if (!_session.connected()) {
    return;
  }
  _alerts += _session_alerts;
  _session_alerts = 0;
  if (_files != NULL) {
    _files->stop();
  }
  if (_radio != NULL) {
    _radio->release();   // the unit sleeps: this board's radio has nobody to listen for
  }
  _session.close(now_millis);
  _unit_work = 0;
  _resting = true;   // the modules of this board stay paused: there is nothing to do
}

void HostNode::wake(uint32_t now_millis) {
  if (_resting) {
    _session.holdOff(now_millis, 0);
  }
}

void HostNode::giveUpRest() {
  if (!_resting) {
    return;
  }
  _resting = false;
  for (int i = 0; i < _module_count; i++) {
    _modules[i]->resume(false);
  }
}

NodeEvent HostNode::loop(uint32_t now_millis) {
  while (true) {
    switch (_session.poll(now_millis)) {
      case SESSION_NOTHING:
        if (_session.connected()) {
          if (_files != NULL) {
            _files->pump(_session);
            _files->tick(now_millis);
          }
          if (_events != NULL) {
            _events->pump(_session);
          }
          if (!_context_sent || now_millis - _context_at >= CONTEXT_MILLIS) {
            sendContext(now_millis);
          }
          if (_radio != NULL) {
            _radio->pump(now_millis);
          }
        }
        return NODE_NOTHING;
      case SESSION_CONNECTED: {
        // The modules here stop and store what they have; only then are the files read and
        // sent. Who was at work goes first: it is in the unit's hands before the files are.
        // (A unit that was switched off with nothing to do comes back to nothing to do: the
        // modules here were paused all the while and know nothing newer.)
        uint8_t modules[2] = { (uint8_t)_module_count, 0 };
        for (int i = 0; i < _module_count; i++) {
          if (!_resting && _modules[i]->wantsToWork()) {
            modules[1] |= (uint8_t)(1 << i);
          }
          _modules[i]->pause();
        }
        if (_radio != NULL) {
          _radio->release();   // lent anew when this unit asks for it
        }
        _resting = false;
        _unit_work = modules[1];
        _reported = false;
        _session.send(MSG_MODULES, modules, sizeof(modules));
        if (_files != NULL) {
          _files->begin();
        }
        if (_events != NULL) {
          _events->sessionChanged();
        }
        _context_sent = false;
        return NODE_CONNECTED;
      }
      case SESSION_LOST:
        _alerts += _session_alerts;
        _session_alerts = 0;
        if (_files != NULL) {
          _files->stop();   // a file that was arriving in pieces is not stored
        }
        if (_radio != NULL) {
          _radio->release();   // before the modules here take the radio back
        }
        for (int i = 0; i < _module_count; i++) {
          _modules[i]->resume((_unit_work & (1 << i)) != 0);
        }
        return NODE_LOST;
      case SESSION_INCOMPATIBLE:
        return NODE_INCOMPATIBLE;
      case SESSION_MESSAGE: {
        const Frame& frame = _session.message();
        if (frame.type == MSG_UNIT_STATE) {
          if (frame.len >= UNIT_STATE_SIZE) {
            _unit_work = frame.payload[0];
            _session_alerts = (uint32_t)frame.payload[1] | ((uint32_t)frame.payload[2] << 8) |
                              ((uint32_t)frame.payload[3] << 16) | ((uint32_t)frame.payload[4] << 24);
          }
          break;
        }
        if (_files != NULL && _files->handle(frame)) {
          break;
        }
        if (_events != NULL && _events->handle(frame)) {
          break;
        }
        if (_radio != NULL && _radio->handle(frame, now_millis)) {
          break;
        }
        if (frame.type == MSG_REST_READY) {
          return NODE_REST_READY;
        }
        if (frame.type == MSG_UNIT_REPORT) {
          if (frame.len < UNIT_REPORT_SIZE) {
            break;
          }
          _report.reset_reason = frame.payload[0];
          _report.faults = frame.payload[1];
          _report.psram_kb = (uint16_t)(frame.payload[2] | (frame.payload[3] << 8));
          _reported = true;
          return NODE_REPORT;
        }
        if (frame.type != MSG_TEXT || frame.len < 2) {
          break;   // something of a later version, or nothing to say
        }
        char text[cmdch::MAX_MESSAGE_LEN + 1];
        size_t len = (size_t)frame.len - 1;
        if (len > cmdch::MAX_MESSAGE_LEN) {
          len = cmdch::MAX_MESSAGE_LEN;
        }
        memcpy(text, &frame.payload[1], len);
        text[len] = 0;   // (a zero byte inside would end it earlier: text holds none)
        if (text[0] == 0) {
          break;
        }
        _sink.deliver(text, (frame.payload[0] & TEXT_FLAG_ALERT) != 0);
        break;
      }
    }
  }
}

RemoteCommands::RemoteCommands(HostNode& node, const char* const* commands, int command_count)
    : _node(node), _commands(commands), _command_count(command_count) {
}

bool RemoteCommands::handsOver(const char* command) const {
  for (int i = 0; i < _command_count; i++) {
    if (strcmp(command, _commands[i]) == 0) {
      return true;
    }
  }
  return false;
}

bool RemoteCommands::handleCommand(const char* command, const char* args, cmdch::Reply& reply) {
  if (!_node.connected()) {
    return false;   // no unit: the module on this board answers
  }
  if (!handsOver(command)) {
    return false;
  }
  if (!_node.sendCommand(command, args)) {
    reply.line("Detector unit is busy: send the command again.");
  }
  return true;   // the answer comes from the unit
}

/* ------------------------------------ the host's switch ------------------------------------ */

UnitSwitch::UnitSwitch(HostNode& node, const char* const* commands, int command_count, const UnitPolicy& policy)
    : RemoteCommands(node, commands, command_count), _policy(policy), _power(NULL), _memory(NULL),
      _state(UNIT_AWAITED), _started(false), _expected(false), _now(0), _since(0), _attempt_at(0),
      _restart_due(false), _in_reset(false), _reset_at(0), _connections(0), _losses(0), _restarts(0),
      _failed_in_a_row(0), _hold_millis(0), _programmer(NULL), _program_tries(0),
      _program_for_answerer(false), _program_told(false), _no_bootloader(false), _program_failed(false),
      _quiet_since(0), _rest_asked(false), _rest_asked_at(0), _rest_refused(false), _rests(0), _held_count(0) {
}

// (pluggable) How long the Heltec keeps the work after this many short sessions in a row.
static uint32_t holdAfter(uint8_t failed_in_a_row) {
  if (failed_in_a_row < 2) {
    return 0;
  }
  uint32_t hold = UNIT_FIRST_HOLD_MILLIS;
  for (uint8_t i = 2; i < failed_in_a_row && hold < UNIT_MAX_HOLD_MILLIS; i++) {
    hold *= 2;
  }
  return hold < UNIT_MAX_HOLD_MILLIS ? hold : UNIT_MAX_HOLD_MILLIS;
}

static bool sameWord(const char* text, const char* word) {
  while (*text == ' ') {
    text++;
  }
  size_t len = strlen(word);
  for (size_t i = 0; i < len; i++) {
    char c = text[i];
    if (c >= 'A' && c <= 'Z') {
      c = (char)(c - 'A' + 'a');
    }
    if (c != word[i]) {
      return false;
    }
  }
  text += len;
  while (*text == ' ') {
    text++;
  }
  return *text == 0;
}

bool UnitSwitch::describeState(char* text, size_t size) const {
  bool unit_has_them = _state == UNIT_CONNECTED || _state == UNIT_ASLEEP || _state == UNIT_WAKING;
  if (!unit_has_them || size == 0) {
    return false;   // the modules of this board speak for themselves
  }
  text[0] = 0;
  size_t used = 0;
  for (int i = 0; i < _command_count; i++) {
    int written = snprintf(text + used, size - used, "%s%s %s", i > 0 ? ", " : "", _commands[i],
                           _node.unitWorks(i) ? "ON" : "OFF");
    if (written < 0 || (size_t)written >= size - used) {
      text[used] = 0;
      break;
    }
    used += (size_t)written;
  }
  return used > 0;
}

void UnitSwitch::help(cmdch::Reply& reply) {
  if (_expected || _connections > 0) {   // a board that never had a unit shows nothing of it
    reply.line("unit - detector unit state; unit forget");
  }
}

// A command for a unit that is switched off, or on its way back: kept until it is there.
void UnitSwitch::holdCommand(const char* command, const char* args, cmdch::Reply& reply) {
  size_t command_len = strlen(command);
  size_t args_len = args != NULL ? strlen(args) : 0;
  if (_held_count >= UNIT_HELD_COMMANDS || command_len + 1 + args_len > cmdch::MAX_COMMAND_LEN) {
    reply.line("Detector unit is waking up: send the command again.");
    return;
  }
  snprintf(_held[_held_count], sizeof(_held[_held_count]), args_len > 0 ? "%s %s" : "%s", command, args);
  _held_count++;
}

bool UnitSwitch::handleCommand(const char* command, const char* args, cmdch::Reply& reply) {
  if (strcmp(command, "unit") != 0) {
    if (!handsOver(command)) {
      return false;
    }
    if (_state == UNIT_ASLEEP || _state == UNIT_WAKING || (_state == UNIT_CONNECTED && _held_count > 0)) {
      holdCommand(command, args, reply);   // loop() wakes the unit; kept ones go first
      return true;
    }
    if (_state == UNIT_CONNECTED) {
      _quiet_since = _now;
      _rest_asked = false;   // (a unit that has stored everything already goes back to work for it)
    }
    return RemoteCommands::handleCommand(command, args, reply);
  }
  if (sameWord(args, "")) {
    char line[120];
    describe(line, sizeof(line));
    reply.line(line);
    if (_state == UNIT_CONNECTED && _node.unitReported()) {
      describeUnitReport(_node.unitReport(), line, sizeof(line));
      reply.line(line);
    }
    if (_state == UNIT_CONNECTED && _node.describeRadio(line, sizeof(line))) {
      reply.line(line);
    }
  } else if (sameWord(args, "forget")) {
    if (_state == UNIT_CONNECTED || _state == UNIT_ASLEEP || _state == UNIT_WAKING) {
      reply.line("The detector unit is connected: nothing to forget");
    } else {
      _expected = false;
      if (_memory != NULL) {
        _memory->rememberUnit(false);
      }
      if (_state == UNIT_GIVEN_UP && _connections == 0) {
        _state = UNIT_ABSENT;
      }
      reply.line("Detector unit forgotten: it is not missed at the next start");
    }
  } else {
    reply.line("Usage: unit | unit forget");
  }
  return true;
}

// The unit is restarted by its enable pin, and waited for anew.
void UnitSwitch::restartUnit(uint32_t now_millis) {
  _restart_due = false;
  _attempt_at = now_millis;
  if (_power != NULL) {
    _power->enable(false);
    _in_reset = true;
    _reset_at = now_millis;
    _restarts++;
  }
}

// No unit is looked for any more until this board restarts: nobody is called, and the line's
// serial driver gives its memory back.
void UnitSwitch::endTheSearch(State state, uint32_t now_millis) {
  _node.holdOff(now_millis, HOLD_FOREVER);
  _restart_due = false;
  _in_reset = false;
  _state = state;
  _since = now_millis;
  if (_power != NULL) {
    _power->lineNotNeeded();
  }
}

void UnitSwitch::giveUp(cmdch::CommandChannel& channel, uint32_t now_millis) {
  if (_power != NULL) {
    _power->enable(false);   // stays in reset: it neither draws its current nor talks
  }
  endTheSearch(UNIT_GIVEN_UP, now_millis);
  if (_program_failed) {
    channel.alert("Detector unit: writing its program FAILED %u times (%s): detection runs on this board "
                  "until it restarts",
                  (unsigned)_program_tries, _programmer->failure());
  } else if (_connections > 0) {
    channel.alert("Detector unit FAILED %u times in a row: switched off until this board restarts, "
                  "detection continues on this board",
                  (unsigned)_failed_in_a_row);
  } else {
    channel.alert("Detector unit does not answer: detection runs on this board. "
                  "If the unit was removed: unit forget");
  }
}

// The unit did not come (back) in time.
void UnitSwitch::attemptFailed(cmdch::CommandChannel& channel, uint32_t now_millis) {
  if (_failed_in_a_row < 0xFF) {
    _failed_in_a_row++;
  }
  if (_policy.give_up_after > 0 && _failed_in_a_row >= _policy.give_up_after) {
    giveUp(channel, now_millis);
  } else {
    restartUnit(now_millis);
  }
}

// The unit's program is written into it. False: not possible, or tried often enough.
bool UnitSwitch::startProgramming(uint32_t now_millis, bool unit_answered) {
  if (_programmer == NULL || _no_bootloader || _program_tries >= PROGRAM_TRIES) {
    return false;
  }
  if (!_programmer->start(now_millis, _program_tries + 1)) {
    return false;
  }
  _program_tries++;
  _program_for_answerer = unit_answered;
  _program_told = false;
  _node.holdOff(now_millis, HOLD_FOREVER);   // nobody is called meanwhile
  _restart_due = false;
  _in_reset = false;
  _state = UNIT_PROGRAMMING;
  _since = now_millis;
  return true;
}

void UnitSwitch::tellIncompatible(cmdch::CommandChannel& channel, uint32_t now_millis) {
  if (_policy.search_millis > 0) {
    endTheSearch(UNIT_INCOMPATIBLE, now_millis);   // it is soldered in: no other one will answer
  } else {
    _state = UNIT_INCOMPATIBLE;
    _since = now_millis;
  }
  if (_node.unitHasOtherProgram()) {
    channel.alert("Detector unit NOT used: its program (%s) is not the one this board works with, and "
                  "could not be replaced. Detection runs on this board.",
                  _node.unitVersion());
  } else {
    channel.alert("Detector unit NOT used: its link version is %u, this board's is %u (unit firmware %s). "
                  "Update the older of the two.",
                  (unsigned)_node.unitLinkVersion(), (unsigned)LINK_VERSION, _node.unitVersion());
  }
}

void UnitSwitch::programLoop(cmdch::CommandChannel& channel, uint32_t now_millis) {
  switch (_programmer->loop(now_millis)) {
    case PROGRAM_WRITING:
      if (!_program_told) {
        _program_told = true;
        channel.alert("Detector unit: writing its program into it (try %u of %u). Detection runs on this "
                      "board meanwhile.",
                      (unsigned)_program_tries, (unsigned)PROGRAM_TRIES);
      }
      break;
    case PROGRAM_DONE:
      channel.alert("Detector unit: program written in %u s, starting it",
                    (unsigned)((now_millis - _since) / 1000));
      if (!_expected) {
        _expected = true;   // there is a unit: from now on it is missed when it does not answer
        if (_memory != NULL) {
          _memory->rememberUnit(true);
        }
      }
      _state = UNIT_AWAITED;
      _since = now_millis;
      _attempt_at = now_millis;
      _node.holdOff(now_millis, 0);
      break;
    case PROGRAM_NO_ANSWER:
      // nothing there that could be programmed: everything goes on as without a programmer
      _no_bootloader = true;
      _program_tries--;
      if (_program_for_answerer) {
        tellIncompatible(channel, now_millis);
        break;
      }
      _since = now_millis;
      if (_expected) {
        _state = UNIT_AWAITED;
        _node.holdOff(now_millis, 0);
        attemptFailed(channel, now_millis);
      } else {
        endTheSearch(UNIT_ABSENT, now_millis);   // this board has no unit: nothing more to look for
      }
      break;
    case PROGRAM_FAILED:
    case PROGRAM_IDLE:
      if (_program_tries >= PROGRAM_TRIES || !_programmer->start(now_millis, _program_tries + 1)) {
        _program_failed = true;
        giveUp(channel, now_millis);
        break;
      }
      _program_tries++;
      _program_told = false;   // the next try is told again
      _since = now_millis;
      break;
    case PROGRAM_CALLING:
      break;
  }
}

// A unit with nothing to do: asked to store everything once that has lasted long enough.
// Its answer (NODE_REST_READY) switches it off.
void UnitSwitch::restLoop(uint32_t now_millis) {
  while (_held_count > 0) {   // the unit is back: what was kept for it goes first
    if (!_node.sendCommand(_held[0], NULL)) {
      return;   // its queue is full: on with it at the next pass
    }
    for (int i = 1; i < _held_count; i++) {
      memcpy(_held[i - 1], _held[i], sizeof(_held[0]));
    }
    _held_count--;
    _quiet_since = now_millis;
  }
  if (_power == NULL || _policy.rest_after_millis == 0 || _rest_refused) {
    return;
  }
  if (_rest_asked) {
    if (now_millis - _rest_asked_at >= UNIT_REST_ANSWER_MILLIS) {
      _rest_asked = false;
      _rest_refused = true;   // a unit that does not know the word: it stays on
    }
    return;
  }
  for (int i = 0; i < _command_count; i++) {
    if (_node.unitWorks(i)) {
      _quiet_since = now_millis;
      return;
    }
  }
  if (now_millis - _quiet_since >= _policy.rest_after_millis && _node.askToRest()) {
    _rest_asked = true;
    _rest_asked_at = now_millis;
  }
}

void UnitSwitch::fallAsleep(uint32_t now_millis) {
  _rest_asked = false;
  _node.rest(now_millis);
  _power->enable(false);
  _state = UNIT_ASLEEP;
  _since = now_millis;
  _rests++;
}

// The unit did not come back from its sleep: it is a lost unit now, and what was kept for it
// is carried out by the modules of this board.
void UnitSwitch::wakeFailed(cmdch::CommandChannel& channel, uint32_t now_millis) {
  _node.giveUpRest();
  for (int i = 0; i < _held_count; i++) {
    channel.submit(_held[i], strlen(_held[i]));
  }
  _held_count = 0;
  unitLost(channel, now_millis);
}

void UnitSwitch::unitLost(cmdch::CommandChannel& channel, uint32_t now_millis) {
  bool was_stable = now_millis - _since >= UNIT_STABLE_MILLIS;
  _rest_asked = false;
  _state = UNIT_LOST;
  _since = now_millis;
  _losses++;
  if (was_stable) {
    _failed_in_a_row = 0;
  } else if (_failed_in_a_row < 0xFF) {
    _failed_in_a_row++;
  }

  if (_policy.give_up_after == 0) {   // a unit in a socket: held off when it keeps coming and going
    _hold_millis = holdAfter(_failed_in_a_row);
    if (_hold_millis > 0) {
      _node.holdOff(now_millis, _hold_millis);
      channel.alert("Detector unit lost again: detection continues on this board, the unit is tried again in %u s",
                    (unsigned)(_hold_millis / 1000));
    } else {
      channel.alert("Detector unit lost: detection continues on this board");
    }
    return;
  }

  if (_failed_in_a_row >= _policy.give_up_after) {
    giveUp(channel, now_millis);
    return;
  }
  _attempt_at = now_millis;
  _restart_due = _power != NULL;   // after the moment it gets to come back by itself
  channel.alert("Detector unit lost: detection continues on this board");
}

void UnitSwitch::loop(cmdch::CommandChannel& channel, uint32_t now_millis) {
  if (_started && _state == UNIT_WAKING && now_millis - _now > 1000) {
    _since += now_millis - _now;   // this board stood still: that is not the unit's time
  }
  _now = now_millis;
  if (!_started) {
    _started = true;
    _since = now_millis;
    _attempt_at = now_millis;
    _expected = _memory != NULL && _memory->unitExpected();
    if (_power != NULL) {
      _power->enable(true);
    }
  }

  for (NodeEvent event = _node.loop(now_millis); event != NODE_NOTHING; event = _node.loop(now_millis)) {
    switch (event) {
      case NODE_CONNECTED: {
        bool woken = _state == UNIT_WAKING;
        _state = UNIT_CONNECTED;
        _since = now_millis;
        _restart_due = false;
        _quiet_since = now_millis;
        _rest_asked = false;
        _rest_refused = false;
        if (woken) {
          break;   // back from its sleep, for a command: nothing to tell
        }
        _connections++;
        if (!_expected) {
          _expected = true;
          if (_memory != NULL) {
            _memory->rememberUnit(true);   // from now on it is missed when it does not answer
          }
        }
        channel.alert("Detector unit connected (%s): detection runs on the unit", _node.unitVersion());
        break;
      }
      case NODE_LOST:
        unitLost(channel, now_millis);
        break;
      case NODE_INCOMPATIBLE:
        if (_state == UNIT_PROGRAMMING) {
          break;
        }
        if (_state == UNIT_WAKING) {   // what came back is not the unit that went to sleep
          wakeFailed(channel, now_millis);
        }
        // a board that carries the unit's program writes it into the unit
        if (!startProgramming(now_millis, true)) {
          tellIncompatible(channel, now_millis);
        }
        break;
      case NODE_REPORT:
        if (unitReportAbnormal(_node.unitReport())) {
          char report[100];
          describeUnitReport(_node.unitReport(), report, sizeof(report));
          channel.alert("Detector unit reports: %s", report);
        }
        break;
      case NODE_REST_READY:
        if (_state == UNIT_CONNECTED && _rest_asked && _power != NULL) {
          fallAsleep(now_millis);
        }
        break;
      case NODE_NOTHING:
        break;
    }
  }

  if (_state == UNIT_PROGRAMMING) {
    programLoop(channel, now_millis);
    return;
  }
  if (_state == UNIT_CONNECTED) {
    restLoop(now_millis);
    return;
  }
  if (_state == UNIT_ASLEEP) {
    if (_held_count > 0 && now_millis - _since >= UNIT_RESET_MILLIS) {
      _power->enable(true);
      _node.wake(now_millis);
      _state = UNIT_WAKING;
      _since = now_millis;
    }
    return;
  }
  if (_state == UNIT_WAKING) {
    if (now_millis - _since >= UNIT_WAKE_MILLIS) {
      wakeFailed(channel, now_millis);
    }
    return;
  }
  if (_state != UNIT_AWAITED && _state != UNIT_LOST) {
    return;
  }
  // a unit is waited for
  if (_in_reset) {
    if (now_millis - _reset_at >= UNIT_RESET_MILLIS) {
      _in_reset = false;
      _power->enable(true);
      _attempt_at = now_millis;
    }
    return;
  }
  if (_restart_due && now_millis - _since >= UNIT_GRACE_MILLIS) {
    restartUnit(now_millis);   // it did not come back by itself
    return;
  }
  uint32_t search_millis = !_expected && _policy.first_search_millis > 0 ? _policy.first_search_millis
                                                                         : _policy.search_millis;
  if (_policy.search_millis > 0 && now_millis - _attempt_at >= search_millis) {
    // nothing answers on the link: a unit without a program answers as a bootloader
    if (_state == UNIT_AWAITED && startProgramming(now_millis, false)) {
      return;
    }
    if (_expected) {
      attemptFailed(channel, now_millis);
    } else {
      endTheSearch(UNIT_ABSENT, now_millis);   // this board has no unit: nothing more to look for
    }
  }
}

void UnitSwitch::describe(char* dest, size_t dest_size) const {
  char since[24];
  det::formatDuration((_now - _since) / 1000, since, sizeof(since));
  switch (_state) {
    case UNIT_AWAITED:
      snprintf(dest, dest_size, "%s", _expected ? "unit: not answering yet" : "unit: none");
      break;
    case UNIT_ABSENT:
      snprintf(dest, dest_size, "unit: none");
      break;
    case UNIT_CONNECTED:
      snprintf(dest, dest_size, "unit: %s, connected %s", _node.unitVersion(), since);
      break;
    case UNIT_LOST:
      if (_node.holdingOff()) {
        char left[24];
        uint32_t waited = _now - _since;
        det::formatDuration(waited < _hold_millis ? (_hold_millis - waited) / 1000 : 0, left, sizeof(left));
        snprintf(dest, dest_size, "unit: lost %s ago, losses: %u, tried again in %s", since, (unsigned)_losses,
                 left);
      } else {
        snprintf(dest, dest_size, "unit: lost %s ago, losses: %u", since, (unsigned)_losses);
      }
      break;
    case UNIT_ASLEEP:
      snprintf(dest, dest_size, "unit: %s, asleep %s (detection is off)", _node.unitVersion(), since);
      break;
    case UNIT_WAKING:
      snprintf(dest, dest_size, "unit: %s, waking up", _node.unitVersion());
      break;
    case UNIT_PROGRAMMING:
      snprintf(dest, dest_size, "unit: its program is being written, try %u of %u, %u%%",
               (unsigned)_program_tries, (unsigned)PROGRAM_TRIES, (unsigned)_programmer->percent());
      break;
    case UNIT_GIVEN_UP:
      if (_program_failed) {
        snprintf(dest, dest_size, "unit: writing its program FAILED (%s)", _programmer->failure());
      } else if (_connections > 0) {
        snprintf(dest, dest_size, "unit: OFF after %u failures in a row", (unsigned)_failed_in_a_row);
      } else {
        snprintf(dest, dest_size, "unit: does NOT answer");
      }
      break;
    case UNIT_INCOMPATIBLE:
      if (_node.unitHasOtherProgram()) {
        snprintf(dest, dest_size, "unit: NOT used, another program (%s)", _node.unitVersion());
      } else {
        snprintf(dest, dest_size, "unit: NOT used, link version %u (here %u)",
                 (unsigned)_node.unitLinkVersion(), (unsigned)LINK_VERSION);
      }
      break;
  }
}

/* ---------------------------------------- the unit ---------------------------------------- */

UnitNode::UnitNode(Port& port, uint8_t* queue, size_t queue_size, const char* own_version)
    : _session(port, queue, queue_size, own_version), _sink(_session), _line(_session), _radio(NULL),
      _channel(NULL), _files(NULL), _events(NULL),
      _context(NULL), _ready(false), _modules(NULL), _module_count(0), _work_told(false), _work(0),
      _report_set(false), _alerts_at_ready(0), _resting(false), _rest_told(false), _state_reported(false),
      _state_work(0), _state_alerts(0), _state_at(0) {
  _report.reset_reason = UNIT_RESET_UNKNOWN;
  _report.faults = 0;
  _report.psram_kb = 0;
}

void UnitNode::attachModules(cmdch::Module* const* modules, int count) {
  _modules = modules;
  _module_count = count < 0 ? 0 : count > MAX_SWITCHED_MODULES ? MAX_SWITCHED_MODULES : count;
  for (int i = 0; i < _module_count; i++) {
    _modules[i]->pause();   // nothing works without a Heltec: it has the settings
  }
}

uint8_t UnitNode::workBits() const {
  uint8_t bits = 0;
  for (int i = 0; i < _module_count; i++) {
    if (_modules[i]->wantsToWork()) {
      bits |= (uint8_t)(1 << i);
    }
  }
  return bits;
}

// Tells the Heltec who works here (it goes on from there when this unit is lost) and how
// many alerts there have been (for its 'status').
void UnitNode::reportState(uint32_t now_millis) {
  uint8_t work = workBits();
  uint32_t alerts = _channel != NULL ? _channel->alertCount() - _alerts_at_ready : 0;
  if (_state_reported && work == _state_work && alerts == _state_alerts &&
      now_millis - _state_at < UNIT_STATE_MILLIS) {
    return;
  }
  uint8_t state[UNIT_STATE_SIZE];
  state[0] = work;
  state[1] = (uint8_t)(alerts & 0xFF);
  state[2] = (uint8_t)((alerts >> 8) & 0xFF);
  state[3] = (uint8_t)((alerts >> 16) & 0xFF);
  state[4] = (uint8_t)(alerts >> 24);
  _session.send(MSG_UNIT_STATE, state, sizeof(state));
  _state_reported = true;
  _state_work = work;
  _state_alerts = alerts;
  _state_at = now_millis;
}

void UnitNode::LinkSink::deliver(const char* text, bool is_alert) {
  uint8_t message[1 + cmdch::MAX_MESSAGE_LEN];
  size_t len = strlen(text);
  if (len > cmdch::MAX_MESSAGE_LEN) {
    len = cmdch::MAX_MESSAGE_LEN;
  }
  if (len == 0) {
    return;
  }
  message[0] = is_alert ? TEXT_FLAG_ALERT : 0;
  memcpy(&message[1], text, len);
  if (!_session.send(MSG_TEXT, message, 1 + len)) {
    dropped++;   // no session, or the host does not take them as fast as they come
  }
}

NodeEvent UnitNode::loop(uint32_t now_millis) {
  while (true) {
    switch (_session.poll(now_millis)) {
      case SESSION_NOTHING:
        if (_context != NULL) {
          _context->tick(now_millis);
        }
        if (_events != NULL) {
          _events->tick(now_millis);   // also between sessions: what waits is dated from here
        }
        if (!_session.connected()) {
          return NODE_NOTHING;
        }
        if (!_ready) {
          if (_files != NULL && !_files->synced()) {
            return NODE_NOTHING;   // the files are still on their way
          }
          if (_module_count > 0 && !_work_told) {
            return NODE_NOTHING;   // ... or the word on who is to work
          }
          _ready = true;
          for (int i = 0; i < _module_count; i++) {
            _modules[i]->resume((_work & (1 << i)) != 0);   // reads its settings from the files
          }
          _alerts_at_ready = _channel != NULL ? _channel->alertCount() : 0;
          _state_reported = false;
          if (_report_set) {
            uint8_t report[UNIT_REPORT_SIZE];
            report[0] = _report.reset_reason;
            report[1] = _report.faults;
            report[2] = (uint8_t)(_report.psram_kb & 0xFF);
            report[3] = (uint8_t)(_report.psram_kb >> 8);
            _session.send(MSG_UNIT_REPORT, report, sizeof(report));
          }
          return NODE_CONNECTED;
        }
        if (_files != NULL) {
          _files->pump(_session);
          if (_files->takeHostFailure()) {
            _sink.deliver("Storage error on the main board: the last change was NOT saved", true);
          }
        }
        if (_events != NULL) {
          _events->pump(_session);
        }
        if (_resting && !_rest_told && (_files == NULL || _files->allSent()) &&
            (_events == NULL || _events->allSent())) {
          uint8_t nothing = 0;
          _rest_told = _session.send(MSG_REST_READY, &nothing, 1);   // behind the last piece of the files
        }
        if (_channel != NULL) {
          _channel->loop(now_millis);
        }
        if (_events != NULL) {
          _events->pump(_session);   // what the guard just logged goes out now
        }
        if (_radio != NULL) {
          _radio->pump(now_millis);   // after the modules: what they just asked of it goes out now
        }
        reportState(now_millis);
        return NODE_NOTHING;
      case SESSION_CONNECTED:
        if (_channel != NULL) {
          _channel->setMaxMessageLen(_session.maxMessageLen());
        }
        if (_files != NULL) {
          _files->reset();
        }
        if (_context != NULL) {
          _context->clear();
        }
        if (_events != NULL) {
          _events->sessionChanged();
        }
        if (_radio != NULL) {
          _radio->sessionBegan();
        }
        _ready = false;
        _work_told = false;
        _work = 0;
        _resting = false;
        break;   // told to the owner once the files are here
      case SESSION_LOST: {
        bool was_ready = _ready;
        _ready = false;
        if (was_ready) {
          for (int i = 0; i < _module_count; i++) {
            _modules[i]->pause();   // (what they still write goes nowhere: the Heltec is gone)
          }
        }
        if (_files != NULL) {
          _files->reset();
        }
        if (_context != NULL) {
          _context->clear();
        }
        if (_events != NULL) {
          _events->sessionChanged();   // (after the pause above: what it logged waits for the next session)
        }
        if (_radio != NULL) {
          _radio->sessionEnded();   // the Heltec's radio is out of reach
        }
        if (was_ready) {
          return NODE_LOST;
        }
        break;
      }
      case SESSION_INCOMPATIBLE:
        break;
      case SESSION_MESSAGE: {
        const Frame& frame = _session.message();
        if (_context != NULL && _context->take(frame, now_millis)) {
          break;
        }
        if (_files != NULL && _files->handle(frame)) {
          break;
        }
        if (_events != NULL && _events->handle(frame)) {
          break;
        }
        if (_radio != NULL && _radio->handle(frame)) {
          break;
        }
        if (frame.type == MSG_MODULES) {
          if (frame.len >= 2) {
            _work = frame.payload[1];
            _work_told = true;
          }
          break;
        }
        if (frame.type == MSG_REST) {
          // The power is about to be cut: the modules stop and store what they have, as they
          // do when the work moves. (Nobody was at work: the Heltec asks only then.)
          if (_ready && !_resting) {
            _resting = true;
            _rest_told = false;
            for (int i = 0; i < _module_count; i++) {
              _modules[i]->pause();
            }
          }
          break;
        }
        if (frame.type == MSG_COMMAND && frame.len > 0 && _channel != NULL) {
          if (_resting) {   // the Heltec changed its mind: back to work for this command
            _resting = false;
            for (int i = 0; i < _module_count; i++) {
              _modules[i]->resume(false);
            }
          }
          _channel->submit((const char*)frame.payload, frame.len);   // carried out once the unit is ready
        }
        break;
      }
    }
  }
}

}  // namespace unitlink
