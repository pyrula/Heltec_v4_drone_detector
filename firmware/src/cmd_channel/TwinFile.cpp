#include "TwinFile.h"

namespace cmdch {

// The state, one 64-bit number:
//   bits  0-7   0xC5: this is a state of this format
//   bit   8     the current copy
//   bits  9-10  the copy being written: 0 none, 1 the first, 2 the twin
//   bit   11    size and checksum of the first copy are known
//   bits 12-30  size of the first copy
//   bit   31    the interrupted save was told already
//   bits 32-63  checksum of the first copy
static const uint64_t STATE_MAGIC = 0xC5;

uint32_t fileChecksum(const uint8_t* data, size_t len, uint32_t previous) {
  uint32_t crc = ~previous;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; bit++) {
      crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320UL : crc >> 1;
    }
  }
  return ~crc;
}

TwinFile::TwinFile(TwinStorage& storage, const char* path, const char* twin_path, const char* key)
    : _storage(storage), _key(key), _decided(false), _start(TWIN_FIRST_USE), _current(0), _current_exists(false),
      _damaged(NO_COPY), _reported(false), _mark_known(false), _mark_size(0), _mark_checksum(0), _write_open(false),
      _write_target(0), _saves(0), _failed(0), _unprotected(false) {
  _paths[0] = path;
  _paths[1] = twin_path;
}

bool TwinFile::readStoredState() {
  uint64_t state;
  if (!_storage.readState(_key, state) || (state & 0xFF) != STATE_MAGIC) {
    return false;
  }
  int current = (int)((state >> 8) & 1);
  int writing = (int)((state >> 9) & 3);
  if (writing == 3 || writing - 1 == current) {
    return false;   // never written by this code: the current copy is not the one being written
  }
  _current = current;
  _damaged = writing == 0 ? NO_COPY : writing - 1;
  _reported = ((state >> 31) & 1) != 0;
  // a first copy that was being written is not the file the mark was taken of
  _mark_known = ((state >> 11) & 1) != 0 && _damaged != 0;
  _mark_size = (uint32_t)((state >> 12) & TWIN_MARK_MAX_SIZE);
  _mark_checksum = (uint32_t)(state >> 32);
  return true;
}

uint64_t TwinFile::encodeState(int current, int writing, bool reported) const {
  uint64_t state = STATE_MAGIC;
  state |= (uint64_t)(current & 1) << 8;
  state |= (uint64_t)(writing == NO_COPY ? 0 : writing + 1) << 9;
  if (_mark_known && writing != 0) {
    state |= (uint64_t)1 << 11;
    state |= (uint64_t)(_mark_size & TWIN_MARK_MAX_SIZE) << 12;
    state |= (uint64_t)_mark_checksum << 32;
  }
  if (reported) {
    state |= (uint64_t)1 << 31;
  }
  return state;
}

bool TwinFile::storeState(int current, int writing, bool reported) {
  uint64_t state = encodeState(current, writing, reported);
  return _storage.writeState(_key, state) || _storage.writeState(_key, state);   // one more try
}

void TwinFile::measureFirstCopy() {
  uint32_t size;
  uint32_t checksum;
  _mark_known = _storage.measure(_paths[0], size, checksum) && size <= TWIN_MARK_MAX_SIZE;
  if (_mark_known) {
    _mark_size = size;
    _mark_checksum = checksum;
  }
}

void TwinFile::decide() {
  if (_decided) {
    return;
  }
  _decided = true;

  if (!readStoredState()) {
    // The first start of this code, or the state is gone. MeshCore's own file is the one
    // every firmware knows.
    _start = TWIN_FIRST_USE;
    _current = 0;
    _damaged = NO_COPY;
    _mark_known = false;
    _current_exists = _storage.exists(_paths[0]);
    if (!_current_exists && _storage.exists(_paths[1])) {
      _current = 1;
      _current_exists = true;
    }
    return;
  }
  _current_exists = true;

  if (_damaged != NO_COPY) {
    // A save did not finish. The copy it went to is half-written; the current one was not touched.
    _start = _reported ? TWIN_AS_LEFT : TWIN_SAVE_INTERRUPTED;
    return;
  }

  _start = TWIN_AS_LEFT;
  if (_current == 1) {
    // Firmware without this code reads and writes the first copy only. Did it, in the meantime?
    uint32_t size;
    uint32_t checksum;
    bool first_readable = _storage.measure(_paths[0], size, checksum);
    bool first_changed = first_readable && _mark_known && (size != _mark_size || checksum != _mark_checksum);
    bool twin_gone = first_readable && !_storage.exists(_paths[1]);
    if (first_changed || twin_gone) {
      _current = 0;
      _mark_known = false;
      _start = TWIN_CHANGED_ELSEWHERE;
    }
  }
}

const char* TwinFile::pathToRead() {
  decide();
  return _paths[_current];
}

TwinStart TwinFile::start() {
  decide();
  return _start;
}

int TwinFile::currentCopy() {
  decide();
  return _current;
}

const char* TwinFile::pathToWrite() {
  decide();
  if (_write_open) {
    _failed++;   // the write announced before never came to an end (the file could not be opened)
  }

  // Nothing stored yet: nothing to protect, and MeshCore's own file should exist first.
  int target = _current_exists ? 1 - _current : _current;
  if (target != _current) {
    if (target == 0) {
      _mark_known = false;   // the first copy is about to change
    }
    if (storeState(_current, target, false)) {
      _damaged = target;
      _reported = false;
      _unprotected = false;
    } else {
      // Without the state nobody could tell after a restart which copy is the later one.
      // Then the current copy is written itself, as firmware without this code does.
      _unprotected = true;
      target = _current;
    }
  }
  if (target == 0) {
    _mark_known = false;
  }
  _write_open = true;
  _write_target = target;
  return _paths[target];
}

void TwinFile::written(bool complete) {
  if (!_write_open) {
    return;
  }
  _write_open = false;
  if (!complete) {
    _failed++;   // a twin stays noted as half-written, and the next save goes to it again
    return;
  }
  if (_write_target == _current) {   // written in place
    _current_exists = true;
    _saves++;
    return;
  }

  if (_write_target == 0 || !_mark_known) {
    measureFirstCopy();
  }
  if (!storeState(_write_target, NO_COPY, false)) {
    // The new copy is complete, but that could not be noted: a restart now would read the
    // copy from before this save. The next save goes to the same copy and notes it again.
    _failed++;
    _unprotected = true;
    return;
  }
  _current = _write_target;
  _current_exists = true;
  _damaged = NO_COPY;
  _reported = false;
  _unprotected = false;
  _saves++;
}

void TwinFile::interruptionReported() {
  decide();
  if (_damaged == NO_COPY || _reported || _write_open) {
    return;
  }
  if (storeState(_current, _damaged, true)) {
    _reported = true;
  }
}

}  // namespace cmdch
