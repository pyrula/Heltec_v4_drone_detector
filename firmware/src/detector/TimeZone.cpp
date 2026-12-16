#include "TimeZone.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "TimeText.h"

namespace det {

static TimeZone zone_in_use;

void setTimeZone(const TimeZone& zone) {
  zone_in_use = zone;
}

const TimeZone& timeZone() {
  return zone_in_use;
}

// 01:00 UTC on the last Sunday of the month, seconds since 1970.
static int64_t lastSundayOneAm(int year, int month) {
  int next_year = month == 12 ? year + 1 : year;
  int next_month = month == 12 ? 1 : month + 1;
  int32_t last_day = daysFromCivil(next_year, next_month, 1) - 1;
  int weekday = (int)((last_day % 7 + 7 + 4) % 7);   // 1970-01-01 was a Thursday; 0 = Sunday
  int32_t sunday = last_day - weekday;
  return (int64_t)sunday * 86400 + 3600;
}

bool euSummerTime(uint32_t utc_epoch) {
  int year;
  int month;
  int day;
  civilFromDays((int32_t)(utc_epoch / 86400), year, month, day);
  int64_t now = utc_epoch;
  return now >= lastSundayOneAm(year, 3) && now < lastSundayOneAm(year, 10);
}

int32_t zoneOffsetSeconds(uint32_t utc_epoch) {
  int32_t offset = (int32_t)zone_in_use.offset_minutes * 60;
  if (zone_in_use.eu_summer_time && euSummerTime(utc_epoch)) {
    offset += 3600;
  }
  return offset;
}

uint32_t localTime(uint32_t utc_epoch) {
  int64_t local = (int64_t)utc_epoch + zoneOffsetSeconds(utc_epoch);
  return local > 0 ? (uint32_t)local : 0;
}

static void formatOffset(int32_t minutes, char* dest, size_t dest_size) {
  if (minutes == 0) {
    snprintf(dest, dest_size, "UTC");
    return;
  }
  char sign = minutes < 0 ? '-' : '+';
  int32_t magnitude = minutes < 0 ? -minutes : minutes;
  if (magnitude % 60 == 0) {
    snprintf(dest, dest_size, "UTC%c%d", sign, (int)(magnitude / 60));
  } else {
    snprintf(dest, dest_size, "UTC%c%d:%02d", sign, (int)(magnitude / 60), (int)(magnitude % 60));
  }
}

void formatZoneAt(uint32_t utc_epoch, char* dest, size_t dest_size) {
  formatOffset(zoneOffsetSeconds(utc_epoch) / 60, dest, dest_size);
}

void describeTimeZone(const TimeZone& zone, char* dest, size_t dest_size) {
  char offset[16];
  formatOffset(zone.offset_minutes, offset, sizeof(offset));
  snprintf(dest, dest_size, "%s%s", offset, zone.eu_summer_time ? " with EU summer time" : "");
}

bool parseZoneOffset(const char* text, int16_t& minutes) {
  if (strcmp(text, "utc") == 0 || strcmp(text, "0") == 0) {
    minutes = 0;
    return true;
  }
  int sign = 1;
  if (*text == '+' || *text == '-') {
    sign = *text == '-' ? -1 : 1;
    text++;
  }
  if (*text < '0' || *text > '9') {
    return false;
  }
  char* end;
  long hours = strtol(text, &end, 10);
  long extra = 0;
  if (*end == ':') {
    const char* minutes_text = end + 1;
    if (strlen(minutes_text) != 2 || minutes_text[0] < '0' || minutes_text[0] > '9' || minutes_text[1] < '0' ||
        minutes_text[1] > '9') {
      return false;
    }
    extra = strtol(minutes_text, &end, 10);
    if (extra != 0 && extra != 30 && extra != 45) {
      return false;   // the offsets in use in the world
    }
  }
  if (*end != 0 || hours > 14) {
    return false;
  }
  long total = sign * (hours * 60 + extra);
  if (total < ZONE_MIN_MINUTES || total > ZONE_MAX_MINUTES) {
    return false;
  }
  minutes = (int16_t)total;
  return true;
}

static const uint8_t ZONE_MAGIC = 'Z';
static const uint8_t ZONE_FLAG_EU = 0x01;

void encodeTimeZone(const TimeZone& zone, uint8_t dest[TIME_ZONE_BLOB_SIZE]) {
  dest[0] = ZONE_MAGIC;
  dest[1] = zone.eu_summer_time ? ZONE_FLAG_EU : 0;
  uint16_t minutes = (uint16_t)zone.offset_minutes;
  dest[2] = (uint8_t)(minutes & 0xFF);
  dest[3] = (uint8_t)(minutes >> 8);
}

bool decodeTimeZone(const uint8_t* src, size_t len, TimeZone& dest) {
  if (len < TIME_ZONE_BLOB_SIZE || src[0] != ZONE_MAGIC || (src[1] & ~ZONE_FLAG_EU) != 0) {
    return false;
  }
  int16_t minutes = (int16_t)(uint16_t)(src[2] | (src[3] << 8));
  if (minutes < ZONE_MIN_MINUTES || minutes > ZONE_MAX_MINUTES) {
    return false;
  }
  dest.offset_minutes = minutes;
  dest.eu_summer_time = (src[1] & ZONE_FLAG_EU) != 0;
  return true;
}

/* ------------------------------------------ the store ------------------------------------------ */

const char* const TimeZoneStore::SLOT_PATHS[2] = { "/zone.a", "/zone.b" };

TimeZoneStore::TimeZoneStore(BlobFiles& files, uint8_t* work, size_t work_size)
    : _record(files, SLOT_PATHS[0], SLOT_PATHS[1], work, work_size, TIME_ZONE_CONTENT_SIZE) { }

bool TimeZoneStore::load(TimeZone& dest) {
  if (!_record.usable() || _record.load() != SEALED_LOADED) {
    return false;
  }
  return decodeTimeZone(_record.content(), TIME_ZONE_CONTENT_SIZE, dest);
}

bool TimeZoneStore::save(const TimeZone& src) {
  if (!_record.usable()) {
    return false;
  }
  _record.load();
  memset(_record.content(), 0, TIME_ZONE_CONTENT_SIZE);
  encodeTimeZone(src, _record.content());
  return _record.commit();
}

/* ----------------------------------------- the command ----------------------------------------- */

TimeZoneModule::TimeZoneModule(TimeZoneStore* store, TimeSource& clock) : _store(store), _clock(clock) { }

void TimeZoneModule::begin() {
  TimeZone zone;
  if (_store != NULL && _store->load(zone)) {
    setTimeZone(zone);
  }
}

void TimeZoneModule::help(cmdch::Reply& reply) {
  reply.line("time zone [utc|+h|eu +h] - zone of the times shown (Poland: eu +1)");
}

// "Time zone UTC+1 with EU summer time: now 2026-12-16 19:43 (UTC+1)"
void TimeZoneModule::show(cmdch::Reply& reply, const char* prefix) {
  char zone[48];
  describeTimeZone(timeZone(), zone, sizeof(zone));
  uint32_t now = _clock.epochSeconds();
  if (now == 0) {
    reply.printf("%s%s: the clock is not set", prefix, zone);
    return;
  }
  char when[24];
  char offset[16];
  formatDateTime(localTime(now), true, when, sizeof(when));
  formatZoneAt(now, offset, sizeof(offset));
  reply.printf("%s%s: now %s (%s)", prefix, zone, when, offset);
}

bool TimeZoneModule::handleCommand(const char* command, const char* args, cmdch::Reply& reply) {
  if (strcmp(command, "time") != 0) {
    return false;
  }
  // up to three words, lower case
  char words[3][16];
  const char* text = args;
  for (int w = 0; w < 3; w++) {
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
  const char* usage = "Usage: time zone [utc | <+h[:mm]> | eu <+h[:mm]>], e.g. time zone eu +1";
  if (words[0][0] == 0 || (strcmp(words[0], "zone") == 0 && words[1][0] == 0)) {
    show(reply, "Time zone ");
    return true;
  }
  if (strcmp(words[0], "zone") != 0) {
    reply.line(usage);
    return true;
  }
  TimeZone zone;
  const char* offset = words[1];
  if (strcmp(words[1], "eu") == 0) {
    zone.eu_summer_time = true;
    offset = words[2];
  } else if (words[2][0] != 0) {
    reply.line(usage);
    return true;
  }
  if (offset[0] == 0 || !parseZoneOffset(offset, zone.offset_minutes)) {
    reply.line(usage);
    return true;
  }
  setTimeZone(zone);
  bool saved = _store == NULL || _store->save(zone);
  show(reply, saved ? "Time zone set to " : "Time zone set (NOT saved: storage error) to ");
  return true;
}

}  // namespace det
