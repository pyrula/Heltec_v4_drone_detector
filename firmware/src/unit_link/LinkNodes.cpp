#include "LinkNodes.h"

#include <stdio.h>
#include <string.h>

namespace unitlink {

/* ---------------------------------------- the host ---------------------------------------- */

HostNode::HostNode(Port& port, uint8_t* queue, size_t queue_size, const char* own_version,
                   uint16_t max_message_len, uint8_t first_session, cmdch::Sink& sink)
    : _session(port, queue, queue_size, own_version, max_message_len, first_session), _sink(sink), _alerts(0),
      _session_alerts(0), _files(NULL), _position(NULL), _clock(NULL), _context_sent(false), _context_at(0),
      _modules(NULL),
      _module_count(0), _unit_work(0) {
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

NodeEvent HostNode::loop(uint32_t now_millis) {
  while (true) {
    switch (_session.poll(now_millis)) {
      case SESSION_NOTHING:
        if (_session.connected()) {
          if (_files != NULL) {
            _files->pump(_session);
          }
          if (!_context_sent || now_millis - _context_at >= CONTEXT_MILLIS) {
            sendContext(now_millis);
          }
        }
        return NODE_NOTHING;
      case SESSION_CONNECTED: {
        // The modules here stop and store what they have; only then are the files read and
        // sent. Who was at work goes first: it is in the unit's hands before the files are.
        uint8_t modules[2] = { (uint8_t)_module_count, 0 };
        for (int i = 0; i < _module_count; i++) {
          if (_modules[i]->wantsToWork()) {
            modules[1] |= (uint8_t)(1 << i);
          }
          _modules[i]->pause();
        }
        _unit_work = modules[1];
        _session.send(MSG_MODULES, modules, sizeof(modules));
        if (_files != NULL) {
          _files->begin();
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

bool RemoteCommands::handleCommand(const char* command, const char* args, cmdch::Reply& reply) {
  if (!_node.connected()) {
    return false;   // no unit: the module on this board answers
  }
  bool ours = false;
  for (int i = 0; i < _command_count; i++) {
    if (strcmp(command, _commands[i]) == 0) {
      ours = true;
    }
  }
  if (!ours) {
    return false;
  }
  if (!_node.sendCommand(command, args)) {
    reply.line("Detector unit is busy: send the command again.");
  }
  return true;   // the answer comes from the unit
}

/* ------------------------------------ the host's switch ------------------------------------ */

UnitSwitch::UnitSwitch(HostNode& node, const char* const* commands, int command_count)
    : RemoteCommands(node, commands, command_count), _state(UNIT_NEVER_SEEN), _now(0), _since(0), _connections(0),
      _losses(0), _failed_in_a_row(0), _hold_millis(0) {
}

// How long the Heltec keeps the work after this many failed sessions in a row.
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

void UnitSwitch::loop(cmdch::CommandChannel& channel, uint32_t now_millis) {
  _now = now_millis;
  for (NodeEvent event = _node.loop(now_millis); event != NODE_NOTHING; event = _node.loop(now_millis)) {
    switch (event) {
      case NODE_CONNECTED:
        _state = UNIT_CONNECTED;
        _since = now_millis;
        _connections++;
        channel.alert("Detector unit connected (%s): detection runs on the unit", _node.unitVersion());
        break;
      case NODE_LOST:
        if (now_millis - _since >= UNIT_STABLE_MILLIS) {
          _failed_in_a_row = 0;
        } else if (_failed_in_a_row < 0xFF) {
          _failed_in_a_row++;
        }
        _state = UNIT_LOST;
        _since = now_millis;
        _losses++;
        _hold_millis = holdAfter(_failed_in_a_row);
        if (_hold_millis > 0) {
          _node.holdOff(now_millis, _hold_millis);
          channel.alert("Detector unit lost again: detection continues on this board, the unit is tried again in %u s",
                        (unsigned)(_hold_millis / 1000));
        } else {
          channel.alert("Detector unit lost: detection continues on this board");
        }
        break;
      case NODE_INCOMPATIBLE:
        _state = UNIT_INCOMPATIBLE;
        _since = now_millis;
        channel.alert("Detector unit NOT used: its link version is %u, this board's is %u (unit firmware %s). "
                      "Update the older of the two.",
                      (unsigned)_node.unitLinkVersion(), (unsigned)LINK_VERSION, _node.unitVersion());
        break;
      case NODE_NOTHING:
        break;
    }
  }
}

void UnitSwitch::describe(char* dest, size_t dest_size) const {
  char since[24];
  det::formatDuration((_now - _since) / 1000, since, sizeof(since));
  switch (_state) {
    case UNIT_NEVER_SEEN:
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
    case UNIT_INCOMPATIBLE:
      snprintf(dest, dest_size, "unit: NOT used, link version %u (here %u)", (unsigned)_node.unitLinkVersion(),
               (unsigned)LINK_VERSION);
      break;
  }
}

/* ---------------------------------------- the unit ---------------------------------------- */

UnitNode::UnitNode(Port& port, uint8_t* queue, size_t queue_size, const char* own_version)
    : _session(port, queue, queue_size, own_version), _sink(_session), _channel(NULL), _files(NULL),
      _context(NULL), _ready(false), _modules(NULL), _module_count(0), _work_told(false), _work(0),
      _alerts_at_ready(0), _state_reported(false), _state_work(0), _state_alerts(0), _state_at(0) {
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
          return NODE_CONNECTED;
        }
        if (_files != NULL) {
          _files->pump(_session);
          if (_files->takeHostFailure()) {
            _sink.deliver("Storage error on the main board: the last change was NOT saved", true);
          }
        }
        if (_channel != NULL) {
          _channel->loop(now_millis);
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
        _ready = false;
        _work_told = false;
        _work = 0;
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
        if (frame.type == MSG_MODULES) {
          if (frame.len >= 2) {
            _work = frame.payload[1];
            _work_told = true;
          }
          break;
        }
        if (frame.type == MSG_COMMAND && frame.len > 0 && _channel != NULL) {
          _channel->submit((const char*)frame.payload, frame.len);   // carried out once the unit is ready
        }
        break;
      }
    }
  }
}

}  // namespace unitlink
