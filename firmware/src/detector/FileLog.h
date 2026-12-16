#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../cmd_channel/CommandChannel.h"
#include "EventLog.h"
#include "Tracker.h"   // det::TimeSource

// A log of events kept in flash ("det log", "guard log"): the beginning and the end of every
// detection or attack, and the rest of EventLog.h, so that it survives restarts and power cuts.
// The Heltec keeps one for each module, for the module of either board.
//
// Storage. Up to LOG_FILE_COUNT files of up to LOG_FILE_LIMIT bytes each, written by appending.
// When all of them are full the oldest file is removed: the oldest entries are lost (about an
// eighth of the log at a time) and the log goes on. When the log reaches LOG_FULL_PERCENT of
// its room the user is told once (LogCommands), and again after the next removal.
//
// An entry: a mark, its length, a running number, the date (seconds since 1970, 0 while the
// clock was not set), a number of the board's run, the time since that run began, the kind, the
// text and a checksum (CRC-32). Damaged bytes are skipped when the files are read.
//
// An entry from a time when the clock was not set gets its date when shown, from another entry
// of the same run that has one, or from the clock of this run. The running number of the board's
// run is chosen at random at each start.
//
// Writing. Entries are gathered in memory and appended a little after they came, and not more
// often than once in a while: every look-up of a file by name costs the Heltec's file system
// about 0.4 s. What was gathered is lost with a power cut within that time.
//
// No hardware dependencies: the file system is behind LogFiles.

namespace evlog {

const int LOG_FILE_COUNT = 8;
const size_t LOG_FILE_LIMIT = 65536;
const size_t LOG_LIMIT = LOG_FILE_COUNT * LOG_FILE_LIMIT;   // 512 kB, about 4000 entries
const int LOG_FULL_PERCENT = 95;     // the user is told
const int LOG_REARM_PERCENT = 90;    // ... and again once it went below this and up again

const size_t LOG_ENTRY_HEADER_SIZE = 17;
const size_t LOG_ENTRY_MIN_SIZE = LOG_ENTRY_HEADER_SIZE + 4;
const size_t LOG_ENTRY_MAX_SIZE = 255;
const size_t LOG_TEXT_MAX = LOG_ENTRY_MAX_SIZE - LOG_ENTRY_MIN_SIZE;
static_assert(LOG_TEXT_MAX == EVENT_TEXT_MAX, "an event's text fits one entry");

const uint32_t LOG_WRITE_DELAY_MILLIS = 2000;
const uint32_t LOG_WRITE_INTERVAL_MILLIS = 30000;

// Memory the Heltec gives the log (external RAM).
const int LOG_INDEX_CAPACITY = 8192;   // entries it knows of; the files hold no more than this
const int LOG_INDEX_CAPACITY_SMALL = 4096;   // for a log with long entries (drones: about 150 bytes each)
const size_t LOG_PENDING_SIZE = 4096;  // entries not written yet
const size_t LOG_CACHE_SIZE = 8192;    // a piece of a file, read to show entries

const int LOG_SHOW_DEFAULT = 5;
const int LOG_SHOW_MAX = 50;           // in one answer

// The few file operations needed. Implemented with SPIFFS on the Heltec and by a fake in the tests.
class LogFiles {
public:
  virtual ~LogFiles() { }
  // The size of each of the files, in one look at the file system; 0: no such file.
  virtual void sizes(const char* const* paths, int count, size_t* dest) = 0;
  // Bytes from 'offset' on; returns how many were read.
  virtual size_t read(const char* path, size_t offset, uint8_t* dest, size_t len) = 0;
  // Appends, creating the file when needed. False when not everything could be written.
  virtual bool append(const char* path, const uint8_t* src, size_t len) = 0;
  virtual bool remove(const char* path) = 0;
};

// What the log knows of each entry without reading it.
struct LogEntryInfo {
  uint32_t epoch;    // 0: the clock was not set
  uint32_t uptime;   // seconds since the board's run began
  uint16_t run;      // the number of that run
  uint16_t offset;   // in its file, or in the memory of entries not written yet
  uint8_t file;      // 0...LOG_FILE_COUNT-1
  uint8_t len;
  uint8_t kind;      // EventKind
  uint8_t pending;   // not written yet
};

// An entry as read back.
struct LogLine {
  uint32_t epoch;    // as stored or as found out (see the header); 0: not known
  uint32_t uptime;
  uint8_t kind;
  bool damaged;      // its bytes changed since they were written: no text
  char text[LOG_TEXT_MAX + 1];
};

// Encoding of one entry, for the log and the tests. Returns its length; 0 when 'dest' is too short.
size_t encodeLogEntry(uint32_t sequence, uint32_t epoch, uint16_t run, uint32_t uptime, uint8_t kind,
                      const char* text, uint8_t* dest, size_t dest_size);

class FileLog : public EventSink {
public:
  // 'paths': the names of its LOG_FILE_COUNT files. The memory must stay valid. 'run': the number
  // of this run of the board (random).
  FileLog(LogFiles& files, const char* const* paths, det::TimeSource& clock, LogEntryInfo* index, int index_capacity,
          uint8_t* pending, size_t pending_size, uint8_t* cache, size_t cache_size, uint16_t run);

