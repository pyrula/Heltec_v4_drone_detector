#include "Tracker.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace det {

/* ----------------------------------- formatting ----------------------------------- */

void formatDuration(uint32_t seconds, char* dest, size_t dest_size) {
  if (seconds < 60) {
    snprintf(dest, dest_size, "%us", (unsigned)seconds);
  } else if (seconds < 3600) {
    snprintf(dest, dest_size, "%um %02us", (unsigned)(seconds / 60), (unsigned)(seconds % 60));
  } else if (seconds < 86400) {
    snprintf(dest, dest_size, "%uh %02um", (unsigned)(seconds / 3600), (unsigned)((seconds / 60) % 60));
  } else {
    snprintf(dest, dest_size, "%ud %02uh", (unsigned)(seconds / 86400), (unsigned)((seconds / 3600) % 24));
  }
}

void formatCoordinate(int32_t value_e7, char* dest, size_t dest_size) {
  bool negative = value_e7 < 0;
  uint32_t magnitude = negative ? (uint32_t)(-(int64_t)value_e7) : (uint32_t)value_e7;
  uint32_t rounded = (magnitude + 50) / 100;   // to 5 decimals
  snprintf(dest, dest_size, "%s%u.%05u", negative ? "-" : "", (unsigned)(rounded / 100000),
           (unsigned)(rounded % 100000));
}

void formatDistance(float meters, char* dest, size_t dest_size) {
  if (meters < 100.0f) {
    snprintf(dest, dest_size, "%ld m", lroundf(meters));
  } else if (meters < 995.0f) {
    snprintf(dest, dest_size, "%ld m", lroundf(meters / 10.0f) * 10);   // 10 m steps are honest enough
  } else {
    snprintf(dest, dest_size, "%.1f km", meters / 1000.0f);
  }
}

/* ------------------------------------ geometry ------------------------------------ */

static const double METERS_PER_DEGREE = 111320.0;   // of latitude
static const double DEG_TO_RAD = 0.017453292519943295;

// Flat-earth approximation: fine for the few kilometres a Remote ID signal travels.
Distance distanceTo(const Position& from, int32_t lat_e7, int32_t lon_e7) {
  Distance result = { false, 0.0f, 0 };
  if (!from.valid) {
    return result;
  }
  double lat_from = from.lat_e7 / 1e7;
  double lat_to = lat_e7 / 1e7;
  double lon_delta = ((double)lon_e7 - (double)from.lon_e7) / 1e7;
  if (lon_delta > 180.0) {
    lon_delta -= 360.0;
  } else if (lon_delta < -180.0) {
    lon_delta += 360.0;
  }
  double north = (lat_to - lat_from) * METERS_PER_DEGREE;
  double east = lon_delta * METERS_PER_DEGREE * cos((lat_from + lat_to) / 2.0 * DEG_TO_RAD);

  result.valid = true;
  result.meters = (float)sqrt(north * north + east * east);
  double bearing = atan2(east, north) / DEG_TO_RAD;
  if (bearing < 0.0) {
    bearing += 360.0;
  }
  result.bearing_deg = (uint16_t)lround(bearing) % 360;
  return result;
}

const char* compassPoint(uint16_t bearing_deg) {
  static const char* const POINTS[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };
  return POINTS[((bearing_deg % 360) * 2 + 45) / 90 % 8];
}

/* ------------------------------------- tracker ------------------------------------- */

Tracker::Tracker(Track* tracks, int capacity, LogEntry* log, int log_capacity)
    : _tracks(tracks), _capacity(capacity), _log(log), _log_capacity(log_capacity), _next_serial(1),
      _ignored_frames(0), _evicted_tracks(0) {
  memset(_tracks, 0, sizeof(Track) * (size_t)_capacity);
  memset(_log, 0, sizeof(LogEntry) * (size_t)_log_capacity);
}

void Tracker::clear() {
  for (int i = 0; i < _capacity; i++) {
    if (_tracks[i].state != TRACK_FREE) {
      release(_tracks[i]);
    }
  }
}

