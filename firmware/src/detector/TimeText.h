#pragma once

#include <stddef.h>
#include <stdint.h>

// Dates and times as text, for the counters and the logs. The board's clock counts seconds
// since 1970 in UTC (the app and the GPS set it so); what is shown is moved into the time zone
// set by the user first (TimeZone.h). These functions format and read whatever they are given.
// No hardware dependencies.

namespace det {

// Days since 1970-01-01 of a date of the civil calendar, and back.
int32_t daysFromCivil(int year, int month, int day);
void civilFromDays(int32_t days, int& year, int& month, int& day);

// "2026-12-16 21:04" (with_year) or "12-16 21:04:05" (without the year, with seconds).
void formatDateTime(uint32_t epoch, bool with_year, char* dest, size_t dest_size);

// A day as the user types it: "2026-12-16", "12-16" (this year: needs the clock), "today",
// "yesterday". 'now_epoch' 0: the clock is not set. False: not a day, or not one that can be
// told without the clock. 'day' is days since 1970.
bool parseDay(const char* text, uint32_t now_epoch, int32_t& day);

}  // namespace det
