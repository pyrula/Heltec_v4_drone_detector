#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../cmd_channel/CommandChannel.h"
#include "SealedRecord.h"
#include "Tracker.h"   // det::TimeSource

// The time zone of the times the module shows ("time zone"). The board's clock keeps UTC (the
// app and the GPS set it so); stored dates stay UTC, only what is shown is moved by the zone.
//
// A zone is an offset from UTC, optionally with summer time as in the European Union: one hour
// more from 01:00 UTC on the last Sunday of March to 01:00 UTC on the last Sunday of October.
// Poland: UTC+1 with EU summer time.
//
// The zone in use is one for the whole firmware (setTimeZone); the Heltec stores it and tells
// the detector unit with the position and the time.
// No hardware dependencies.

namespace det {

struct TimeZone {
  int16_t offset_minutes = 0;   // -720 ... +840
  bool eu_summer_time = false;
};

const int16_t ZONE_MIN_MINUTES = -12 * 60;
const int16_t ZONE_MAX_MINUTES = 14 * 60;

void setTimeZone(const TimeZone& zone);
const TimeZone& timeZone();

// Is EU summer time in force at this moment (UTC)?
bool euSummerTime(uint32_t utc_epoch);
// The offset of the zone in use at this moment, in seconds.
int32_t zoneOffsetSeconds(uint32_t utc_epoch);
// The local time of this moment, as seconds since 1970 on the local calendar.
uint32_t localTime(uint32_t utc_epoch);
// "UTC", "UTC+1", "UTC+2", "UTC-3:30": the offset in force at this moment.
void formatZoneAt(uint32_t utc_epoch, char* dest, size_t dest_size);
// The zone as set: "UTC", "UTC+1", "UTC+1 with EU summer time".
void describeTimeZone(const TimeZone& zone, char* dest, size_t dest_size);

// "+1", "-3", "+5:30", "0", "utc". False: not an offset, or out of range.
bool parseZoneOffset(const char* text, int16_t& minutes);

// Encoding for storage and for the link: 4 bytes.
const size_t TIME_ZONE_BLOB_SIZE = 4;
void encodeTimeZone(const TimeZone& zone, uint8_t dest[TIME_ZONE_BLOB_SIZE]);
bool decodeTimeZone(const uint8_t* src, size_t len, TimeZone& dest);   // false: nothing usable

// The zone kept across restarts, in a sealed record of its own (see SealedRecord).
const size_t TIME_ZONE_CONTENT_SIZE = 8;
const size_t TIME_ZONE_WORK_SIZE = 2 * (SEALED_HEADER_SIZE + TIME_ZONE_CONTENT_SIZE);

class TimeZoneStore {
public:
  // 'work' must hold TIME_ZONE_WORK_SIZE bytes and stay valid.
  TimeZoneStore(BlobFiles& files, uint8_t* work, size_t work_size);
  bool load(TimeZone& dest);   // false: nothing stored, 'dest' untouched
  bool save(const TimeZone& src);

  static const char* const SLOT_PATHS[2];

private:
  SealedRecord _record;
};

// The command, answered by the Heltec:
//
//   time zone                    the zone and the local time now
//   time zone utc                times in UTC (the default)
//   time zone <+h[:mm]>          a fixed offset, e.g. +1, -3, +5:30
//   time zone eu <+h[:mm]>       the offset in winter, with EU summer time (Poland: eu +1)
class TimeZoneModule : public cmdch::Module {
public:
  // 'store' may be NULL: the zone is then not kept across a restart.
  TimeZoneModule(TimeZoneStore* store, TimeSource& clock);

  void begin();   // takes the stored zone into use

  const char* name() const override { return "time"; }
  void help(cmdch::Reply& reply) override;
  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override;

private:
  void show(cmdch::Reply& reply, const char* prefix);

  TimeZoneStore* _store;
  TimeSource& _clock;
};

}  // namespace det