void Tracker::clearLog() {
  memset(_log, 0, sizeof(LogEntry) * (size_t)_log_capacity);
  for (int i = 0; i < _capacity; i++) {
    _tracks[i].log_serial = 0;
  }
}

Track* Tracker::findByAddress(const uint8_t* address) {
  for (int i = 0; i < _capacity; i++) {
    Track& track = _tracks[i];
    if (track.state == TRACK_FREE) {
      continue;
    }
    for (int a = 0; a < track.address_count; a++) {
      if (memcmp(track.addresses[a], address, 6) == 0) {
        return &track;
      }
    }
  }
  return NULL;
}

Track* Tracker::findById(const rid::BasicId& id, const Track* except) {
  for (int i = 0; i < _capacity; i++) {
    Track& track = _tracks[i];
    if (track.state == TRACK_FREE || &track == except || !track.has_id) {
      continue;
    }
    if (track.id.id_type == id.id_type && strcmp(track.id.id, id.id) == 0) {
      return &track;
    }
  }
  return NULL;
}

void Tracker::addAddress(Track& track, const uint8_t* address) {
  for (int a = 0; a < track.address_count; a++) {
    if (memcmp(track.addresses[a], address, 6) == 0) {
      return;
    }
  }
  if (track.address_count < MAX_TRACK_ADDRESSES) {
    memcpy(track.addresses[track.address_count++], address, 6);
  }
}

// A free slot; or, when the table is full, the slot of a drone that is already gone
// or weaker than the newcomer.
Track* Tracker::allocate(int8_t rssi) {
  Track* weakest = NULL;
  for (int i = 0; i < _capacity; i++) {
    Track& track = _tracks[i];
    if (track.state == TRACK_FREE) {
      return &track;
    }
    if (track.state == TRACK_LOST) {   // only waiting for its farewell message
      weakest = &track;
      break;
    }
    if (weakest == NULL || track.rssi < weakest->rssi) {
      weakest = &track;
    }
  }
  if (weakest->state != TRACK_LOST && rssi <= weakest->rssi) {
    return NULL;
  }
  release(*weakest);
  _evicted_tracks++;
  return weakest;
}

LogEntry* Tracker::logEntryOf(const Track& track) {
  if (track.log_serial == 0) {
    return NULL;
  }
  for (int i = 0; i < _log_capacity; i++) {
    if (_log[i].serial == track.log_serial) {
      return &_log[i];
    }
  }
  return NULL;   // overwritten by newer detections
}

void Tracker::syncLog(const Track& track) {
  LogEntry* entry = logEntryOf(track);
  if (entry == NULL) {
    return;
  }
  entry->seen_via = track.seen_via;
  entry->last_seen = track.last_seen;
  entry->closest_known = track.closest_known;
  entry->closest_m = track.closest_m;
  trackLabel(track, entry->label, sizeof(entry->label));
}

// Two pictures of the same drone: 'from' is folded into 'into' and freed.
void Tracker::merge(Track& from, Track& into) {
  for (int a = 0; a < from.address_count; a++) {
    addAddress(into, from.addresses[a]);
  }
  into.seen_via |= from.seen_via;
  if ((int32_t)(from.first_seen - into.first_seen) < 0) {
    into.first_seen = from.first_seen;
  }
  if (!into.has_location && from.has_location) {
    into.has_location = true;
    into.location = from.location;
  }
  if (!into.has_system && from.has_system) {
    into.has_system = true;
    into.system = from.system;
  }
  if (!into.has_operator_id && from.has_operator_id) {
    into.has_operator_id = true;
    into.operator_id = from.operator_id;
  }
  if (from.closest_known && (!into.closest_known || from.closest_m < into.closest_m)) {
    into.closest_known = true;
    into.closest_m = from.closest_m;
  }
  if (from.state == TRACK_ANNOUNCED && into.state == TRACK_NEW) {
    // the user already knows this drone under its address: keep that history
    into.state = TRACK_ANNOUNCED;
    into.last_alert_at = from.last_alert_at;
    into.log_serial = from.log_serial;
    from.log_serial = 0;
  }
  LogEntry* leftover = logEntryOf(from);
  if (leftover != NULL) {
    leftover->serial = 0;   // it was the same drone: one log line is enough
  }
  memset(&from, 0, sizeof(from));
}

