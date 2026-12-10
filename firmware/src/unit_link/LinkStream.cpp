#include "LinkStream.h"

#include <string.h>

namespace unitlink {

static const size_t RECORD_HEADER_SIZE = 3;

Stream::Stream(Port& port, uint8_t* queue, size_t queue_size)
    : _port(port), _session(0), _queue(queue), _queue_size(queue_size), _queue_used(0), _queued_messages(0),
      _tx_sequence(0),
      _head_sent(false), _head_sent_at(0), _head_resends(0), _resend_limit(RESEND_LIMIT), _stalled(false),
      _resends(0), _rx_expected(0), _rx_any(false), _keep_alive(false), _ever_sent(false), _last_sent_at(0),
      _ever_heard(false), _last_heard_at(0), _heard_in_session(false), _passed(false), _last_pass_at(0) {
}

void Stream::reset(uint8_t session) {
  _session = session;
  _queue_used = 0;
  _queued_messages = 0;
  _tx_sequence = 0;
  _head_sent = false;
  _head_resends = 0;
  _stalled = false;
  _rx_expected = 0;
  _rx_any = false;
  _heard_in_session = false;
  _decoder.reset();
}

uint32_t Stream::notePass(uint32_t now_millis, bool forgive) {
  uint32_t gap = _passed ? now_millis - _last_pass_at : 0;
  if (forgive && gap > OWN_PAUSE_MILLIS) {
    // This side stood still: whatever the other side sent meanwhile is still waiting to be
    // read (or was lost in the port's buffer). The clocks of silence and of the
    // acknowledgement under way go on from here.
    _last_heard_at += gap;
    _head_sent_at += gap;
  }
  _passed = true;
  _last_pass_at = now_millis;
  return gap;
}

void Stream::sendAlive(uint32_t now_millis) {
  transmit(TYPE_ALIVE, 0, NULL, 0, now_millis);
}

bool Stream::heardSince(uint32_t now_millis, uint32_t within_millis) const {
  return _ever_heard && now_millis - _last_heard_at <= within_millis;
}

void Stream::transmit(uint8_t type, uint8_t sequence, const uint8_t* payload, size_t len, uint32_t now_millis) {
  size_t encoded = encodeFrame(type, sequence, _session, payload, len, _encoded, sizeof(_encoded));
  if (encoded == 0) {
    return;
  }
  _port.write(_encoded, encoded);
  _ever_sent = true;
  _last_sent_at = now_millis;
}

bool Stream::send(uint8_t type, const uint8_t* payload, size_t len) {
  if (len > MAX_PAYLOAD) {
    return false;
  }
  if ((type & RELIABLE_FLAG) == 0) {
    transmit(type, 0, payload, len, _last_sent_at);
    return true;
  }
  if (_queue == NULL || RECORD_HEADER_SIZE + len > _queue_size - _queue_used) {
    return false;
  }
  uint8_t* record = &_queue[_queue_used];
  record[0] = type;
  record[1] = (uint8_t)(len & 0xFF);
  record[2] = (uint8_t)(len >> 8);
  if (len > 0) {
    memcpy(&record[RECORD_HEADER_SIZE], payload, len);
  }
  _queue_used += RECORD_HEADER_SIZE + len;
  _queued_messages++;
  return true;
}

// Sends the message under way: for the first time, or again when its acknowledgement is overdue.
void Stream::pushHead(uint32_t now_millis) {
  if (_queued_messages == 0 || _stalled) {
    return;
  }
  if (_head_sent) {
    if (now_millis - _head_sent_at < RESEND_MILLIS) {
      return;
    }
    if (_head_resends >= _resend_limit) {
      _stalled = true;
      return;
    }
    _head_resends++;
    _resends++;
  }
  size_t len = (size_t)_queue[1] | ((size_t)_queue[2] << 8);
  transmit(_queue[0], _tx_sequence, &_queue[RECORD_HEADER_SIZE], len, now_millis);
  _head_sent = true;
  _head_sent_at = now_millis;
}

void Stream::dropHead() {
  size_t record = RECORD_HEADER_SIZE + ((size_t)_queue[1] | ((size_t)_queue[2] << 8));
  memmove(_queue, &_queue[record], _queue_used - record);
  _queue_used -= record;
  _queued_messages--;
  _tx_sequence++;
  _head_sent = false;
  _head_resends = 0;
}

bool Stream::poll(uint32_t now_millis) {
  pushHead(now_millis);
  if (_keep_alive && (!_ever_sent || now_millis - _last_sent_at >= ALIVE_MILLIS)) {
    transmit(TYPE_ALIVE, 0, NULL, 0, now_millis);
  }

  for (int taken = 0; taken < MAX_BYTES_PER_POLL; taken++) {
    int byte = _port.read();
    if (byte < 0) {
      break;
    }
    if (!_decoder.feed((uint8_t)byte)) {
      continue;
    }
    _ever_heard = true;
    _last_heard_at = now_millis;
    const Frame& frame = _decoder.frame();
    if (frame.session == _session && (frame.type < FIRST_MESSAGE_TYPE || (frame.type & RELIABLE_FLAG) != 0)) {
      _heard_in_session = true;
    }

    if (frame.type == TYPE_ACK) {
      if (frame.session == _session && _queued_messages > 0 && _head_sent && frame.sequence == _tx_sequence) {
        dropHead();
        pushHead(now_millis);   // the next one right away
      }
      continue;
    }
    if (frame.type < FIRST_MESSAGE_TYPE) {
      continue;   // "still here", or something of a later version of the stream
    }
    if ((frame.type & RELIABLE_FLAG) == 0) {
      return true;   // (whatever its session: the session itself is agreed with such messages)
    }
    if (frame.session != _session) {
      continue;      // of another session: not ours to take or to acknowledge
    }
    if (frame.sequence == _rx_expected) {
      transmit(TYPE_ACK, frame.sequence, NULL, 0, now_millis);
      _rx_expected++;
      _rx_any = true;
      return true;
    }
    if (_rx_any && frame.sequence == (uint8_t)(_rx_expected - 1)) {
      // the one taken last, sent again: its acknowledgement was lost
      transmit(TYPE_ACK, frame.sequence, NULL, 0, now_millis);
    }
    // anything else is not in step with this session: left unanswered, the sender stalls
    // and the session starts anew
  }
  return false;
}

}  // namespace unitlink
