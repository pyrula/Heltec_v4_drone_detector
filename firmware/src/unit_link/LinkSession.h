#pragma once

#include <stddef.h>
#include <stdint.h>

#include "LinkStream.h"

// The session between the Heltec (the host) and the detector unit: finding each other,
// agreeing that both speak the same version of the link, noticing that the other side fell
// silent or started anew, and starting afresh then.
//
// The host calls: once a second, while it has no unit, it sends a hello that names a new
// session. A unit that hears it joins that session and answers. From then on both say
// "still here" at least once a second; three seconds of silence end the session. A hello
// that reaches a unit in the middle of a session means the host started anew: the unit
// ends its session and joins the new one.
//
// Messages of the user travel only within a session. What was queued when a session ended
// is dropped: the user gets SESSION_LOST and starts over after SESSION_CONNECTED.
// No hardware dependencies.

namespace unitlink {

const uint8_t LINK_VERSION = 2;          // raised when the two sides would no longer understand each other

// What tells one build of the unit's program from another: the first bytes of a digest of
// it. The unit says its own in its answer to the hello; a Heltec that carries the unit's
// program takes only a unit that runs exactly that one.
const size_t BUILD_ID_SIZE = 8;

const uint8_t MSG_HELLO = 0x10;          // host -> unit
const uint8_t MSG_HELLO_ACK = 0x11;      // unit -> host
const uint8_t FIRST_USER_TYPE = 0x20;    // the user's messages: this and above (with RELIABLE_FLAG: must arrive)

const uint32_t HELLO_MILLIS = 1000;      // a host without a unit calls this often
// Who waits how long. The Heltec's main loop stands still for 5 to 7 s whenever MeshCore
// rewrites its contact file; the unit's never does. So:
//  - the host takes a unit that is silent for LOST_MILLIS for lost, not counting the time the
//    host itself stood still;
//  - the unit sits out HOST_SILENCE_MILLIS of the host's silence and goes on working
//    meanwhile (a host that restarted calls with a new session at once: that is not waited
//    for);
//  - a side that stood still for longer than the other side waits knows that the session
//    is over and leaves it at once.
const uint32_t LOST_MILLIS = 3000;
const uint32_t HOST_SILENCE_MILLIS = 20000;

const size_t VERSION_TEXT_SIZE = 16;     // version of the other side's program, with its end mark
const uint32_t HOLD_FOREVER = 0xFFFFFFFFu;   // for HostSession::holdOff(): until it is called again

enum SessionEvent {
  SESSION_NOTHING = 0,
  SESSION_CONNECTED,      // a session began: messages can be sent
  SESSION_LOST,           // the session ended; whatever was queued is dropped
  SESSION_INCOMPATIBLE,   // (host only) a unit answered that speaks another version of the link, or
                          // runs another program than the one expected
  SESSION_MESSAGE,        // a message of the user is in message()
};

// The Heltec's side.
class HostSession {
public:
  // 'queue': for the messages that must arrive, see Stream. 'own_version': the module's
  // version. 'max_message_len': the longest text the command channel takes in one message,
  // which the unit has to know to pack its answers. 'first_session': where the numbering
  // of sessions starts (1...255); a random one keeps a restarted host from repeating itself.
  HostSession(Port& port, uint8_t* queue, size_t queue_size, const char* own_version, uint16_t max_message_len,
              uint8_t first_session = 1);

  // Call on every pass of the main loop, again while it does not return SESSION_NOTHING.
  SessionEvent poll(uint32_t now_millis);

  bool connected() const { return _connected; }
  bool send(uint8_t type, const uint8_t* payload, size_t len);   // false without a session, or queue full
  const Frame& message() const { return _stream.received(); }

  // Without a session: do not call for a unit, and take none, for this long from now. For a
  // unit that keeps coming and going, and (HOLD_FOREVER) for a board that has none. Zero ends
  // the wait.
  void holdOff(uint32_t now_millis, uint32_t millis);
  bool holdingOff() const { return _holding; }

  // Ends the session from this side, without SESSION_LOST, and calls for nobody (as after
  // holdOff(HOLD_FOREVER)) until holdOff(now, 0). For a unit whose power is cut on purpose.
  void close(uint32_t now_millis);

  // Take only a unit whose program is this build (BUILD_ID_SIZE bytes, copied); NULL: any.
  void expectBuild(const uint8_t* build);

  // The unit that answered last (after SESSION_CONNECTED or SESSION_INCOMPATIBLE).
  const char* unitVersion() const { return _unit_version; }
  uint8_t unitLinkVersion() const { return _unit_link_version; }
  // The build of its program (zeros from a unit that does not say) and, after
  // SESSION_INCOMPATIBLE, whether that was what kept it from being taken.
  const uint8_t* unitBuild() const { return _unit_build; }
  bool unitHasOtherProgram() const { return _other_program; }

  const Stream& stream() const { return _stream; }

private:
  void beginSearch(uint32_t now_millis);
  void sendHello(uint32_t now_millis);

  Stream _stream;
  char _own_version[VERSION_TEXT_SIZE];
  uint16_t _max_message_len;
  uint8_t _next_session;
  bool _started;
  bool _connected;
  uint32_t _hello_at;
  char _unit_version[VERSION_TEXT_SIZE];
  uint8_t _unit_link_version;
  uint8_t _unit_build[BUILD_ID_SIZE];
  bool _build_expected;
  uint8_t _expected_build[BUILD_ID_SIZE];
  bool _other_program;
  bool _incompatible_told;
  bool _holding;
  uint32_t _hold_from;
  uint32_t _hold_millis;
};

// The unit's side.
class UnitSession {
public:
  UnitSession(Port& port, uint8_t* queue, size_t queue_size, const char* own_version);

  // The build of this program (BUILD_ID_SIZE bytes, copied), told to every host that calls.
  void setBuild(const uint8_t* build);

  SessionEvent poll(uint32_t now_millis);

  bool connected() const { return _state == STATE_CONNECTED; }
  bool send(uint8_t type, const uint8_t* payload, size_t len);
  const Frame& message() const { return _stream.received(); }

  // The host of the current session.
  const char* hostVersion() const { return _host_version; }
  uint16_t maxMessageLen() const { return _max_message_len; }

  const Stream& stream() const { return _stream; }

private:
  enum State : uint8_t {
    STATE_WAITING = 0,   // no host heard
    STATE_JOINING,       // answered a hello; waiting for the host to show it took the answer
    STATE_CONNECTED,
  };

  void sendAnswer(bool accepted);
  void leave();

  Stream _stream;
  char _own_version[VERSION_TEXT_SIZE];
  uint8_t _own_build[BUILD_ID_SIZE];
  State _state;
  uint32_t _joined_at;
  bool _message_held;
  char _host_version[VERSION_TEXT_SIZE];
  uint16_t _max_message_len;
};

}  // namespace unitlink