Track* Tracker::update(const Frame& frame, const rid::Report& report, uint32_t now, const Position& own) {
  const rid::BasicId* id = report.primaryId();

  Track* by_address = findByAddress(frame.address);
  Track* by_id = id != NULL ? findById(*id, NULL) : NULL;
  Track* track;
  if (by_address != NULL && by_id != NULL && by_address != by_id) {
    merge(*by_address, *by_id);
    track = by_id;
  } else {
    track = by_address != NULL ? by_address : by_id;
  }

  if (track == NULL) {
    track = allocate(frame.rssi);
    if (track == NULL) {
      _ignored_frames++;
      return NULL;
    }
    memset(track, 0, sizeof(*track));
    track->state = TRACK_NEW;
    track->first_seen = now;
  } else if (track->state == TRACK_LOST) {
    track->state = TRACK_ANNOUNCED;   // it is back before we said goodbye
  }

  addAddress(*track, frame.address);
  track->seen_via |= frame.transport == TRANSPORT_BLE ? SEEN_BLE : SEEN_WIFI;
  track->rssi = frame.rssi;
  if (frame.transport == TRANSPORT_WIFI) {
    track->channel = frame.channel;
  }
  track->last_seen = now;
  track->heard_since_alert = true;

  if (id != NULL) {
    // a serial number, once known, is not replaced by another kind of identifier
    bool keep_current = track->has_id && track->id.id_type == rid::ID_TYPE_SERIAL_NUMBER &&
                        id->id_type != rid::ID_TYPE_SERIAL_NUMBER;
    if (!keep_current) {
      track->has_id = true;
      track->id = *id;
    }
  }
  if (report.present & rid::HAS_LOCATION) {
    track->has_location = true;
    track->location = report.location;
  }
  if (report.present & rid::HAS_SYSTEM) {
    track->has_system = true;
    track->system = report.system;
  }
  if (report.present & rid::HAS_OPERATOR_ID) {
    track->has_operator_id = true;
    track->operator_id = report.operator_id;
  }

  if (track->has_location && track->location.position_valid) {
    Distance distance = distanceTo(own, track->location.lat_e7, track->location.lon_e7);
    if (distance.valid && (!track->closest_known || distance.meters < track->closest_m)) {
      track->closest_known = true;
      track->closest_m = distance.meters;
    }
  }
  syncLog(*track);
  return track;
}

int Tracker::visibleCount() const {
  int count = 0;
  for (int i = 0; i < _capacity; i++) {
    if (_tracks[i].state == TRACK_NEW || _tracks[i].state == TRACK_ANNOUNCED) {
      count++;
    }
  }
  return count;
}

const Track* Tracker::visible(int number) const {
  for (int i = 0; i < _capacity; i++) {
    if (_tracks[i].state == TRACK_NEW || _tracks[i].state == TRACK_ANNOUNCED) {
      if (--number == 0) {
        return &_tracks[i];
      }
    }
  }
  return NULL;
}

bool Tracker::readyToAnnounce(const Track& track, uint32_t now) const {
  if (track.state != TRACK_NEW) {
    return false;
  }
  uint32_t waited = now - track.first_seen;
  if (track.has_id && track.has_location) {
    return track.has_system || waited >= ANNOUNCE_COMPLETE_MILLIS;   // a WiFi frame brings all three at once
  }
  if (track.has_id) {
    return waited >= ANNOUNCE_WITH_ID_MILLIS;
  }
  return waited >= ANNOUNCE_ANYWAY_MILLIS;
}

