#include "TimeText.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace det {

// (Howard Hinnant's algorithms for the proleptic Gregorian calendar)
int32_t daysFromCivil(int year, int month, int day) {
  int y = month <= 2 ? year - 1 : year;
  int era = (y >= 0 ? y : y - 399) / 400;
  int year_of_era = y - era * 400;
  int day_of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  int day_of_era = year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  return (int32_t)era * 146097 + day_of_era - 719468;
}

void civilFromDays(int32_t days, int& year, int& month, int& day) {
  days += 719468;
  int32_t era = (days >= 0 ? days : days - 146096) / 146097;
  int32_t day_of_era = days - era * 146097;
  int32_t year_of_era = (day_of_era - day_of_era / 1460 + day_of_era / 36524 - day_of_era / 146096) / 365;
  int32_t day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
  int32_t month_index = (5 * day_of_year + 2) / 153;
  day = (int)(day_of_year - (153 * month_index + 2) / 5 + 1);
  month = (int)(month_index < 10 ? month_index + 3 : month_index - 9);
  year = (int)(year_of_era + era * 400 + (month <= 2 ? 1 : 0));
}

void formatDateTime(uint32_t epoch, bool with_year, char* dest, size_t dest_size) {
  int year;
  int month;
  int day;
  civilFromDays((int32_t)(epoch / 86400), year, month, day);
  uint32_t second_of_day = epoch % 86400;
  unsigned hour = (unsigned)(second_of_day / 3600);
  unsigned minute = (unsigned)(second_of_day / 60 % 60);
  unsigned second = (unsigned)(second_of_day % 60);
  if (with_year) {
    snprintf(dest, dest_size, "%04d-%02d-%02d %02u:%02u", year, month, day, hour, minute);
  } else {
    snprintf(dest, dest_size, "%02d-%02d %02u:%02u:%02u", month, day, hour, minute, second);
  }
}

// A number of exactly 'digits' digits at 'text'; -1 otherwise.
static int digitsAt(const char* text, int digits) {
  int value = 0;
  for (int i = 0; i < digits; i++) {
    if (text[i] < '0' || text[i] > '9') {
      return -1;
    }
    value = value * 10 + (text[i] - '0');
  }
  return value;
}

bool parseDay(const char* text, uint32_t now_epoch, int32_t& day) {
  int32_t today = (int32_t)(now_epoch / 86400);
  if (strcmp(text, "today") == 0 || strcmp(text, "yesterday") == 0) {
    if (now_epoch == 0) {
      return false;
    }
    day = text[0] == 't' ? today : today - 1;
    return true;
  }
  int year;
  int month;
  int day_of_month;
  size_t len = strlen(text);
  if (len == 10 && text[4] == '-' && text[7] == '-') {
    year = digitsAt(text, 4);
    month = digitsAt(&text[5], 2);
    day_of_month = digitsAt(&text[8], 2);
  } else if (len == 5 && text[2] == '-') {
    if (now_epoch == 0) {
      return false;   // which year: not known without the clock
    }
    int this_month;
    int this_day;
    civilFromDays(today, year, this_month, this_day);
    month = digitsAt(text, 2);
    day_of_month = digitsAt(&text[3], 2);
  } else {
    return false;
  }
  if (year < 1970 || month < 1 || month > 12 || day_of_month < 1 || day_of_month > 31) {
    return false;
  }
  day = daysFromCivil(year, month, day_of_month);
  int check_year;
  int check_month;
  int check_day;
  civilFromDays(day, check_year, check_month, check_day);
  return check_month == month && check_day == day_of_month;   // not "02-30"
}

}  // namespace det
