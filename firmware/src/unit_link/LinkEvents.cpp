#include "LinkEvents.h"

#include <string.h>

namespace unitlink {

static void putU32(uint8_t* dest, uint32_t value) {
  dest[0] = (uint8_t)(value & 0xFF);
  dest[1] = (uint8_t)((value >> 8) & 0xFF);
  dest[2] = (uint8_t)((value >> 16) & 0xFF);
  dest[3] = (uint8_t)(value >> 24);
}

static uint32_t getU32(const uint8_t* src) {
  return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

/* ------------------------------------- the unit's end ------------------------------------- */

EventRelay::EventRelay(uint32_t run)
    : _first(0), _count(0), _next_number(1), _run(run), _now(0), _dropped(0) {
  memset(_events, 0, sizeof(_events));
  for (uint8_t log = 0; log < evlog::LOG_COUNT; log++) {
    _ports[log].attach(this, log);
  }
}

void EventRelay::record(uint8_t log, uint8_t kind, const char* text, uint32_t age_millis) {
  if (_count == EVENT_RELAY_CAPACITY) {
    _first = (_first + 1) % EVENT_RELAY_CAPACITY;   // the oldest gives way
    _count--;
    _dropped++;
  }
  Event& event = _events[(_first + _count) % EVENT_RELAY_CAPACITY];
  event.number = _next_number++;
  event.at_millis = _now - age_millis;
  event.log = log;
  event.kind = kind;
  event.sent = false;
  strncpy(event.text, text, sizeof(event.text) - 1);
  event.text[sizeof(event.text) - 1] = 0;
  _count++;
}

void EventRelay::pump(UnitSession& session) {
  if (!session.connected()) {
    return;
  }
  for (int i = 0; i < _count; i++) {
    Event& event = _events[(_first + i) % EVENT_RELAY_CAPACITY];
    if (event.sent) {
      continue;
    }
    uint8_t message[LOG_EVENT_HEADER_SIZE + evlog::EVENT_TEXT_MAX];
    size_t text_len = strlen(event.text);
    putU32(&message[0], _run);
    putU32(&message[4], event.number);
    putU32(&message[8], _now - event.at_millis);
    message[12] = event.log;
    message[13] = event.kind;
    memcpy(&message[LOG_EVENT_HEADER_SIZE], event.text, text_len);
    if (!session.send(MSG_LOG_EVENT, message, LOG_EVENT_HEADER_SIZE + text_len)) {
      return;   // the queue is full: on with it at the next pass
    }
    event.sent = true;
  }
}

bool EventRelay::handle(const Frame& frame) {
  if (frame.type != MSG_LOG_EVENT_HAVE) {
    return false;
  }
  if (frame.len < 8 || getU32(&frame.payload[0]) != _run) {
    return true;   // about the events of another start of this unit
  }
  uint32_t have = getU32(&frame.payload[4]);
  while (_count > 0 && (int32_t)(_events[_first].number - have) <= 0) {
    _first = (_first + 1) % EVENT_RELAY_CAPACITY;
    _count--;
  }
  return true;
}

void EventRelay::sessionChanged() {
  for (int i = 0; i < _count; i++) {
    _events[(_first + i) % EVENT_RELAY_CAPACITY].sent = false;
  }
}

bool EventRelay::allSent() const {
  for (int i = 0; i < _count; i++) {
    if (!_events[(_first + i) % EVENT_RELAY_CAPACITY].sent) {
      return false;
    }
  }
  return true;
}

/* ------------------------------------ the Heltec's end ------------------------------------ */

EventIntake::EventIntake() : _known(false), _run(0), _number(0), _answer_due(false) {
  for (int log = 0; log < evlog::LOG_COUNT; log++) {
    _logs[log] = NULL;
  }
}

void EventIntake::attach(uint8_t log, evlog::EventSink& sink) {
  if (log < evlog::LOG_COUNT) {
    _logs[log] = &sink;
  }
}

bool EventIntake::handle(const Frame& frame) {
  if (frame.type != MSG_LOG_EVENT) {
    return false;
  }
  if (frame.len < LOG_EVENT_HEADER_SIZE) {
    return true;
  }
  uint32_t run = getU32(&frame.payload[0]);
  uint32_t number = getU32(&frame.payload[4]);
  uint32_t age = getU32(&frame.payload[8]);
  uint8_t log = frame.payload[12];
  uint8_t kind = frame.payload[13];
  bool taken_before = _known && run == _run && (int32_t)(number - _number) <= 0;
  if (!taken_before) {
    char text[evlog::EVENT_TEXT_MAX + 1];
    size_t len = (size_t)frame.len - LOG_EVENT_HEADER_SIZE;
    if (len > evlog::EVENT_TEXT_MAX) {
      len = evlog::EVENT_TEXT_MAX;
    }
    memcpy(text, &frame.payload[LOG_EVENT_HEADER_SIZE], len);
    text[len] = 0;
    if (log < evlog::LOG_COUNT && _logs[log] != NULL) {
      _logs[log]->record(kind, text, age);
    }
    _known = true;
    _run = run;
    _number = number;
  }
  _answer_due = true;   // (again, for one taken before: the answer to it was lost)
  return true;
}

void EventIntake::pump(HostSession& session) {
  if (!_answer_due || !session.connected()) {
    return;
  }
  uint8_t answer[8];
  putU32(&answer[0], _run);
  putU32(&answer[4], _number);
  if (session.send(MSG_LOG_EVENT_HAVE, answer, sizeof(answer))) {
    _answer_due = false;
  }
}

}  // namespace unitlink