void Tracker::markAnnounced(Track& track, uint32_t now) {
  track.state = TRACK_ANNOUNCED;
  track.last_alert_at = now;
  track.heard_since_alert = false;

  // the oldest entry makes room
  LogEntry* slot = &_log[0];
  for (int i = 0; i < _log_capacity; i++) {
    if (_log[i].serial == 0) {
      slot = &_log[i];
      break;
    }
    if ((int16_t)(_log[i].serial - slot->serial) < 0) {
      slot = &_log[i];
    }
  }
  memset(slot, 0, sizeof(*slot));
  slot->serial = _next_serial++;
  if (_next_serial == 0) {
    _next_serial = 1;
  }
  slot->active = true;
  slot->first_seen = track.first_seen;
  track.log_serial = slot->serial;
  syncLog(track);
}

bool Tracker::hasGoneSilent(const Track& track, uint32_t now) const {
  return track.state != TRACK_FREE && now - track.last_seen >= LOST_AFTER_MILLIS;
}

void Tracker::release(Track& track) {
  LogEntry* entry = logEntryOf(track);
  if (entry != NULL) {
    syncLog(track);
    entry->active = false;
  }
  memset(&track, 0, sizeof(track));
}

int Tracker::logCount() const {
  int count = 0;
  for (int i = 0; i < _log_capacity; i++) {
    if (_log[i].serial != 0) {
      count++;
    }
  }
  return count;
}

const LogEntry* Tracker::logEntry(int age_rank) const {
  // the entry that has exactly 'age_rank' newer entries
  for (int i = 0; i < _log_capacity; i++) {
    if (_log[i].serial == 0) {
      continue;
    }
    int newer = 0;
    for (int k = 0; k < _log_capacity; k++) {
      if (_log[k].serial != 0 && (int16_t)(_log[k].serial - _log[i].serial) > 0) {
        newer++;
      }
    }
    if (newer == age_rank) {
      return &_log[i];
    }
  }
  return NULL;
}

/* --------------------------------------- texts --------------------------------------- */

void trackLabel(const Track& track, char* dest, size_t dest_size) {
  if (track.has_id) {
    snprintf(dest, dest_size, "%s", track.id.id);
  } else if (track.address_count > 0) {
    const uint8_t* address = track.addresses[0];
    snprintf(dest, dest_size, "noID-%02X%02X%02X", address[3], address[4], address[5]);
  } else {
    snprintf(dest, dest_size, "noID");
  }
}

static const char* seenViaName(uint8_t seen_via) {
  switch (seen_via & (SEEN_WIFI | SEEN_BLE)) {
    case SEEN_WIFI:
      return "RID WiFi";
    case SEEN_BLE:
      return "RID BLE";
    default:
      return "RID WiFi+BLE";
  }
}

static const char* operatorWord(const rid::System& system) {
  return system.operator_location_type == rid::OPERATOR_AT_TAKEOFF ? "takeoff" : "pilot";
}

// "310 m NE"
static bool formatBearing(const Position& own, int32_t lat_e7, int32_t lon_e7, char* dest, size_t dest_size) {
  Distance distance = distanceTo(own, lat_e7, lon_e7);
  if (!distance.valid) {
    return false;
  }
  char meters[16];
  formatDistance(distance.meters, meters, sizeof(meters));
  snprintf(dest, dest_size, "%s %s", meters, compassPoint(distance.bearing_deg));
  return true;
}

// "height 60 m" or "alt 170 m"; empty when the drone sends neither
static void formatHeight(const rid::Location& location, char* dest, size_t dest_size) {
  if (location.height_valid) {
    snprintf(dest, dest_size, "height %ld m", lroundf(location.height_m));
  } else if (location.alt_geo_valid) {
    snprintf(dest, dest_size, "alt %ld m", lroundf(location.alt_geo_m));
  } else {
    dest[0] = 0;
  }
}

