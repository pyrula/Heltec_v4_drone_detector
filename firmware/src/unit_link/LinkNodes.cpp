#include "LinkNodes.h"

#include <string.h>

namespace unitlink {

/* ---------------------------------------- the host ---------------------------------------- */

HostNode::HostNode(Port& port, uint8_t* queue, size_t queue_size, const char* own_version,
                   uint16_t max_message_len, uint8_t first_session, cmdch::Sink& sink)
    : _session(port, queue, queue_size, own_version, max_message_len, first_session), _sink(sink), _alerts(0),
      _files(NULL), _position(NULL), _clock(NULL), _context_sent(false), _context_at(0) {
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
      case SESSION_CONNECTED:
        if (_files != NULL) {
          _files->begin();
        }
        _context_sent = false;
        return NODE_CONNECTED;
      case SESSION_LOST:
        if (_files != NULL) {
          _files->stop();
        }
        return NODE_LOST;
      case SESSION_INCOMPATIBLE:
        return NODE_INCOMPATIBLE;
      case SESSION_MESSAGE: {
        const Frame& frame = _session.message();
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
        bool is_alert = (frame.payload[0] & TEXT_FLAG_ALERT) != 0;
        if (is_alert) {
          _alerts++;
        }
        _sink.deliver(text, is_alert);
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

/* ---------------------------------------- the unit ---------------------------------------- */

UnitNode::UnitNode(Port& port, uint8_t* queue, size_t queue_size, const char* own_version)
    : _session(port, queue, queue_size, own_version), _sink(_session), _channel(NULL), _files(NULL),
      _context(NULL), _ready(false) {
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
          _ready = true;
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
        break;   // told to the owner once the files are here
      case SESSION_LOST: {
        bool was_ready = _ready;
        _ready = false;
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
        if (frame.type == MSG_COMMAND && frame.len > 0 && _channel != NULL) {
          _channel->submit((const char*)frame.payload, frame.len);   // carried out once the unit is ready
        }
        break;
      }
    }
  }
}

}  // namespace unitlink
