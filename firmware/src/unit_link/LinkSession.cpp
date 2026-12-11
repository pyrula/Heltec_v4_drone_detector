#include "LinkSession.h"

#include <string.h>

namespace unitlink {

// hello:  link version, longest message (2 bytes), version text
// answer: link version, accepted (1) or not (0), build of the unit's program, version text
//         (link version 1 had no build: the version text followed at once)
static const size_t HELLO_FIXED_SIZE = 3;
static const size_t ANSWER_HEAD_SIZE = 2;
static const size_t ANSWER_FIXED_SIZE = ANSWER_HEAD_SIZE + BUILD_ID_SIZE;

static void copyVersion(char dest[VERSION_TEXT_SIZE], const char* src) {
  memset(dest, 0, VERSION_TEXT_SIZE);
  if (src != NULL) {
    strncpy(dest, src, VERSION_TEXT_SIZE - 1);
  }
}

// The version text at the end of a message: printable characters only, cut to its place.
static void readVersion(char dest[VERSION_TEXT_SIZE], const uint8_t* src, size_t len) {
  memset(dest, 0, VERSION_TEXT_SIZE);
  size_t count = len < VERSION_TEXT_SIZE - 1 ? len : VERSION_TEXT_SIZE - 1;
  for (size_t i = 0; i < count; i++) {
    dest[i] = (src[i] >= 0x20 && src[i] <= 0x7E) ? (char)src[i] : '?';
  }
}

/* ---------------------------------------- the host ---------------------------------------- */

HostSession::HostSession(Port& port, uint8_t* queue, size_t queue_size, const char* own_version,
                         uint16_t max_message_len, uint8_t first_session)
    : _stream(port, queue, queue_size), _max_message_len(max_message_len),
      _next_session(first_session == 0 ? 1 : first_session), _started(false), _connected(false), _hello_at(0),
      _unit_link_version(0), _build_expected(false), _other_program(false), _incompatible_told(false),
      _holding(false), _hold_from(0), _hold_millis(0) {
  copyVersion(_own_version, own_version);
  memset(_unit_version, 0, sizeof(_unit_version));
  memset(_unit_build, 0, sizeof(_unit_build));
  memset(_expected_build, 0, sizeof(_expected_build));
}

void HostSession::expectBuild(const uint8_t* build) {
  _build_expected = build != NULL;
  if (build != NULL) {
    memcpy(_expected_build, build, BUILD_ID_SIZE);
  }
}

void HostSession::holdOff(uint32_t now_millis, uint32_t millis) {
  if (_connected) {
    return;
  }
  bool was_holding = _holding;
  _holding = millis > 0;
  _hold_from = now_millis;
  _hold_millis = millis;
  if (was_holding && !_holding && _started) {
    _incompatible_told = false;   // whoever answers now is looked at afresh
    beginSearch(now_millis);
  }
}

void HostSession::close(uint32_t now_millis) {
  if (!_connected) {
    return;
  }
  _connected = false;
  _stream.setKeepAlive(false);
  _stream.reset(_next_session);   // what is queued is dropped; what still arrives belongs to an old session
  _next_session = _next_session == 0xFF ? 1 : (uint8_t)(_next_session + 1);
  _holding = true;
  _hold_from = now_millis;
  _hold_millis = HOLD_FOREVER;
}

// Every search is for a new session: whatever is still on its way from an earlier one is
// told apart by its number.
void HostSession::beginSearch(uint32_t now_millis) {
  _connected = false;
  _stream.setKeepAlive(false);
  _stream.reset(_next_session);
  _next_session = _next_session == 0xFF ? 1 : (uint8_t)(_next_session + 1);
  sendHello(now_millis);
}

void HostSession::sendHello(uint32_t now_millis) {
  uint8_t hello[HELLO_FIXED_SIZE + VERSION_TEXT_SIZE];
  hello[0] = LINK_VERSION;
  hello[1] = (uint8_t)(_max_message_len & 0xFF);
  hello[2] = (uint8_t)(_max_message_len >> 8);
  size_t version_len = strlen(_own_version);
  memcpy(&hello[HELLO_FIXED_SIZE], _own_version, version_len);
  _stream.send(MSG_HELLO, hello, HELLO_FIXED_SIZE + version_len);
  _hello_at = now_millis;
}

bool HostSession::send(uint8_t type, const uint8_t* payload, size_t len) {
  if (!_connected || type < FIRST_USER_TYPE) {
    return false;
  }
  return _stream.send(type, payload, len);
}

SessionEvent HostSession::poll(uint32_t now_millis) {
  uint32_t own_pause = _stream.notePass(now_millis, true);
  if (!_started) {
    _started = true;
    beginSearch(now_millis);
  }
  if (_connected) {
    // (after a pause of this board longer than the unit waits, the unit has left)
    if (own_pause >= HOST_SILENCE_MILLIS || _stream.stalled() || !_stream.heardSince(now_millis, LOST_MILLIS)) {
      beginSearch(now_millis);
      return SESSION_LOST;
    }
  } else if (_holding) {
    if (_hold_millis != HOLD_FOREVER && now_millis - _hold_from >= _hold_millis) {
      _holding = false;
      beginSearch(now_millis);   // a new session: an answer to a call from before the wait is not taken
    }
  } else if (now_millis - _hello_at >= HELLO_MILLIS) {
    sendHello(now_millis);
  }

  while (_stream.poll(now_millis)) {
    const Frame& frame = _stream.received();
    if (frame.type == MSG_HELLO_ACK) {
      if (_connected || _holding || frame.len < ANSWER_HEAD_SIZE) {
        continue;
      }
      uint8_t link_version = frame.payload[0];
      bool accepted = frame.payload[1] == 1;
      size_t fixed = link_version >= 2 ? ANSWER_FIXED_SIZE : ANSWER_HEAD_SIZE;
      if (frame.len < fixed) {
        continue;
      }
      uint8_t build[BUILD_ID_SIZE];
      memset(build, 0, sizeof(build));
      if (link_version >= 2) {
        memcpy(build, &frame.payload[ANSWER_HEAD_SIZE], BUILD_ID_SIZE);
      }
      bool link_fits = accepted && link_version == LINK_VERSION;
      bool program_fits = !_build_expected || memcmp(build, _expected_build, BUILD_ID_SIZE) == 0;
      if (link_fits && program_fits) {
        if (frame.session != _stream.session()) {
          continue;   // the answer to a hello of an earlier search
        }
        readVersion(_unit_version, &frame.payload[fixed], frame.len - fixed);
        _unit_link_version = link_version;
        memcpy(_unit_build, build, sizeof(_unit_build));
        _other_program = false;
        _incompatible_told = false;
        _connected = true;
        // The numbering starts here. (A host that restarted may name a session the unit was
        // still in: a message of that old session can have slipped in during the search.)
        _stream.reset(_stream.session());
        _stream.setKeepAlive(true);
        _stream.sendAlive(now_millis);   // shows the unit that its answer arrived
        return SESSION_CONNECTED;
      }
      // a unit is there, but the two would not understand each other, or it runs another
      // program than this board carries for it: told once per unit
      char version[VERSION_TEXT_SIZE];
      readVersion(version, &frame.payload[fixed], frame.len - fixed);
      bool same_as_told = _incompatible_told && link_version == _unit_link_version &&
                          strcmp(version, _unit_version) == 0 &&
                          memcmp(build, _unit_build, BUILD_ID_SIZE) == 0;
      if (!same_as_told) {
        memcpy(_unit_version, version, sizeof(_unit_version));
        _unit_link_version = link_version;
        memcpy(_unit_build, build, sizeof(_unit_build));
        _other_program = link_fits && !program_fits;
        _incompatible_told = true;
        return SESSION_INCOMPATIBLE;
      }
      continue;
    }
    if (!_connected || frame.type < FIRST_USER_TYPE || frame.session != _stream.session()) {
      continue;
    }
    return SESSION_MESSAGE;
  }
  return SESSION_NOTHING;
}

/* ---------------------------------------- the unit ---------------------------------------- */

UnitSession::UnitSession(Port& port, uint8_t* queue, size_t queue_size, const char* own_version)
    : _stream(port, queue, queue_size), _state(STATE_WAITING), _joined_at(0), _message_held(false),
      _max_message_len(0) {
  // what the unit has to say waits as long as the unit itself does
  _stream.setResendLimit((int)(HOST_SILENCE_MILLIS / RESEND_MILLIS));
  copyVersion(_own_version, own_version);
  memset(_own_build, 0, sizeof(_own_build));
  memset(_host_version, 0, sizeof(_host_version));
}

void UnitSession::setBuild(const uint8_t* build) {
  if (build != NULL) {
    memcpy(_own_build, build, BUILD_ID_SIZE);
  }
}

void UnitSession::sendAnswer(bool accepted) {
  uint8_t answer[ANSWER_FIXED_SIZE + VERSION_TEXT_SIZE];
  answer[0] = LINK_VERSION;
  answer[1] = accepted ? 1 : 0;
  memcpy(&answer[ANSWER_HEAD_SIZE], _own_build, BUILD_ID_SIZE);
  size_t version_len = strlen(_own_version);
  memcpy(&answer[ANSWER_FIXED_SIZE], _own_version, version_len);
  _stream.send(MSG_HELLO_ACK, answer, ANSWER_FIXED_SIZE + version_len);
}

void UnitSession::leave() {
  _state = STATE_WAITING;
  _message_held = false;
  _stream.setKeepAlive(false);
  _stream.reset(0);   // (the host never names a session 0)
}

bool UnitSession::send(uint8_t type, const uint8_t* payload, size_t len) {
  if (_state != STATE_CONNECTED || type < FIRST_USER_TYPE) {
    return false;
  }
  return _stream.send(type, payload, len);
}

SessionEvent UnitSession::poll(uint32_t now_millis) {
  uint32_t own_pause = _stream.notePass(now_millis, false);
  if (_state != STATE_WAITING && own_pause >= LOST_MILLIS) {
    // This board stood still for longer than the host waits: the host has given the session
    // up, and what it sent before that is not to be carried out now.
    bool was_connected = _state == STATE_CONNECTED;
    leave();
    if (was_connected) {
      return SESSION_LOST;
    }
  }
  if (_message_held) {   // the message that came in together with the beginning of the session
    _message_held = false;
    return SESSION_MESSAGE;
  }
  if (_state == STATE_CONNECTED && (_stream.stalled() || !_stream.heardSince(now_millis, HOST_SILENCE_MILLIS))) {
    leave();
    return SESSION_LOST;
  }
  if (_state == STATE_JOINING) {
    if (_stream.heardInSession()) {   // the host took the answer: the session is on
      _state = STATE_CONNECTED;
      return SESSION_CONNECTED;
    }
    if (now_millis - _joined_at >= LOST_MILLIS) {
      leave();   // the host never showed up in that session
    }
  }

  while (_stream.poll(now_millis)) {
    const Frame& frame = _stream.received();
    if (frame.type == MSG_HELLO) {
      if (frame.len < HELLO_FIXED_SIZE || frame.session == 0) {
        continue;
      }
      if (frame.payload[0] != LINK_VERSION) {
        sendAnswer(false);   // so that the host can say what is wrong
        continue;
      }
      if (_state == STATE_JOINING && frame.session == _stream.session()) {
        sendAnswer(true);    // the same hello again: the answer was lost
        continue;
      }
      // A new session. A hello in the middle of a session means the host started anew.
      bool was_connected = _state == STATE_CONNECTED;
      _max_message_len = (uint16_t)(frame.payload[1] | ((uint16_t)frame.payload[2] << 8));
      readVersion(_host_version, &frame.payload[HELLO_FIXED_SIZE], frame.len - HELLO_FIXED_SIZE);
      _stream.reset(frame.session);
      _stream.setKeepAlive(true);
      _state = STATE_JOINING;
      _joined_at = now_millis;
      sendAnswer(true);
      if (was_connected) {
        return SESSION_LOST;
      }
      continue;
    }
    bool for_user = frame.type >= FIRST_USER_TYPE && frame.session == _stream.session();
    if (_state == STATE_JOINING && _stream.heardInSession()) {
      // The host shows itself with a message of the user's: the beginning of the session is
      // told first, the message on the next call (it stays where it is until then).
      _state = STATE_CONNECTED;
      _message_held = for_user;
      return SESSION_CONNECTED;
    }
    if (_state != STATE_CONNECTED || !for_user) {
      continue;
    }
    return SESSION_MESSAGE;
  }
  if (_state == STATE_JOINING && _stream.heardInSession()) {
    _state = STATE_CONNECTED;
    return SESSION_CONNECTED;
  }
  return SESSION_NOTHING;
}

}  // namespace unitlink