static void addDronePositionLine(const Track& track, bool with_course, cmdch::Reply& reply) {
  const rid::Location& location = track.location;
  char lat[16];
  char lon[16];
  formatCoordinate(location.lat_e7, lat, sizeof(lat));
  formatCoordinate(location.lon_e7, lon, sizeof(lon));

  char height[24];
  formatHeight(location, height, sizeof(height));

  char text[120];
  int used = snprintf(text, sizeof(text), "drone %s,%s%s%s", lat, lon, height[0] ? " " : "", height);
  if (location.speed_valid) {
    used += snprintf(&text[used], sizeof(text) - used, ", %.1f m/s", location.speed_mps);
  }
  if (with_course && location.direction_valid) {
    snprintf(&text[used], sizeof(text) - used, ", %u deg", (unsigned)location.direction_deg);
  }
  reply.line(text);
}

// Where the drone and its pilot are relative to us; or, without our own position,
// the pilot's coordinates.
static void addRelativeLine(const Track& track, const Position& own, cmdch::Reply& reply) {
  bool drone_known = track.has_location && track.location.position_valid;
  bool operator_known = track.has_system && track.system.operator_position_valid;

  char drone[32] = "";
  char pilot[32] = "";
  bool drone_relative = drone_known && formatBearing(own, track.location.lat_e7, track.location.lon_e7, drone, sizeof(drone));
  bool pilot_relative = operator_known && formatBearing(own, track.system.operator_lat_e7,
                                                        track.system.operator_lon_e7, pilot, sizeof(pilot));

  if (drone_relative && pilot_relative) {
    reply.printf("%s of you | %s %s", drone, operatorWord(track.system), pilot);
  } else if (drone_relative) {
    reply.printf("%s of you", drone);
  } else if (pilot_relative) {
    reply.printf("%s %s of you", operatorWord(track.system), pilot);
  } else if (operator_known) {
    char lat[16];
    char lon[16];
    formatCoordinate(track.system.operator_lat_e7, lat, sizeof(lat));
    formatCoordinate(track.system.operator_lon_e7, lon, sizeof(lon));
    reply.printf("%s %s,%s", operatorWord(track.system), lat, lon);
  }
}

void describeNew(const Track& track, const Position& own, cmdch::Reply& reply) {
  char label[2 * rid::ID_SIZE + 1];
  trackLabel(track, label, sizeof(label));
  reply.printf("DRONE %s (%s) rssi %d", label, seenViaName(track.seen_via), (int)track.rssi);
  if (track.has_location && track.location.position_valid) {
    addDronePositionLine(track, false, reply);
  }
  addRelativeLine(track, own, reply);
}

void describeUpdate(const Track& track, const Position& own, cmdch::Reply& reply) {
  char label[2 * rid::ID_SIZE + 1];
  trackLabel(track, label, sizeof(label));

  if (!track.has_location || !track.location.position_valid) {
    reply.printf("DRONE %s: still heard, rssi %d", label, (int)track.rssi);
    return;
  }
  char height[24];
  formatHeight(track.location, height, sizeof(height));
  char where[40];
  if (formatBearing(own, track.location.lat_e7, track.location.lon_e7, where, sizeof(where))) {
    reply.printf("DRONE %s: %s%s%s, rssi %d", label, where, height[0] ? ", " : "", height, (int)track.rssi);
  } else {
    char lat[16];
    char lon[16];
    formatCoordinate(track.location.lat_e7, lat, sizeof(lat));
    formatCoordinate(track.location.lon_e7, lon, sizeof(lon));
    reply.printf("DRONE %s: %s,%s%s%s, rssi %d", label, lat, lon, height[0] ? " " : "", height, (int)track.rssi);
  }
}

void describeLost(const Track& track, cmdch::Reply& reply) {
  char label[2 * rid::ID_SIZE + 1];
  trackLabel(track, label, sizeof(label));
  char tracked_for[16];
  formatDuration((track.last_seen - track.first_seen) / 1000, tracked_for, sizeof(tracked_for));
  if (track.closest_known) {
    char closest[16];
    formatDistance(track.closest_m, closest, sizeof(closest));
    reply.printf("DRONE %s lost after %s, closest %s", label, tracked_for, closest);
  } else {
    reply.printf("DRONE %s lost after %s", label, tracked_for);
  }
}