  bool usable() const { return _usable; }

  // Reads what the files hold. Call once at the start.
  void begin(uint32_t now_millis);
  // Call on every pass of the main loop: keeps the time and writes what is due.
  void tick(uint32_t now_millis);
  void record(uint8_t kind, const char* text, uint32_t age_millis) override;
  // Writes what was gathered, now. False: a write failed (those entries are lost).
  bool flush();
  // Removes all of it.
  bool clear();

  int count() const { return _count; }
  size_t bytesUsed() const;
  // The entry of this rank, 0 = the newest. False: no such entry.
  bool readLine(int rank, LogLine& dest);
  // Its date, as stored or as found out; 0: not known. (Without reading the entry.)
  uint32_t dateOf(int rank) const;
  uint32_t uptimeOf(int rank) const;

  // The log has reached LOG_FULL_PERCENT of its room: true once, until it went below
  // LOG_REARM_PERCENT and up again.
  bool takeNearlyFull();

  uint32_t writeFailures() const { return _write_failures; }
  uint32_t damagedBytes() const { return _damaged_bytes; }
  uint32_t entriesDropped() const { return _entries_dropped; }   // with the oldest files, to make room

  static const char* const GUARD_PATHS[LOG_FILE_COUNT];      // "/glog0" ...
  static const char* const DETECTOR_PATHS[LOG_FILE_COUNT];   // "/dlog0" ...

private:
  const LogEntryInfo& at(int rank) const;
  LogEntryInfo& atPosition(int position) { return _index[position]; }
  void addInfo(const LogEntryInfo& info);
  void dropOldest();
  void dropNewest();
  void readFile(int file, bool first_entry_only, uint32_t& first_sequence);
  bool ensureRoom(size_t len);   // in the pending memory
  int newFile();                 // the file to write to next, making room if needed
  void checkFill();
  uint32_t uptimeNow() const;

  LogFiles& _files;
  const char* const* _paths;
  det::TimeSource& _clock;
  LogEntryInfo* _index;
  int _capacity;
  int _first;    // position of the oldest entry
  int _count;
  uint8_t* _pending;
  size_t _pending_size;
  size_t _pending_len;
  uint32_t _pending_since;
  uint8_t* _cache;
  size_t _cache_size;
  int _cache_file;     // -1: nothing in it
  size_t _cache_offset;
  size_t _cache_len;
  uint16_t _run;
  bool _usable;

  size_t _file_size[LOG_FILE_COUNT];
  int _order[LOG_FILE_COUNT];   // the files there are, oldest first
  int _file_count;
  uint32_t _next_sequence;

  uint32_t _now;
  uint32_t _wraps;     // of the millisecond counter
  bool _written_before;
  uint32_t _written_at;

  bool _nearly_full_armed;
  bool _nearly_full_due;
  uint32_t _write_failures;
  uint32_t _damaged_bytes;
  uint32_t _entries_dropped;
};

// The "det log" and "guard log" commands, answered by the Heltec whichever board the modules work
// on. Add it to the command channel before the unit's link (which would hand "det" and "guard"
// over) and before the modules.
//
//   <word> log            the newest entries, and how many there are
//   <word> log <n>        the newest n (at most LOG_SHOW_MAX); "all": as many as that
//   <word> log <day>      the entries of a day: 2026-12-16, 12-16, today, yesterday (in the zone of "time zone")
//   <word> log clear      removes all of it
class LogCommands : public cmdch::Module {
public:
  explicit LogCommands(det::TimeSource& clock);

  // 'word': the command word ("det"); 'title': the log's name in answers ("det log"); 'label':
  // in the alert about a full log ("Detect log"). The strings and the log must stay valid.
  bool addLog(const char* word, const char* title, const char* label, FileLog& log);

  const char* name() const override { return "logs"; }
  void help(cmdch::Reply&) override { }   // the modules list it with their own commands
  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override;
  void loop(cmdch::CommandChannel& channel, uint32_t now_millis) override;

private:
  struct Entry {
    const char* word;
    const char* title;
    const char* label;
    FileLog* log;
  };

  void showHeader(const Entry& entry, cmdch::Reply& reply);
  void showLine(FileLog& log, int rank, cmdch::Reply& reply);
  void answer(const Entry& entry, const char* value, cmdch::Reply& reply);

  det::TimeSource& _clock;
  Entry _logs[LOG_COUNT];
  int _count;
};

}  // namespace evlog
