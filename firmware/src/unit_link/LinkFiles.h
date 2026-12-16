#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../detector/SealedRecord.h"   // det::BlobFiles
#include "../detector/Tracker.h"        // det::PositionSource, det::TimeSource
#include "LinkSession.h"

// What the unit needs from the Heltec besides commands: the stored files of the modules, and
// where and when it is.
//
// Files. What has to last is kept on the Heltec only (the unit can be unplugged or replaced).
// When a session begins the Heltec sends the modules' files; the unit keeps a copy in memory
// and its modules work on that copy with the very code that reads and writes the files on
// the Heltec, so the data is the same byte for byte whichever board the detection runs on.
// A write on the unit changes the copy at once and travels to the Heltec, which stores the
// whole file when its last piece has arrived. The unit never asks and waits: nothing here
// blocks.
//
// Position and time are sent every few seconds; a lost issue is replaced by the next.
// No hardware dependencies.

namespace unitlink {

const uint8_t MSG_FILE_DATA = RELIABLE_FLAG | 0x30;    // either way: file (1), its length (2), offset (2), bytes
const uint8_t MSG_FILE_REMOVE = RELIABLE_FLAG | 0x31;  // unit -> host: file (1)
const uint8_t MSG_FILE_RESULT = RELIABLE_FLAG | 0x32;  // host -> unit: file (1), stored (1) or not (0)
const uint8_t MSG_FILES_DONE = RELIABLE_FLAG | 0x33;   // host -> unit: every file has been sent
const uint8_t MSG_CONTEXT = 0x40;                      // host -> unit, sent once: flags, position, time, time zone

const size_t FILE_DATA_HEADER_SIZE = 5;
const size_t FILE_CHUNK_SIZE = 480;
const int MAX_MIRRORED_FILES = 8;
const uint32_t CONTEXT_MILLIS = 5000;

// A file both sides know by its place in a list they share.
struct MirroredFile {
  const char* path;
  size_t capacity;   // the longest it gets
  // Written by the unit often (the counters, every few seconds): the Heltec keeps what came in
  // memory and stores it every DEFERRED_STORE_MILLIS and when the session ends (see MirrorHost).
  bool deferred;
};

const uint32_t DEFERRED_STORE_MILLIS = 300000;

/* ------------------------------------ the Heltec's side ------------------------------------ */

class MirrorHost {
public:
  // 'scratch' must hold the longest file of the list and stay valid.
  MirrorHost(det::BlobFiles& files, const MirroredFile* list, int count, uint8_t* scratch, size_t scratch_size);

  // Memory for the files marked 'deferred': their capacities together. Without it they are
  // stored at once, like the others.
  void setDeferredMemory(uint8_t* memory, size_t size);

  void begin();   // a session began: every file is to be sent
  void stop();    // the session ended: what is held of the deferred files is stored
  bool done() const { return _done; }   // all files were handed to the stream
  // Call on every pass while the session is on: stores the deferred files when it is time.
  void tick(uint32_t now_millis);
  bool storeHeld();   // stores what is held of the deferred files now; false: a write failed
  bool holding() const;   // something of the deferred files is not stored yet

  // Call on every pass while the session is on: sends as much as the queue takes.
  void pump(HostSession& session);

  // A message of the unit. True when it was about files.
  bool handle(const Frame& frame);

  uint32_t writesFailed() const { return _writes_failed; }
  uint32_t filesStored() const { return _files_stored; }

private:
  det::BlobFiles& _files;
  const MirroredFile* _list;
  int _count;
  uint8_t* _scratch;
  size_t _scratch_size;

  bool _active;
  bool _done;
  int _send_file;        // the file being sent
  bool _send_loaded;
  size_t _send_len;
  size_t _send_at;
  bool _send_empty_told;

  int _in_file;          // the file being received from the unit, -1: none
  size_t _in_total;
  size_t _in_received;
  uint8_t _result_pending[MAX_MIRRORED_FILES];   // 0: none, 1: stored, 2: not stored

  struct Held {
    uint8_t* data;   // NULL: the file is stored at once
    size_t len;
    bool dirty;      // came from the unit, not stored yet
  };
  Held _held[MAX_MIRRORED_FILES];
  uint32_t _now;
  uint32_t _held_stored_at;
  bool _held_clock_started;   // the time of this session is known (tick() came)

  uint32_t _writes_failed;
  uint32_t _files_stored;
};

/* ------------------------------------- the unit's side ------------------------------------- */

class MirrorUnit : public det::BlobFiles {
public:
  // 'memory' must hold the capacities of all files of the list together and stay valid.
  MirrorUnit(const MirroredFile* list, int count, uint8_t* memory, size_t memory_size);

  bool usable() const { return _usable; }
  void reset();                          // a session began or ended: nothing is known
  bool synced() const { return _synced; }   // the Heltec has sent every file

  void pump(UnitSession& session);       // sends what was written since
  bool allSent() const;                  // nothing written here is still waiting to be sent
  bool handle(const Frame& frame);       // a message of the host; true when it was about files
  bool takeHostFailure();                // the Heltec could not store a file: told once

  size_t read(const char* path, uint8_t* dest, size_t max_len) override;
  bool write(const char* path, const uint8_t* src, size_t len) override;
  bool remove(const char* path) override;

private:
  struct Slot {
    uint8_t* data;
    size_t len;
    bool present;
    bool dirty;            // written here, not yet all sent
    size_t sent;
    bool remove_pending;
  };

  int find(const char* path) const;

  const MirroredFile* _list;
  int _count;
  bool _usable;
  bool _synced;
  Slot _slots[MAX_MIRRORED_FILES];
  int _in_file;
  size_t _in_total;
  size_t _in_received;
  bool _host_failed;
};

// Where and when the unit is, as the Heltec last said.
class UnitContext : public det::PositionSource, public det::TimeSource {
public:
  UnitContext();

  void clear();                                       // nothing is known
  void tick(uint32_t now_millis) { _now = now_millis; }
  bool take(const Frame& frame, uint32_t now_millis);   // true when it was a context message

  det::Position ownPosition() override { return _position; }
  uint32_t epochSeconds() override;

private:
  det::Position _position;
  bool _time_known;
  uint32_t _epoch;
  uint32_t _epoch_at;
  uint32_t _now;
};

// The context message, built on the Heltec. 'dest' takes CONTEXT_SIZE bytes. The time zone is the one
// in use on the Heltec (det::timeZone()); the unit takes it into use (the counters show times in it).
const size_t CONTEXT_SIZE = 17;
const size_t CONTEXT_SIZE_WITHOUT_ZONE = 13;   // (version 0.10.0 and earlier)
void encodeContext(const det::Position& position, uint32_t epoch_seconds, uint8_t dest[CONTEXT_SIZE]);

}  // namespace unitlink