void describeListLine(const Track& track, int number, const Position& own, uint32_t now, cmdch::Reply& reply) {
  char label[2 * rid::ID_SIZE + 1];
  trackLabel(track, label, sizeof(label));
  char age[16];
  formatDuration((now - track.last_seen) / 1000, age, sizeof(age));

  // "180 m E, height 60 m, " - each part only when it is known
  char where[72] = "";
  if (track.has_location && track.location.position_valid) {
    char relative[32];
    char height[24];
    formatHeight(track.location, height, sizeof(height));
    int used = 0;
    if (formatBearing(own, track.location.lat_e7, track.location.lon_e7, relative, sizeof(relative))) {
      used += snprintf(&where[used], sizeof(where) - used, "%s, ", relative);
    }
    if (height[0]) {
      snprintf(&where[used], sizeof(where) - used, "%s, ", height);
    }
  }
  reply.printf("%d. %s %srssi %d, %s ago", number, label, where, (int)track.rssi, age);
}

void describeDetails(const Track& track, const Position& own, uint32_t now, cmdch::Reply& reply) {
  char label[2 * rid::ID_SIZE + 1];
  trackLabel(track, label, sizeof(label));
  if (track.has_id && track.has_location) {
    reply.printf("%s %s, %s", label, rid::uaTypeName(track.id.ua_type), rid::statusName(track.location.status));
  } else if (track.has_id) {
    reply.printf("%s %s", label, rid::uaTypeName(track.id.ua_type));
  } else {
    reply.printf("%s (identifier not heard yet)", label);
  }

  char tracked_for[16];
  char age[16];
  formatDuration((track.last_seen - track.first_seen) / 1000, tracked_for, sizeof(tracked_for));
  formatDuration((now - track.last_seen) / 1000, age, sizeof(age));
  if (track.seen_via & SEEN_WIFI) {
    reply.printf("%s ch %u, rssi %d, tracked %s, last %s ago", seenViaName(track.seen_via), (unsigned)track.channel,
                 (int)track.rssi, tracked_for, age);
  } else {
    reply.printf("%s, rssi %d, tracked %s, last %s ago", seenViaName(track.seen_via), (int)track.rssi, tracked_for,
                 age);
  }

  if (track.has_location && track.location.position_valid) {
    addDronePositionLine(track, true, reply);
  } else if (track.has_location) {
    reply.line("drone position unknown");
  }
  if (track.has_system && track.system.operator_position_valid) {
    char lat[16];
    char lon[16];
    formatCoordinate(track.system.operator_lat_e7, lat, sizeof(lat));
    formatCoordinate(track.system.operator_lon_e7, lon, sizeof(lon));
    reply.printf("%s %s,%s", operatorWord(track.system), lat, lon);
  }
  if (own.valid) {
    addRelativeLine(track, own, reply);
  }
  if (track.has_operator_id) {
    reply.printf("operator %s", track.operator_id.id);
  }
}

void describeLogLine(const LogEntry& entry, uint32_t now, cmdch::Reply& reply) {
  char age[16];
  char tracked_for[16];
  formatDuration((now - entry.first_seen) / 1000, age, sizeof(age));
  formatDuration((entry.last_seen - entry.first_seen) / 1000, tracked_for, sizeof(tracked_for));

  char closest[32] = "";
  if (entry.closest_known) {
    char meters[16];
    formatDistance(entry.closest_m, meters, sizeof(meters));
    snprintf(closest, sizeof(closest), ", closest %s", meters);
  }
  if (entry.active) {
    reply.printf("%s ago %s, still here%s", age, entry.label, closest);
  } else {
    reply.printf("%s ago %s for %s%s", age, entry.label, tracked_for, closest);
  }
}

}  // namespace det
