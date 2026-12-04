#pragma once

#include <stddef.h>
#include <stdint.h>

// A file kept in two copies, so that a restart in the middle of a save loses nothing.
//
// MeshCore saves its list of contacts by emptying the file and writing it anew, contact by
// contact; with 350 contacts that takes seconds. A restart in that time (power cut, firmware
// upload, reset button) leaves a file with the first part of the list only, and the rest of
// the contacts is gone. The channels file is written the same way.
//
// Here such a file has a twin. A save always goes to the copy that is NOT the current one, and
// a small state, kept outside the file system, says which copy is current. The state is
// changed twice per save: before the write ("this copy is being written") and after it
// ("this copy is the current one"). So the current copy is never touched: after a restart in
// the middle of a save the half-written copy is known to be half-written and the other one,
// with the list from before that save, is read.
//
// The content and the format of the files stay exactly MeshCore's. The first copy has
// MeshCore's own file name, so firmware without this code reads it as before (it may then be
// one save behind). When such firmware has written that file in the meantime, this is noticed
// by its size and checksum, and that file is taken as the current one.
//
// Not covered:
// - The state is lost with the chip's settings area (a full flash image). The file with
//   MeshCore's own name is then read, which may be one save behind.
// - A write that fails without MeshCore noticing (it does not check what closing the file
//   says) counts as complete, as it does without this code.
//
// No hardware dependencies: files and state are behind cmdch::TwinStorage.

namespace cmdch {

// CRC-32 as used by Ethernet and zip (polynomial 0xEDB88320). To checksum data in pieces,
// pass the previous result as 'previous'.
uint32_t fileChecksum(const uint8_t* data, size_t len, uint32_t previous = 0);

// What a TwinFile needs from the hardware. On the ESP32: SPIFFS, and the chip's settings
// area (NVS) for the state; a fake in the tests.
class TwinStorage {
public:
  virtual ~TwinStorage() { }
  virtual bool exists(const char* path) = 0;
  // Size of a file and fileChecksum() over all of it. False when it cannot be read.
  virtual bool measure(const char* path, uint32_t& size, uint32_t& checksum) = 0;
  // The state is one number. A write replaces it as a whole: after a restart at any moment
  // either the old or the new number is read. False from readState: there is none yet.
  virtual bool readState(const char* key, uint64_t& state) = 0;
  virtual bool writeState(const char* key, uint64_t state) = 0;
};

// What was found at the start.
enum TwinStart : uint8_t {
  TWIN_FIRST_USE,           // no state yet: MeshCore's own file is read, as other firmware left it
  TWIN_AS_LEFT,             // the copy that was current when the module stopped
  TWIN_SAVE_INTERRUPTED,    // the last save did not finish: the copy from before it is read
  TWIN_CHANGED_ELSEWHERE,   // other firmware has written MeshCore's own file since: that one is read
};

const uint32_t TWIN_MARK_MAX_SIZE = 0x7FFFF;   // largest file whose size fits the state (512 kB)

class TwinFile {
public:
  // 'path' is MeshCore's own name of the file, 'twin_path' the name of the second copy,
  // 'key' the name of the state. All three must stay valid.
  TwinFile(TwinStorage& storage, const char* path, const char* twin_path, const char* key);

  // The copy to read. The first call looks at the state and, when needed, at the files.
  const char* pathToRead();

  // The copy the next save has to go to; notes that it is being written. Then write the
  // file and call written().
  const char* pathToWrite();

  // The write that pathToWrite() announced is over. 'complete': everything was written.
  // An incomplete copy is never made the current one.
  void written(bool complete);

  TwinStart start();

  // An interrupted save is worth telling once. Remembers, across restarts, that it was told.
  void interruptionReported();

  int currentCopy();                               // 0: MeshCore's own file, 1: the twin
  uint32_t saves() const { return _saves; }        // completed since the start
  uint32_t failedSaves() const { return _failed; }
  // The state could not be written: saves go into the current copy itself, as without this code.
  bool unprotected() const { return _unprotected; }

private:
  static const int NO_COPY = -1;

  void decide();
  bool readStoredState();
  uint64_t encodeState(int current, int writing, bool reported) const;
  bool storeState(int current, int writing, bool reported);
  void measureFirstCopy();

  TwinStorage& _storage;
  const char* _paths[2];
  const char* _key;

  bool _decided;
  TwinStart _start;
  int _current;          // the copy that holds the latest complete content
  bool _current_exists;  // false: nothing stored yet, so nothing to protect
  int _damaged;          // a copy known to be half-written, or NO_COPY
  bool _reported;        // the interruption that left '_damaged' was told already

  // size and checksum of the first copy as this code last knew it: tells when other firmware wrote it
  bool _mark_known;
  uint32_t _mark_size;
  uint32_t _mark_checksum;

  bool _write_open;
  int _write_target;
  uint32_t _saves;
  uint32_t _failed;
  bool _unprotected;
};

}  // namespace cmdch
