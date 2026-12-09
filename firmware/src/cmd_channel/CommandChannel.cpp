#include "CommandChannel.h"

#include <stdio.h>
#include <string.h>

namespace cmdch {

static bool isSpace(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Longest prefix of 'text' that fits in 'max_len' bytes without cutting a UTF-8 character.
static size_t utf8SafePrefix(const char* text, size_t len, size_t max_len) {
  if (len <= max_len) {
    return len;
  }
  size_t cut = max_len;
  while (cut > 0 && ((uint8_t)text[cut] & 0xC0) == 0x80) {   // 'cut' points into a character
    cut--;
  }
  return cut > 0 ? cut : max_len;   // malformed input: cut anyway rather than loop forever
}

/* ------------------------------------ Reply ------------------------------------ */

Reply::Reply(Sink& sink, size_t max_message_len, bool is_alert)
    : _sink(sink), _len(0), _message_count(0), _is_alert(is_alert) {
  _max_len = max_message_len;
  if (_max_len > MAX_MESSAGE_LEN) {
    _max_len = MAX_MESSAGE_LEN;
  }
  if (_max_len < 8) {
    _max_len = 8;
  }
  _buffer[0] = 0;
}

Reply::~Reply() {
  flush();
}

void Reply::sendChunk(const char* text, size_t len) {
  char chunk[MAX_MESSAGE_LEN + 1];
  memcpy(chunk, text, len);
  chunk[len] = 0;
  _sink.deliver(chunk, _is_alert);
  _message_count++;
}

void Reply::flush() {
  if (_len > 0) {
    sendChunk(_buffer, _len);
    _len = 0;
    _buffer[0] = 0;
  }
}

void Reply::line(const char* text) {
  size_t len = strlen(text);

  size_t needed = len + (_len > 0 ? 1 : 0);   // +1 for the '\n' separator
  if (_len + needed > _max_len) {
    flush();
  }

  while (len > _max_len) {   // a single line longer than one message
    size_t part = utf8SafePrefix(text, len, _max_len);
    sendChunk(text, part);
    text += part;
    len -= part;
  }
  if (len == 0) {
    return;
  }

  if (_len > 0) {
    _buffer[_len++] = '\n';
  }
  memcpy(&_buffer[_len], text, len);
  _len += len;
  _buffer[_len] = 0;
}

void Reply::vprintf(const char* format, va_list args) {
  char text[2 * MAX_MESSAGE_LEN + 1];
  vsnprintf(text, sizeof(text), format, args);
  line(text);
}

void Reply::printf(const char* format, ...) {
  va_list args;
  va_start(args, format);
  vprintf(format, args);
  va_end(args);
}

/* -------------------------------- CommandChannel -------------------------------- */

CommandChannel::CommandChannel(Sink& sink, size_t max_message_len)
    : _sink(sink), _max_message_len(max_message_len), _module_count(0), _pending_head(0),
      _pending_count(0), _dropped(false) {
  memset(_modules, 0, sizeof(_modules));
  memset(_pending, 0, sizeof(_pending));
}

bool CommandChannel::addModule(Module* module) {
  if (module == NULL || _module_count >= MAX_MODULES) {
    return false;
  }
  _modules[_module_count++] = module;
  return true;
}

uint32_t CommandChannel::alertCount() const {
  uint32_t total = 0;
  for (int i = 0; i < _module_count; i++) {
    total += _modules[i]->alertCount();
  }
  return total;
}

void CommandChannel::describeStates(char* text, size_t size) const {
  if (size == 0) {
    return;
  }
  text[0] = 0;
  size_t used = 0;
  for (int i = 0; i < _module_count; i++) {
    char state[32];
    if (!_modules[i]->describeState(state, sizeof(state))) {
      continue;
    }
    int written = snprintf(text + used, size - used, "%s%s", used > 0 ? ", " : "", state);
    if (written < 0 || (size_t)written >= size - used) {
      text[used] = 0;   // the state that does not fit is left out whole
      return;
    }
    used += (size_t)written;
  }
}

bool CommandChannel::submit(const char* text, size_t len) {
  if (_pending_count >= MAX_PENDING_COMMANDS) {
    _dropped = true;
    return false;
  }
  if (len > MAX_COMMAND_LEN) {
    len = utf8SafePrefix(text, len, MAX_COMMAND_LEN);
  }
  int slot = (_pending_head + _pending_count) % MAX_PENDING_COMMANDS;
  memcpy(_pending[slot], text, len);
  _pending[slot][len] = 0;
  _pending_count++;
  return true;
}

void CommandChannel::alert(const char* format, ...) {
  Reply reply(_sink, _max_message_len, true);
  va_list args;
  va_start(args, format);
  reply.vprintf(format, args);
  va_end(args);
}

void CommandChannel::loop(uint32_t now_millis) {
  if (_dropped) {
    _dropped = false;
    Reply reply(_sink, _max_message_len);
    reply.line("Busy: a command was dropped, send it again.");
  }

  // modules first, so a command handled below sees their state as of this pass
  for (int i = 0; i < _module_count; i++) {
    _modules[i]->loop(*this, now_millis);
  }

  if (_pending_count > 0) {   // one command per pass keeps the main loop responsive
    char line[MAX_COMMAND_LEN + 1];
    strcpy(line, _pending[_pending_head]);
    _pending_head = (_pending_head + 1) % MAX_PENDING_COMMANDS;
    _pending_count--;
    execute(line);
  }
}

void CommandChannel::execute(const char* line) {
  char text[MAX_COMMAND_LEN + 1];
  strncpy(text, line, MAX_COMMAND_LEN);
  text[MAX_COMMAND_LEN] = 0;

  // trim both ends
  char* command = text;
  while (isSpace(*command)) {
    command++;
  }
  size_t len = strlen(command);
  while (len > 0 && isSpace(command[len - 1])) {
    command[--len] = 0;
  }
  if (*command == '/' || *command == '!') {   // "/help" and "!help" are accepted too
    command++;
  }
  if (*command == 0) {
    return;
  }

  // split into the command word and its arguments
  char* args = command;
  while (*args && !isSpace(*args)) {
    if (*args >= 'A' && *args <= 'Z') {   // phone keyboards capitalise the first letter
      *args += 'a' - 'A';
    }
    args++;
  }
  if (*args) {
    *args++ = 0;
    while (isSpace(*args)) {
      args++;
    }
  }

  Reply reply(_sink, _max_message_len);

  if (strcmp(command, "help") == 0 || strcmp(command, "?") == 0) {
    reply.line("Commands:");
    reply.line("help - this list");
    for (int i = 0; i < _module_count; i++) {
      _modules[i]->help(reply);
    }
    return;
  }

  for (int i = 0; i < _module_count; i++) {
    if (_modules[i]->handleCommand(command, args, reply)) {
      return;
    }
  }

  reply.printf("Unknown command '%.24s'. Send 'help'.", command);
}

}  // namespace cmdch
