#include "FileLog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "SealedRecord.h"   // det::crc32()
#include "TimeText.h"
#include "TimeZone.h"

namespace evlog {

static const uint8_t ENTRY_MARK = 0xE7;

static void putU16(uint8_t* dest, uint32_t value) {
  dest[0] = (uint8_t)(value & 0xFF);
  dest[1] = (uint8_t)((value >> 8) & 0xFF);
}

static void putU32(uint8_t* dest, uint32_t value) {
  dest[0] = (uint8_t)(value & 0xFF);
  dest[1] = (uint8_t)((value >> 8) & 0xFF);
  dest[2] = (uint8_t)((value >> 16) & 0xFF);
  dest[3] = (uint8_t)(value >> 24);
}

static uint16_t getU16(const uint8_t* src) {
  return (uint16_t)(src[0] | (src[1] << 8));
}

static uint32_t getU32(const uint8_t* src) {
  return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

size_t encodeLogEntry(uint32_t sequence, uint32_t epoch, uint16_t run, uint32_t uptime, uint8_t kind,
                      const char* text, uint8_t* dest, size_t dest_size) {
  size_t text_len = strlen(text);
  if (text_len > LOG_TEXT_MAX) {
    text_len = LOG_TEXT_MAX;
  }
  size_t len = LOG_ENTRY_MIN_SIZE + text_len;
  if (dest_size < len) {
    return 0;
  }
  dest[0] = ENTRY_MARK;
  dest[1] = (uint8_t)len;
  putU32(&dest[2], sequence);
  putU32(&dest[6], epoch);
  putU16(&dest[10], run);
  putU32(&dest[12], uptime);
  dest[16] = kind;
  memcpy(&dest[LOG_ENTRY_HEADER_SIZE], text, text_len);
  putU32(&dest[len - 4], det::crc32(dest, len - 4));
  return len;
}

// An entry at 'src' with 'available' bytes there: its length when it is whole and sound, else 0.
static size_t validEntry(const uint8_t* src, size_t available) {
  if (available < LOG_ENTRY_MIN_SIZE || src[0] != ENTRY_MARK) {
    return 0;
  }
  size_t len = src[1];
  if (len < LOG_ENTRY_MIN_SIZE || len > available) {
    return 0;
  }
  if (src[16] < 1 || src[16] > EVENT_KIND_LAST) {
    return 0;
  }
  return det::crc32(src, len - 4) == getU32(&src[len - 4]) ? len : 0;
}

const char* const FileLog::GUARD_PATHS[LOG_FILE_COUNT] = {
  "/glog0", "/glog1", "/glog2", "/glog3", "/glog4", "/glog5", "/glog6", "/glog7",
};

const char* const FileLog::DETECTOR_PATHS[LOG_FILE_COUNT] = {
  "/dlog0", "/dlog1", "/dlog2", "/dlog3", "/dlog4", "/dlog5", "/dlog6", "/dlog7",
};

FileLog::FileLog(LogFiles& files, const char* const* paths, det::TimeSource& clock, LogEntryInfo* index,
                 int index_capacity, uint8_t* pending, size_t pending_size, uint8_t* cache, size_t cache_size,
                 uint16_t run)
    : _files(files), _paths(paths), _clock(clock), _index(index), _capacity(index_capacity), _first(0), _count(0), _pending(pending),
      _pending_size(pending_size), _pending_len(0), _pending_since(0), _cache(cache), _cache_size(cache_size),
      _cache_file(-1), _cache_offset(0), _cache_len(0), _run(run), _file_count(0), _next_sequence(1), _now(0),
      _wraps(0), _written_before(false), _written_at(0), _nearly_full_armed(true), _nearly_full_due(false),
      _write_failures(0), _damaged_bytes(0), _entries_dropped(0) {
  _usable = index != NULL && index_capacity > 0 && pending != NULL && pending_size >= LOG_ENTRY_MAX_SIZE &&
            cache != NULL && cache_size >= LOG_ENTRY_MAX_SIZE;
  memset(_file_size, 0, sizeof(_file_size));
  for (int i = 0; i < LOG_FILE_COUNT; i++) {
    _order[i] = -1;
  }
}

/* ------------------------------------ the index ------------------------------------ */

const LogEntryInfo& FileLog::at(int rank) const {
  int position = (_first + _count - 1 - rank) % _capacity;
  return _index[position];
}

void FileLog::addInfo(const LogEntryInfo& info) {
  if (_count == _capacity) {
    dropOldest();   // still in the files, but not shown any more
  }
  _index[(_first + _count) % _capacity] = info;
  _count++;
}

void FileLog::dropOldest() {
  if (_count == 0) {
    return;
  }
  _first = (_first + 1) % _capacity;
  _count--;
}

void FileLog::dropNewest() {
  if (_count > 0) {
    _count--;
  }
}

uint32_t FileLog::uptimeNow() const {
  return (uint32_t)((((uint64_t)_wraps << 32) | _now) / 1000);
}

/* ---------------------------------- reading the files ---------------------------------- */

// Goes through one file and takes its entries into the index ('first_entry_only': only finds
// the running number of its first entry, to put the files in order).
void FileLog::readFile(int file, bool first_entry_only, uint32_t& first_sequence) {
  size_t size = _file_size[file];
  size_t at = 0;
  bool first = true;
  while (at < size) {
    size_t want = size - at < _cache_size ? size - at : _cache_size;
    size_t got = _files.read(_paths[file], at, _cache, want);
    if (got == 0) {
      break;
    }
    size_t position = 0;
    bool at_end = at + got >= size;
    while (position < got) {
      size_t remaining = got - position;
      size_t len = validEntry(&_cache[position], remaining);
      if (len == 0) {
        // a piece of an entry at the end of what was read: read again from there
        if (!at_end && position > 0) {
          size_t claimed = remaining >= 2 && _cache[position] == ENTRY_MARK ? _cache[position + 1] : 0;
          if (remaining < LOG_ENTRY_MIN_SIZE || (claimed >= LOG_ENTRY_MIN_SIZE && claimed > remaining)) {
            break;
          }
        }
        _damaged_bytes++;
        position++;
        continue;
      }
      const uint8_t* entry = &_cache[position];
      uint32_t sequence = getU32(&entry[2]);
      if (first) {
        first = false;
        first_sequence = sequence;
        if (first_entry_only) {
          return;
        }
      }
      if (sequence >= _next_sequence) {
        _next_sequence = sequence + 1;
      }
      LogEntryInfo info;
      info.epoch = getU32(&entry[6]);
      info.run = getU16(&entry[10]);
      info.uptime = getU32(&entry[12]);
      info.offset = (uint16_t)(at + position);
      info.file = (uint8_t)file;
      info.len = (uint8_t)len;
      info.kind = entry[16];
      info.pending = 0;
      addInfo(info);
      position += len;
    }
    if (position == 0) {
      break;   // (cannot happen: a cache holds at least one whole entry)
    }
    at += position;
  }
}

void FileLog::begin(uint32_t now_millis) {
  _now = now_millis;
  if (!_usable) {
    return;
  }
  _files.sizes(_paths, LOG_FILE_COUNT, _file_size);
  // The files in the order of their first entries.
  uint32_t first_sequence[LOG_FILE_COUNT];
  _file_count = 0;
  for (int file = 0; file < LOG_FILE_COUNT; file++) {
    if (_file_size[file] > LOG_FILE_LIMIT) {
      _file_size[file] = LOG_FILE_LIMIT;   // (not written by this log: only what fits is read)
    }
    if (_file_size[file] == 0) {
      continue;
    }
    first_sequence[file] = 0;
    readFile(file, true, first_sequence[file]);
    int place = _file_count;
    while (place > 0 && first_sequence[_order[place - 1]] > first_sequence[file]) {
      _order[place] = _order[place - 1];
      place--;
    }
    _order[place] = file;
    _file_count++;
  }
  _damaged_bytes = 0;   // counted when read through below
  for (int i = 0; i < _file_count; i++) {
    uint32_t unused;
    readFile(_order[i], false, unused);
  }
  _cache_file = -1;
  _nearly_full_armed = bytesUsed() * 100 < LOG_LIMIT * LOG_FULL_PERCENT;
}

/* ----------------------------------------- writing ----------------------------------------- */

size_t FileLog::bytesUsed() const {
  size_t used = _pending_len;
  for (int i = 0; i < LOG_FILE_COUNT; i++) {
    used += _file_size[i];
  }
  return used;
}

void FileLog::checkFill() {
  size_t used = bytesUsed();
  if (used * 100 >= LOG_LIMIT * LOG_FULL_PERCENT) {
    if (_nearly_full_armed) {
      _nearly_full_armed = false;
      _nearly_full_due = true;
    }
  } else if (used * 100 < LOG_LIMIT * LOG_REARM_PERCENT) {
    _nearly_full_armed = true;
  }
}

bool FileLog::takeNearlyFull() {
  bool due = _nearly_full_due;
  _nearly_full_due = false;
  return due;
}

void FileLog::record(uint8_t kind, const char* text, uint32_t age_millis) {
  if (!_usable) {
    return;
  }
  uint32_t age = age_millis / 1000;
  uint32_t epoch = _clock.epochSeconds();
  if (epoch != 0) {
    epoch = epoch > age ? epoch - age : 1;
  }
  uint32_t uptime = uptimeNow();
  uptime = uptime > age ? uptime - age : 0;

  if (_pending_size - _pending_len < LOG_ENTRY_MAX_SIZE) {
    flush();   // the memory for them is full: written now, whatever the time
    if (_pending_size - _pending_len < LOG_ENTRY_MAX_SIZE) {
      _write_failures++;
      return;
    }
  }
  size_t len = encodeLogEntry(_next_sequence, epoch, _run, uptime, kind, text, &_pending[_pending_len],
                              _pending_size - _pending_len);
  if (len == 0) {
    return;
  }
  _next_sequence++;
  if (_pending_len == 0) {
    _pending_since = _now;
  }
  LogEntryInfo info;
  info.epoch = epoch;
  info.uptime = uptime;
  info.run = _run;
  info.offset = (uint16_t)_pending_len;
  info.file = 0;
  info.len = (uint8_t)len;
  info.kind = kind;
  info.pending = 1;
  addInfo(info);
  _pending_len += len;
  checkFill();
}

// The file the next entry goes to when the newest one is full: one that is not there, or the
// oldest, emptied (its entries are lost).
int FileLog::newFile() {
  if (_file_count == LOG_FILE_COUNT) {
    int oldest = _order[0];
    _files.remove(_paths[oldest]);
    while (_count > 0 && !at(_count - 1).pending && at(_count - 1).file == oldest) {
      dropOldest();
      _entries_dropped++;
    }
    for (int i = 1; i < _file_count; i++) {
      _order[i - 1] = _order[i];
    }
    _file_count--;
    _file_size[oldest] = 0;
    if (_cache_file == oldest) {
      _cache_file = -1;
    }
  }
  for (int file = 0; file < LOG_FILE_COUNT; file++) {
    bool used = false;
    for (int i = 0; i < _file_count; i++) {
      used = used || _order[i] == file;
    }
    if (!used) {
      _order[_file_count++] = file;
      _file_size[file] = 0;
      return file;
    }
  }
  return -1;   // (cannot happen)
}

bool FileLog::flush() {
  if (!_usable || _pending_len == 0) {
    return true;
  }
  _written_before = true;
  _written_at = _now;

  // The entries not written yet are the newest of the index, in order.
  int pending_count = 0;
  while (pending_count < _count && at(pending_count).pending) {
    pending_count++;
  }
  bool ok = true;
  int rank = pending_count - 1;
  while (rank >= 0) {
    int file = _file_count > 0 ? _order[_file_count - 1] : -1;
    if (file < 0 || _file_size[file] + at(rank).len > LOG_FILE_LIMIT) {
      file = newFile();
    }
    // as many of them as fit into this file, in one write
    size_t start = at(rank).offset;
    size_t bytes = 0;
    int last = rank;
    while (last >= 0 && _file_size[file] + bytes + at(last).len <= LOG_FILE_LIMIT) {
      bytes += at(last).len;
      last--;
    }
    if (!_files.append(_paths[file], &_pending[start], bytes)) {
      // Lost: these and the ones after them. (A part may be in the file: skipped as damaged when read.)
      ok = false;
      _write_failures++;
      size_t size_now[LOG_FILE_COUNT];
      _files.sizes(_paths, LOG_FILE_COUNT, size_now);
      _file_size[file] = size_now[file] > LOG_FILE_LIMIT ? LOG_FILE_LIMIT : size_now[file];
      for (int i = 0; i <= rank; i++) {
        dropNewest();
      }
      break;
    }
    for (int r = rank; r > last; r--) {
      int position = (_first + _count - 1 - r) % _capacity;
      LogEntryInfo& info = _index[position];
      info.pending = 0;
      info.file = (uint8_t)file;
      info.offset = (uint16_t)(_file_size[file] + (info.offset - start));
    }
    _file_size[file] += bytes;
    rank = last;
  }
  _pending_len = 0;
  checkFill();
  return ok;
}

void FileLog::tick(uint32_t now_millis) {
  if (now_millis < _now) {
    _wraps++;
  }
  _now = now_millis;
  if (_pending_len == 0) {
    return;
  }
  bool settled = now_millis - _pending_since >= LOG_WRITE_DELAY_MILLIS;
  bool spaced = !_written_before || now_millis - _written_at >= LOG_WRITE_INTERVAL_MILLIS;
  if ((settled && spaced) || _pending_size - _pending_len < 2 * LOG_ENTRY_MAX_SIZE) {
    flush();
  }
}

bool FileLog::clear() {
  bool ok = true;
  for (int file = 0; file < LOG_FILE_COUNT; file++) {
    if (_file_size[file] > 0) {
      ok = _files.remove(_paths[file]) && ok;
    }
    _file_size[file] = 0;
    _order[file] = -1;
  }
  _file_count = 0;
  _count = 0;
  _first = 0;
  _pending_len = 0;
  _cache_file = -1;
  _damaged_bytes = 0;
  _entries_dropped = 0;
  checkFill();
  return ok;
}

/* ----------------------------------------- reading ----------------------------------------- */

uint32_t FileLog::dateOf(int rank) const {
  if (rank < 0 || rank >= _count) {
    return 0;
  }
  const LogEntryInfo& entry = at(rank);
  if (entry.epoch != 0) {
    return entry.epoch;
  }
  // From the clock of this run, when it is the same run and the clock is set now.
  if (entry.run == _run) {
    uint32_t now_epoch = _clock.epochSeconds();
    uint32_t uptime = uptimeNow();
    if (now_epoch != 0 && uptime >= entry.uptime && now_epoch > uptime - entry.uptime) {
      return now_epoch - (uptime - entry.uptime);
    }
  }
  // From another entry of the same run that has a date (the nearest one is as good as any).
  for (int other = 0; other < _count; other++) {
    const LogEntryInfo& dated = at(other);
    if (dated.run == entry.run && dated.epoch != 0) {
      int64_t epoch = (int64_t)dated.epoch - (int64_t)dated.uptime + (int64_t)entry.uptime;
      return epoch > 0 && epoch < 0xFFFFFFFFLL ? (uint32_t)epoch : 0;
    }
  }
  return 0;
}

uint32_t FileLog::uptimeOf(int rank) const {
  return rank >= 0 && rank < _count ? at(rank).uptime : 0;
}

bool FileLog::readLine(int rank, LogLine& dest) {
  if (!_usable || rank < 0 || rank >= _count) {
    return false;
  }
  const LogEntryInfo info = at(rank);
  dest.epoch = dateOf(rank);
  dest.uptime = info.uptime;
  dest.kind = info.kind;
  dest.damaged = true;
  dest.text[0] = 0;

  const uint8_t* entry = NULL;
  if (info.pending) {
    entry = &_pending[info.offset];
  } else {
    size_t end = (size_t)info.offset + info.len;
    bool cached = _cache_file == info.file && info.offset >= _cache_offset && end <= _cache_offset + _cache_len;
    if (!cached) {
      // Entries are shown newest first: the piece read ends with this one, the older ones are in it too.
      size_t start = end > _cache_size ? end - _cache_size : 0;
      _cache_len = _files.read(_paths[info.file], start, _cache, end - start);
      _cache_offset = start;
      _cache_file = _cache_len == end - start ? info.file : -1;
      if (_cache_file < 0) {
        return true;   // the file could not be read: shown as damaged
      }
    }
    entry = &_cache[info.offset - _cache_offset];
  }
  if (validEntry(entry, info.len) != info.len) {
    return true;
  }
  size_t text_len = info.len - LOG_ENTRY_MIN_SIZE;
  memcpy(dest.text, &entry[LOG_ENTRY_HEADER_SIZE], text_len);
  dest.text[text_len] = 0;
  dest.damaged = false;
  return true;
}

/* ------------------------------------- the commands ------------------------------------- */

LogCommands::LogCommands(det::TimeSource& clock) : _clock(clock), _count(0) { }

bool LogCommands::addLog(const char* word, const char* title, const char* label, FileLog& log) {
  if (_count >= LOG_COUNT) {
    return false;
  }
  _logs[_count].word = word;
  _logs[_count].title = title;
  _logs[_count].label = label;
  _logs[_count].log = &log;
  _count++;
  return true;
}

void LogCommands::loop(cmdch::CommandChannel& channel, uint32_t now_millis) {
  for (int i = 0; i < _count; i++) {
    FileLog& log = *_logs[i].log;
    log.tick(now_millis);
    if (log.takeNearlyFull()) {
      channel.alert("%s %u%% full (%u of %u kB): the oldest entries will be removed to make room "
                    "('%s clear' empties it)",
                    _logs[i].label, (unsigned)(log.bytesUsed() * 100 / LOG_LIMIT), (unsigned)(log.bytesUsed() / 1024),
                    (unsigned)(LOG_LIMIT / 1024), _logs[i].title);
    }
  }
}

void LogCommands::showHeader(const Entry& entry, cmdch::Reply& reply) {
  FileLog& log = *entry.log;
  char extra[64] = "";
  size_t used = 0;
  if (log.entriesDropped() > 0) {
    used = det::appendText(extra, sizeof(extra), used, ", %u oldest removed", (unsigned)log.entriesDropped());
  }
  if (log.damagedBytes() > 0) {
    used = det::appendText(extra, sizeof(extra), used, ", damaged data skipped");
  }
  if (log.writeFailures() > 0) {
    det::appendText(extra, sizeof(extra), used, ", %u write errors", (unsigned)log.writeFailures());
  }
  size_t bytes = log.bytesUsed();
  char zone[48];
  det::describeTimeZone(det::timeZone(), zone, sizeof(zone));
  reply.printf("%s: %d entries, %u of %u kB (%u%%)%s, times %s", entry.title, log.count(),
               (unsigned)((bytes + 1023) / 1024), (unsigned)(LOG_LIMIT / 1024), (unsigned)(bytes * 100 / LOG_LIMIT),
               extra, zone);
}

// "12-16 21:30:05 WIFI ATTACK: deauth flood on ..."
void LogCommands::showLine(FileLog& log, int rank, cmdch::Reply& reply) {
  LogLine line;
  if (!log.readLine(rank, line)) {
    return;
  }
  char when[48];
  if (line.epoch != 0) {
    det::formatDateTime(det::localTime(line.epoch), false, when, sizeof(when));
  } else {
    char up[16];
    det::formatDuration(line.uptime, up, sizeof(up));
    snprintf(when, sizeof(when), "[clock not set, up %s]", up);
  }
  if (line.damaged) {
    reply.printf("%s (damaged entry)", when);
    return;
  }
  // An entry of several lines (an alert about a drone) is handed over line by line, so that the
  // answer is split into messages between lines and not in the middle of one.
  char* text = line.text;
  char* end = strchr(text, '\n');
  if (end != NULL) {
    *end = 0;
  }
  reply.printf("%s %s", when, text);
  while (end != NULL) {
    text = end + 1;
    end = strchr(text, '\n');
    if (end != NULL) {
      *end = 0;
    }
    reply.line(text);
  }
}

bool LogCommands::handleCommand(const char* command, const char* args, cmdch::Reply& reply) {
  const Entry* entry = NULL;
  for (int i = 0; i < _count; i++) {
    if (strcmp(command, _logs[i].word) == 0) {
      entry = &_logs[i];
    }
  }
  if (entry == NULL) {
    return false;
  }
  // "log" and the word after it, lower case
  char words[2][16];
  const char* text = args;
  for (int w = 0; w < 2; w++) {
    while (*text == ' ' || *text == '\t') {
      text++;
    }
    size_t len = 0;
    while (*text != 0 && *text != ' ' && *text != '\t') {
      if (len < sizeof(words[w]) - 1) {
        words[w][len++] = *text >= 'A' && *text <= 'Z' ? (char)(*text + ('a' - 'A')) : *text;
      }
      text++;
    }
    words[w][len] = 0;
  }
  if (strcmp(words[0], "log") != 0) {
    return false;   // the module's own command
  }
  answer(*entry, words[1], reply);
  return true;
}

void LogCommands::answer(const Entry& entry, const char* value, cmdch::Reply& reply) {
  FileLog& log = *entry.log;
  if (!log.usable()) {
    reply.printf("%s unavailable: not enough memory", entry.label);
    return;
  }
  if (strcmp(value, "clear") == 0) {
    int removed = log.count();
    bool ok = log.clear();
    reply.printf("%s cleared: %d entries removed%s", entry.label, removed, ok ? "" : " (storage error)");
    return;
  }

  int total = log.count();
  bool all = strcmp(value, "all") == 0;
  if (value[0] == 0 || all || (value[0] >= '0' && value[0] <= '9' && strchr(value, '-') == NULL)) {
    int shown = all ? LOG_SHOW_MAX : LOG_SHOW_DEFAULT;
    if (value[0] != 0 && !all) {
      char* end;
      long number = strtol(value, &end, 10);
      if (*end != 0 || number < 1) {
        reply.printf("Usage: %s [n | 2026-12-16 | 12-16 | today | yesterday | clear]", entry.title);
        return;
      }
      shown = number > LOG_SHOW_MAX ? LOG_SHOW_MAX : (int)number;
    }
    showHeader(entry, reply);
    if (total == 0) {
      reply.line("No entries yet");
      return;
    }
    if (shown > total) {
      shown = total;
    }
    for (int rank = 0; rank < shown; rank++) {
      showLine(log, rank, reply);
    }
    if (shown < total) {
      reply.printf("+%d older: '%s <n>' (up to %d) or '%s <day>'", total - shown, entry.title, LOG_SHOW_MAX,
                   entry.title);
    }
    return;
  }

  // the day as the user means it: in the time zone set ("time zone")
  uint32_t now = _clock.epochSeconds();
  int32_t day;
  if (!det::parseDay(value, now != 0 ? det::localTime(now) : 0, day)) {
    reply.printf("Usage: %s [n | 2026-12-16 | 12-16 | today | yesterday | clear] (12-16, today and "
                 "yesterday need the clock set)",
                 entry.title);
    return;
  }
  int found = 0;
  int shown = 0;
  for (int rank = 0; rank < total; rank++) {
    uint32_t epoch = log.dateOf(rank);
    if (epoch == 0 || (int32_t)(det::localTime(epoch) / 86400) != day) {
      continue;
    }
    if (found == 0) {
      showHeader(entry, reply);
    }
    found++;
    if (shown < LOG_SHOW_MAX) {
      showLine(log, rank, reply);
      shown++;
    }
  }
  if (found == 0) {
    reply.printf("No entries on %s", value);
  } else if (found > shown) {
    reply.printf("+%d older entries that day not shown", found - shown);
  }
}

}  // namespace evlog
