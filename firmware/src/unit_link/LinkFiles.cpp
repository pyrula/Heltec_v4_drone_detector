#include "LinkFiles.h"

#include <string.h>

#include "../detector/TimeZone.h"

namespace unitlink {

static void putU16(uint8_t* dest, size_t value) {
  dest[0] = (uint8_t)(value & 0xFF);
  dest[1] = (uint8_t)((value >> 8) & 0xFF);
}

static size_t getU16(const uint8_t* src) {
  return (size_t)src[0] | ((size_t)src[1] << 8);
}

static void putU32(uint8_t* dest, uint32_t value) {
  dest[0] = (uint8_t)(value & 0xFF);
  dest[1] = (uint8_t)((value >> 8) & 0xFF);
  dest[2] = (uint8_t)((value >> 16) & 0xFF);
  dest[3] = (uint8_t)((value >> 24) & 0xFF);
}

static uint32_t getU32(const uint8_t* src) {
  return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

// One piece of a file as a message. Returns its length.
static size_t buildPiece(uint8_t file, const uint8_t* data, size_t total, size_t at, uint8_t* message) {
  size_t piece = total - at;
  if (piece > FILE_CHUNK_SIZE) {
    piece = FILE_CHUNK_SIZE;
  }
  message[0] = file;
  putU16(&message[1], total);
  putU16(&message[3], at);
  if (piece > 0) {
    memcpy(&message[FILE_DATA_HEADER_SIZE], &data[at], piece);
  }
  return FILE_DATA_HEADER_SIZE + piece;
}

/* ------------------------------------ the Heltec's side ------------------------------------ */

MirrorHost::MirrorHost(det::BlobFiles& files, const MirroredFile* list, int count, uint8_t* scratch,
                       size_t scratch_size)
    : _files(files), _list(list), _count(count > MAX_MIRRORED_FILES ? MAX_MIRRORED_FILES : count), _scratch(scratch),
      _scratch_size(scratch_size), _active(false), _done(false), _send_file(0), _send_loaded(false), _send_len(0),
      _send_at(0), _send_empty_told(false), _in_file(-1), _in_total(0), _in_received(0), _now(0),
      _held_stored_at(0), _held_clock_started(false), _writes_failed(0), _files_stored(0) {
  memset(_result_pending, 0, sizeof(_result_pending));
  memset(_held, 0, sizeof(_held));
}

void MirrorHost::setDeferredMemory(uint8_t* memory, size_t size) {
  size_t used = 0;
  for (int i = 0; i < _count; i++) {
    _held[i].data = NULL;
    _held[i].len = 0;
    _held[i].dirty = false;
    if (!_list[i].deferred || memory == NULL || used + _list[i].capacity > size) {
      continue;
    }
    _held[i].data = &memory[used];
    used += _list[i].capacity;
  }
}

bool MirrorHost::holding() const {
  for (int i = 0; i < _count; i++) {
    if (_held[i].dirty) {
      return true;
    }
  }
  return false;
}

bool MirrorHost::storeHeld() {
  bool ok = true;
  for (int i = 0; i < _count; i++) {
    Held& held = _held[i];
    if (!held.dirty) {
      continue;
    }
    held.dirty = false;
    if (_files.write(_list[i].path, held.data, held.len)) {
      _files_stored++;
    } else {
      _writes_failed++;
      ok = false;
    }
  }
  _held_stored_at = _now;
  return ok;
}

void MirrorHost::tick(uint32_t now_millis) {
  _now = now_millis;
  if (!_held_clock_started) {
    _held_clock_started = true;
    _held_stored_at = now_millis;
  }
  if (now_millis - _held_stored_at >= DEFERRED_STORE_MILLIS) {
    if (holding()) {
      storeHeld();
    } else {
      _held_stored_at = now_millis;
    }
  }
}

void MirrorHost::begin() {
  storeHeld();   // (stored when the last session ended: the files are read from storage now)
  _held_clock_started = false;
  _active = true;
  _done = false;
  _send_file = 0;
  _send_loaded = false;
  _in_file = -1;
  memset(_result_pending, 0, sizeof(_result_pending));
}

void MirrorHost::stop() {
  _active = false;
  _done = false;
  _in_file = -1;
  storeHeld();   // the modules of this board read them next
}

void MirrorHost::pump(HostSession& session) {
  if (!_active) {
    return;
  }
  uint8_t message[FILE_DATA_HEADER_SIZE + FILE_CHUNK_SIZE];

  // the files, one after the other, each in pieces
  while (!_done) {
    if (_send_file >= _count) {
      if (!session.send(MSG_FILES_DONE, NULL, 0)) {
        return;
      }
      _done = true;
      break;
    }
    if (!_send_loaded) {
      size_t capacity = _list[_send_file].capacity;
      _send_len = capacity <= _scratch_size ? _files.read(_list[_send_file].path, _scratch, capacity) : 0;
      _send_at = 0;
      _send_empty_told = false;
      _send_loaded = true;
    }
    if (_send_len == 0) {   // no such file (or an empty one): said with a piece of no length
      if (!_send_empty_told) {
        size_t len = buildPiece((uint8_t)_send_file, _scratch, 0, 0, message);
        if (!session.send(MSG_FILE_DATA, message, len)) {
          return;
        }
      }
    } else {
      while (_send_at < _send_len) {
        size_t len = buildPiece((uint8_t)_send_file, _scratch, _send_len, _send_at, message);
        if (!session.send(MSG_FILE_DATA, message, len)) {
          return;   // the queue is full: on with it at the next pass
        }
        _send_at += len - FILE_DATA_HEADER_SIZE;
      }
    }
    _send_file++;
    _send_loaded = false;
  }

  // answers to what the unit wrote
  for (int file = 0; file < _count; file++) {
    if (_result_pending[file] != 0) {
      uint8_t result[2] = { (uint8_t)file, (uint8_t)(_result_pending[file] == 1 ? 1 : 0) };
      if (!session.send(MSG_FILE_RESULT, result, sizeof(result))) {
        return;
      }
      _result_pending[file] = 0;
    }
  }
}

bool MirrorHost::handle(const Frame& frame) {
  if (frame.type == MSG_FILE_REMOVE) {
    if (_active && _done && frame.len >= 1 && frame.payload[0] < _count) {
      _held[frame.payload[0]].dirty = false;
      _files.remove(_list[frame.payload[0]].path);
    }
    return true;
  }
  if (frame.type != MSG_FILE_DATA) {
    return false;
  }
  // (the unit writes only after it has all the files: until then the scratch area is in use
  // for sending them)
  if (!_active || !_done || frame.len < FILE_DATA_HEADER_SIZE) {
    return true;
  }
  int file = frame.payload[0];
  size_t total = getU16(&frame.payload[1]);
  size_t at = getU16(&frame.payload[3]);
  size_t piece = (size_t)frame.len - FILE_DATA_HEADER_SIZE;
  if (at == 0) {   // a file begins
    if (file >= _count || total > _list[file].capacity || total > _scratch_size) {
      _in_file = -1;
      return true;
    }
    _in_file = file;
    _in_total = total;
    _in_received = 0;
  }
  if (file != _in_file || at != _in_received || piece > _in_total - _in_received) {
    _in_file = -1;   // out of step: wait for the beginning of a file
    return true;
  }
  if (piece > 0) {
    memcpy(&_scratch[_in_received], &frame.payload[FILE_DATA_HEADER_SIZE], piece);
  }
  _in_received += piece;
  if (_in_received == _in_total) {   // the whole file is here: now it is stored
    Held& held = _held[file];
    if (held.data != NULL) {   // ... or held, to be stored later (see MirroredFile::deferred)
      memcpy(held.data, _scratch, _in_total);
      held.len = _in_total;
      held.dirty = true;
      _result_pending[file] = 1;
      _in_file = -1;
      return true;
    }
    bool stored = _files.write(_list[file].path, _scratch, _in_total);
    if (stored) {
      _files_stored++;
    } else {
      _writes_failed++;
    }
    _result_pending[file] = stored ? 1 : 2;
    _in_file = -1;
  }
  return true;
}

/* ------------------------------------- the unit's side ------------------------------------- */

MirrorUnit::MirrorUnit(const MirroredFile* list, int count, uint8_t* memory, size_t memory_size)
    : _list(list), _count(count > MAX_MIRRORED_FILES ? MAX_MIRRORED_FILES : count), _usable(memory != NULL),
      _synced(false), _in_file(-1), _in_total(0), _in_received(0), _host_failed(false) {
  size_t used = 0;
  for (int i = 0; i < _count; i++) {
    _slots[i].data = memory != NULL ? &memory[used] : NULL;
    used += list[i].capacity;
  }
  if (used > memory_size) {
    _usable = false;
  }
  reset();
}

void MirrorUnit::reset() {
  _synced = false;
  _in_file = -1;
  _host_failed = false;
  for (int i = 0; i < _count; i++) {
    _slots[i].len = 0;
    _slots[i].present = false;
    _slots[i].dirty = false;
    _slots[i].sent = 0;
    _slots[i].remove_pending = false;
  }
}

int MirrorUnit::find(const char* path) const {
  for (int i = 0; i < _count; i++) {
    if (strcmp(_list[i].path, path) == 0) {
      return i;
    }
  }
  return -1;
}

size_t MirrorUnit::read(const char* path, uint8_t* dest, size_t max_len) {
  int file = find(path);
  if (!_usable || file < 0 || !_slots[file].present) {
    return 0;
  }
  size_t len = _slots[file].len < max_len ? _slots[file].len : max_len;
  memcpy(dest, _slots[file].data, len);
  return len;
}

bool MirrorUnit::write(const char* path, const uint8_t* src, size_t len) {
  int file = find(path);
  if (!_usable || !_synced || file < 0 || len > _list[file].capacity) {
    return false;   // not a file the Heltec keeps for the unit, or no Heltec to keep it
  }
  Slot& slot = _slots[file];
  memcpy(slot.data, src, len);
  slot.len = len;
  slot.present = true;
  slot.remove_pending = false;
  slot.dirty = true;
  slot.sent = 0;   // (written again while it was being sent: from the beginning)
  return true;
}

bool MirrorUnit::remove(const char* path) {
  int file = find(path);
  if (!_usable || !_synced || file < 0 || !_slots[file].present) {
    return false;
  }
  Slot& slot = _slots[file];
  slot.present = false;
  slot.len = 0;
  slot.dirty = false;
  slot.remove_pending = true;
  return true;
}

void MirrorUnit::pump(UnitSession& session) {
  if (!_usable || !_synced) {
    return;
  }
  uint8_t message[FILE_DATA_HEADER_SIZE + FILE_CHUNK_SIZE];
  for (int file = 0; file < _count; file++) {
    Slot& slot = _slots[file];
    if (slot.remove_pending) {
      uint8_t which = (uint8_t)file;
      if (!session.send(MSG_FILE_REMOVE, &which, 1)) {
        return;
      }
      slot.remove_pending = false;
    }
    if (!slot.dirty) {
      continue;
    }
    do {
      size_t len = buildPiece((uint8_t)file, slot.data, slot.len, slot.sent, message);
      if (!session.send(MSG_FILE_DATA, message, len)) {
        return;   // the queue is full: on with it at the next pass, this file first
      }
      slot.sent += len - FILE_DATA_HEADER_SIZE;
    } while (slot.sent < slot.len);
    slot.dirty = false;
  }
}

bool MirrorUnit::allSent() const {
  for (int file = 0; file < _count; file++) {
    if (_slots[file].dirty || _slots[file].remove_pending) {
      return false;
    }
  }
  return true;
}

bool MirrorUnit::handle(const Frame& frame) {
  if (frame.type == MSG_FILES_DONE) {
    _synced = _usable;
    _in_file = -1;
    return true;
  }
  if (frame.type == MSG_FILE_RESULT) {
    if (frame.len >= 2 && frame.payload[1] != 1) {
      _host_failed = true;
    }
    return true;
  }
  if (frame.type != MSG_FILE_DATA) {
    return false;
  }
  if (!_usable || _synced || frame.len < FILE_DATA_HEADER_SIZE) {
    return true;   // files come from the Heltec only at the beginning of a session
  }
  int file = frame.payload[0];
  size_t total = getU16(&frame.payload[1]);
  size_t at = getU16(&frame.payload[3]);
  size_t piece = (size_t)frame.len - FILE_DATA_HEADER_SIZE;
  if (at == 0) {
    if (file >= _count || total > _list[file].capacity) {
      _in_file = -1;
      return true;
    }
    _in_file = file;
    _in_total = total;
    _in_received = 0;
    _slots[file].present = false;
    _slots[file].len = 0;
  }
  if (file != _in_file || at != _in_received || piece > _in_total - _in_received) {
    _in_file = -1;
    return true;
  }
  if (piece > 0) {
    memcpy(&_slots[file].data[_in_received], &frame.payload[FILE_DATA_HEADER_SIZE], piece);
  }
  _in_received += piece;
  if (_in_received == _in_total) {
    _slots[file].len = _in_total;
    _slots[file].present = _in_total > 0;
    _in_file = -1;
  }
  return true;
}

bool MirrorUnit::takeHostFailure() {
  bool failed = _host_failed;
  _host_failed = false;
  return failed;
}

/* ------------------------------------ position and time ------------------------------------ */

static const uint8_t CONTEXT_POSITION_VALID = 0x01;
static const uint8_t CONTEXT_TIME_KNOWN = 0x02;

void encodeContext(const det::Position& position, uint32_t epoch_seconds, uint8_t dest[CONTEXT_SIZE]) {
  dest[0] = (uint8_t)((position.valid ? CONTEXT_POSITION_VALID : 0) | (epoch_seconds != 0 ? CONTEXT_TIME_KNOWN : 0));
  putU32(&dest[1], (uint32_t)position.lat_e7);
  putU32(&dest[5], (uint32_t)position.lon_e7);
  putU32(&dest[9], epoch_seconds);
  det::encodeTimeZone(det::timeZone(), &dest[13]);
}

UnitContext::UnitContext() : _time_known(false), _epoch(0), _epoch_at(0), _now(0) {
  clear();
}

void UnitContext::clear() {
  _position.valid = false;
  _position.lat_e7 = 0;
  _position.lon_e7 = 0;
  _time_known = false;
  _epoch = 0;
}

bool UnitContext::take(const Frame& frame, uint32_t now_millis) {
  if (frame.type != MSG_CONTEXT) {
    return false;
  }
  if (frame.len < CONTEXT_SIZE_WITHOUT_ZONE) {
    return true;
  }
  uint8_t flags = frame.payload[0];
  _position.valid = (flags & CONTEXT_POSITION_VALID) != 0;
  _position.lat_e7 = (int32_t)getU32(&frame.payload[1]);
  _position.lon_e7 = (int32_t)getU32(&frame.payload[5]);
  _time_known = (flags & CONTEXT_TIME_KNOWN) != 0;
  _epoch = getU32(&frame.payload[9]);
  _epoch_at = now_millis;
  _now = now_millis;
  det::TimeZone zone;
  if (frame.len >= CONTEXT_SIZE && det::decodeTimeZone(&frame.payload[13], det::TIME_ZONE_BLOB_SIZE, zone)) {
    det::setTimeZone(zone);   // the times the modules here show are in it
  }
  return true;
}

// The Heltec's clock as it last said, plus the time since.
uint32_t UnitContext::epochSeconds() {
  if (!_time_known || _epoch == 0) {
    return 0;
  }
  return _epoch + (_now - _epoch_at) / 1000;
}

}  // namespace unitlink
