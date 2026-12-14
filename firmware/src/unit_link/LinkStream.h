#pragma once

#include <stddef.h>
#include <stdint.h>

#include "LinkFrame.h"

// Messages over the serial line, on top of the frames of LinkFrame.h.
//
// Two kinds of messages:
//  - those that must arrive (a command, an answer, an alert, a part of a stored file): they
//    are queued, sent one at a time and sent again until the other side acknowledges them;
//    the other side takes each exactly once and in the order they were queued;
//  - those whose next issue replaces a lost one (position and time, what the radio counted
//    in the last moment, "still here"): sent once, no acknowledgement.
// Which kind a message is shows in its type (RELIABLE_FLAG). Order is kept among the
// messages that must arrive; one that is sent once goes out at once and may overtake them.
//
// A side that restarts begins numbering anew and would not be understood: noticing that and
// starting both ends afresh (reset()) is the business of the session above this class
// (LinkSession.h). Every frame says which session its sender is in; messages that must
// arrive and their acknowledgements are taken only from the session this side is in, so a
// late frame of an earlier session is not mistaken for one of the new.
// No hardware dependencies.

namespace unitlink {

// The serial line, as much of it as is needed here.
class Port {
public:
  virtual ~Port() { }
  virtual void write(const uint8_t* data, size_t len) = 0;   // what does not get out is lost
  virtual int read() = 0;                                    // the next byte received, -1: none now
};

const uint8_t TYPE_ACK = 0x01;            // its sequence number is the one acknowledged
const uint8_t TYPE_ALIVE = 0x02;          // nothing to say, still here
const uint8_t FIRST_MESSAGE_TYPE = 0x10;  // below: used by the stream itself
const uint8_t RELIABLE_FLAG = 0x80;       // types with this bit must arrive

const uint32_t RESEND_MILLIS = 150;       // no acknowledgement for this long: send again
const int RESEND_LIMIT = 20;              // ... and after this many times the stream is stalled (see setResendLimit())
// A main loop that stood still for longer than this (the Heltec while it rewrites its contact
// file: 5 to 7 s) was not listening in that time: see Stream::notePass().
const uint32_t OWN_PAUSE_MILLIS = 300;
const uint32_t ALIVE_MILLIS = 1000;       // with keep-alive on: a frame goes out at least this often
const int MAX_BYTES_PER_POLL = 2048;      // one poll() does not keep the main loop longer than this

class Stream {
public:
  // 'queue' holds the messages that wait for their acknowledgement; it must stay valid.
  Stream(Port& port, uint8_t* queue, size_t queue_size);

  // A new session: empties the queue and starts the numbering anew, on both counts.
  void reset(uint8_t session);
  uint8_t session() const { return _session; }

  // Sends a message. One that must arrive is queued: false when the queue is full or the
  // content is too long (nothing is queued then). Other messages go out at once.
  bool send(uint8_t type, const uint8_t* payload, size_t len);

  // Call on every pass of the main loop: sends, sends again, reads what arrived. True when
  // a message for the caller is in received(); call again, there may be more.
  bool poll(uint32_t now_millis);
  const Frame& received() const { return _decoder.frame(); }

  // Call first in every pass of the main loop, before heardSince() is asked. Returns how long
  // ago the pass before this one was (0 for the first). With 'forgive' a pause of this side
  // (longer than OWN_PAUSE_MILLIS) does not count as silence of the other side, nor as time
  // an acknowledgement is overdue: nobody was listening here.
  uint32_t notePass(uint32_t now_millis, bool forgive);

  // How often a message is sent again before the stream counts as stalled. A side that
  // has to sit out long pauses of the other raises it.
  void setResendLimit(int limit) { _resend_limit = limit; }

  void setKeepAlive(bool on) { _keep_alive = on; }
  void sendAlive(uint32_t now_millis);   // "still here", right now

  // Since the last reset(): has the other side sent anything that shows it is in this
  // session too (an acknowledgement, "still here", a message that must arrive)?
  bool heardInSession() const { return _heard_in_session; }

  int queued() const { return _queued_messages; }
  bool stalled() const { return _stalled; }   // the other side stopped acknowledging
  bool heardSince(uint32_t now_millis, uint32_t within_millis) const;   // any intact frame

  uint32_t framesDamaged() const { return _decoder.framesDamaged(); }
  uint32_t resends() const { return _resends; }

private:
  void transmit(uint8_t type, uint8_t sequence, const uint8_t* payload, size_t len, uint32_t now_millis);
  void pushHead(uint32_t now_millis);
  void dropHead();

  Port& _port;
  uint8_t _session;
  uint8_t* _queue;          // records: type, length (2 bytes), content; the first one is under way
  size_t _queue_size;
  size_t _queue_used;
  int _queued_messages;

  uint8_t _tx_sequence;     // of the message under way
  bool _head_sent;
  uint32_t _head_sent_at;
  int _head_resends;
  int _resend_limit;
  bool _stalled;
  uint32_t _resends;

  uint8_t _rx_expected;
  bool _rx_any;             // took at least one: a repetition of the one before is recognised

  bool _keep_alive;
  bool _ever_sent;
  uint32_t _last_sent_at;
  bool _ever_heard;
  uint32_t _last_heard_at;
  bool _heard_in_session;
  bool _passed;             // notePass() was called at least once
  uint32_t _last_pass_at;

  FrameDecoder _decoder;
  uint8_t _encoded[MAX_ENCODED_FRAME];
};

}  // namespace unitlink
