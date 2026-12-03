#include "Tracker.h"

#include <math.h>
#include <stdarg.h>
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

size_t appendText(char* dest, size_t dest_size, size_t used, const char* format, ...) {
  if (dest_size == 0) {
    return 0;
  }
  if (used >= dest_size) {   // already full: keep it terminated and add nothing
    dest[dest_size - 1] = 0;
    return dest_size - 1;
  }
  va_list args;
  va_start(args, format);
  int added = vsnprintf(&dest[used], dest_size - used, format, args);
  va_end(args);
  if (added < 0) {
    dest[used] = 0;
    return used;
  }
  size_t total = used + (size_t)added;
  return total < dest_size ? total : dest_size - 1;   // vsnprintf reports what it would have written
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
      _log_revision(0), _ignored_frames(0), _evicted_tracks(0) {
  memset(_tracks, 0, sizeof(Track) * (size_t)_capacity);
  memset(_log, 0, sizeof(LogEntry) * (size_t)_log_capacity);
  memset(_quiet, 0, sizeof(_quiet));
}

void Tracker::clear() {
  for (int i = 0; i < _capacity; i++) {
    if (_tracks[i].state != TRACK_FREE) {
      release(_tracks[i]);
    }
  }
  memset(_quiet, 0, sizeof(_quiet));   // a fresh start: everything is new again
}

void Tracker::dropNetworks() {
  for (int i = 0; i < _capacity; i++) {
    if (_tracks[i].state != TRACK_FREE && _tracks[i].kind == TRACK_NETWORK) {
      release(_tracks[i]);
    }
  }
  memset(_quiet, 0, sizeof(_quiet));
}

void Tracker::clearLog() {
  memset(_log, 0, sizeof(LogEntry) * (size_t)_log_capacity);
  for (int i = 0; i < _capacity; i++) {
    _tracks[i].log_serial = 0;
  }
  _log_revision++;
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
// or weaker than the newcomer. Possible drones rank below Remote ID drones: they never
// displace one, and they are the first to make room for one, whatever their signal.
Track* Tracker::allocate(int8_t rssi, uint8_t kind) {
  Track* victim = NULL;
  for (int i = 0; i < _capacity; i++) {
    Track& track = _tracks[i];
    if (track.state == TRACK_FREE) {
      return &track;
    }
    if (track.state == TRACK_LOST) {   // only waiting for its farewell message
      victim = &track;
      break;
    }
    if (kind == TRACK_NETWORK && track.kind != TRACK_NETWORK) {
      continue;
    }
    bool lower_rank = victim != NULL && track.kind == TRACK_NETWORK && victim->kind != TRACK_NETWORK;
    bool same_rank = victim != NULL && track.kind == victim->kind;
    if (victim == NULL || lower_rank || (same_rank && track.rssi < victim->rssi)) {
      victim = &track;
    }
  }
  if (victim == NULL) {
    return NULL;
  }
  bool outranked = kind != TRACK_NETWORK && victim->kind == TRACK_NETWORK;
  if (victim->state != TRACK_LOST && !outranked && rssi <= victim->rssi) {
    return NULL;
  }
  release(*victim);
  _evicted_tracks++;
  return victim;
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
  entry->kind = track.kind;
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
    _log_revision++;
  }
  memset(&from, 0, sizeof(from));
}

Track* Tracker::update(const Frame& frame, const rid::Report& report, uint32_t now, const Position& own) {
  const rid::BasicId* id = report.primaryId();

  Track* by_address = findByAddress(frame.address);
  if (by_address != NULL && by_address->kind == TRACK_NETWORK) {
    // Known so far as a possible drone, and now it identifies itself: that entry ends
    // and the drone is reported afresh, with everything Remote ID says about it.
    release(*by_address);
    by_address = NULL;
  }
  Track* by_id = id != NULL ? findById(*id, NULL) : NULL;
  Track* track;
  if (by_address != NULL && by_id != NULL && by_address != by_id) {
    merge(*by_address, *by_id);
    track = by_id;
  } else {
    track = by_address != NULL ? by_address : by_id;
  }

  if (track == NULL) {
    track = allocate(frame.rssi, TRACK_REMOTE_ID);
    if (track == NULL) {
      _ignored_frames++;
      return NULL;
    }
    memset(track, 0, sizeof(*track));
    track->state = TRACK_NEW;
    track->kind = TRACK_REMOTE_ID;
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

Track* Tracker::updateNetwork(const Frame& frame, const Network& network, const DroneMatch& match, uint32_t now) {
  Track* track = findByAddress(frame.address);
  if (track != NULL && track->kind != TRACK_NETWORK) {
    return track;   // this transmitter is a drone we know by its Remote ID: nothing to add
  }

  if (track == NULL) {
    track = allocate(frame.rssi, TRACK_NETWORK);
    if (track == NULL) {
      _ignored_frames++;
      return NULL;
    }
    memset(track, 0, sizeof(*track));
    track->state = TRACK_NEW;
    track->kind = TRACK_NETWORK;
    track->first_seen = now;
    track->rssi = frame.rssi;
    track->rssi_x8 = (int16_t)(frame.rssi * 8);
    track->strongest_rssi = frame.rssi;
    track->reported_rssi = frame.rssi;
    track->match_label = match.label;
    for (int i = 0; i < QUIET_CAPACITY; i++) {
      if (_quiet[i].used && memcmp(_quiet[i].address, frame.address, 6) == 0) {
        track->quiet = true;
        track->quiet_until = _quiet[i].until;
      }
    }
  } else {
    if (track->state == TRACK_LOST) {
      track->state = TRACK_ANNOUNCED;   // it is back before we said goodbye
    }
    // each frame moves the value a quarter of the way: an average over about four frames
    track->rssi_x8 = (int16_t)(track->rssi_x8 + (frame.rssi * 8 - track->rssi_x8) / 4);
    track->rssi = (int8_t)((track->rssi_x8 >= 0 ? track->rssi_x8 + 4 : track->rssi_x8 - 4) / 8);
    if (track->rssi > track->strongest_rssi) {
      track->strongest_rssi = track->rssi;
    }
  }

  addAddress(*track, frame.address);
  track->seen_via |= SEEN_WIFI;
  track->channel = network.channel != 0 ? network.channel : frame.channel;
  track->last_seen = now;
  track->heard_since_alert = true;

  // A network can hide its name in beacons and still tell it in a probe response.
  if (!network.hidden) {
    strncpy(track->network_name, network.name, sizeof(track->network_name) - 1);
    track->network_name[sizeof(track->network_name) - 1] = 0;
  }
  bool had_name_match = (track->matched_by & MATCHED_BY_NAME) != 0;
  track->matched_by |= match.matched_by;
  if ((match.matched_by & MATCHED_BY_NAME) || !had_name_match) {
    track->match_label = match.label;   // the name says more than the maker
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

int Tracker::visibleCount(uint8_t kind) const {
  int count = 0;
  for (int i = 0; i < _capacity; i++) {
    if ((_tracks[i].state == TRACK_NEW || _tracks[i].state == TRACK_ANNOUNCED) && _tracks[i].kind == kind) {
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
  if (track.kind == TRACK_NETWORK) {
    return quietMillisLeft(track, now) == 0;   // one frame says all there is to say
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

void Tracker::markUpdated(Track& track, uint32_t now) {
  track.last_alert_at = now;
  track.heard_since_alert = false;
  track.reported_rssi = track.rssi;
  if (track.log_serial != 0) {
    _log_revision++;   // its log line says for how long it has been here
  }
}

uint32_t Tracker::quietMillisLeft(const Track& track, uint32_t now) const {
  if (!track.quiet) {
    return 0;
  }
  int32_t left = (int32_t)(track.quiet_until - now);   // stays correct when millis() wraps around
  return left > 0 ? (uint32_t)left : 0;
}

void Tracker::releaseLost(Track& track, uint32_t now) {
  if (track.kind == TRACK_NETWORK && track.address_count > 0) {
    // Remember it for a while: in its own entry if it has one, else in a free or
    // expired one, else in the one that expires first.
    QuietNetwork* slot = NULL;
    for (int i = 0; i < QUIET_CAPACITY && slot == NULL; i++) {
      if (_quiet[i].used && memcmp(_quiet[i].address, track.addresses[0], 6) == 0) {
        slot = &_quiet[i];
      }
    }
    for (int i = 0; i < QUIET_CAPACITY && slot == NULL; i++) {
      if (!_quiet[i].used || (int32_t)(_quiet[i].until - now) <= 0) {
        slot = &_quiet[i];
      }
    }
    if (slot == NULL) {
      slot = &_quiet[0];
      for (int i = 1; i < QUIET_CAPACITY; i++) {
        if ((int32_t)(_quiet[i].until - slot->until) < 0) {
          slot = &_quiet[i];
        }
      }
    }
    slot->used = true;
    memcpy(slot->address, track.addresses[0], 6);
    slot->until = now + QUIET_AFTER_LOST_MILLIS;
  }
  release(track);
}

void Tracker::markAnnounced(Track& track, uint32_t now, uint32_t now_epoch) {
  track.state = TRACK_ANNOUNCED;
  track.last_alert_at = now;
  track.heard_since_alert = false;
  track.reported_rssi = track.rssi;
  track.quiet = false;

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
  slot->first_epoch = now_epoch != 0 ? now_epoch - (now - track.first_seen) / 1000 : 0;
  track.log_serial = slot->serial;
  syncLog(track);
  _log_revision++;
}

bool Tracker::hasGoneSilent(const Track& track, uint32_t now) const {
  return track.state != TRACK_FREE && now - track.last_seen >= LOST_AFTER_MILLIS;
}

void Tracker::release(Track& track) {
  LogEntry* entry = logEntryOf(track);
  if (entry != NULL) {
    syncLog(track);
    entry->active = false;
    _log_revision++;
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

/* ----------------------------------- the log in flash ----------------------------------- */

static const uint8_t LOG_MAGIC_0 = 'D';
static const uint8_t LOG_MAGIC_1 = 'L';
static const uint8_t LOG_VERSION = 1;
static const uint8_t LOG_FLAG_CLOSEST_KNOWN = 0x01;
static const size_t LOG_LABEL_OFFSET = 16;   // kind, via, flags, spare; first heard; duration; closest
static const size_t LOG_LABEL_SIZE = LOG_BLOB_ENTRY_SIZE - LOG_LABEL_OFFSET;

static void putU32(uint8_t* dest, uint32_t value) {
  dest[0] = (uint8_t)value;
  dest[1] = (uint8_t)(value >> 8);
  dest[2] = (uint8_t)(value >> 16);
  dest[3] = (uint8_t)(value >> 24);
}

static uint32_t getU32(const uint8_t* src) {
  return (uint32_t)src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

size_t Tracker::exportLog(uint8_t* dest, uint32_t now, uint32_t now_epoch) const {
  int count = logCount();
  dest[0] = LOG_MAGIC_0;
  dest[1] = LOG_MAGIC_1;
  dest[2] = LOG_VERSION;
  dest[3] = (uint8_t)count;

  uint8_t* record = &dest[LOG_BLOB_HEADER_SIZE];
  for (int rank = count - 1; rank >= 0; rank--) {   // oldest first
    const LogEntry& entry = *logEntry(rank);
    memset(record, 0, LOG_BLOB_ENTRY_SIZE);

    uint32_t first_epoch = entry.first_epoch;
    uint32_t duration = entry.duration_secs;
    if (!entry.restored) {
      duration = (entry.last_seen - entry.first_seen) / 1000;
      if (first_epoch == 0 && now_epoch != 0) {   // the clock was set after it was first heard
        first_epoch = now_epoch - (now - entry.first_seen) / 1000;
      }
    }
    record[0] = entry.kind;
    record[1] = entry.seen_via;
    record[2] = entry.closest_known ? LOG_FLAG_CLOSEST_KNOWN : 0;
    putU32(&record[4], first_epoch);
    putU32(&record[8], duration);
    putU32(&record[12], entry.closest_known ? (uint32_t)lroundf(entry.closest_m) : 0);
    strncpy((char*)&record[LOG_LABEL_OFFSET], entry.label, LOG_LABEL_SIZE - 1);
    record += LOG_BLOB_ENTRY_SIZE;
  }
  return (size_t)(record - dest);
}

bool Tracker::importLog(const uint8_t* src, size_t len) {
  if (len < LOG_BLOB_HEADER_SIZE || src[0] != LOG_MAGIC_0 || src[1] != LOG_MAGIC_1 || src[2] != LOG_VERSION) {
    return false;
  }
  int count = src[3];
  if (count > _log_capacity || len < LOG_BLOB_HEADER_SIZE + (size_t)count * LOG_BLOB_ENTRY_SIZE) {
    return false;
  }
  for (int i = 0; i < count; i++) {   // check everything before touching the log
    const uint8_t* record = &src[LOG_BLOB_HEADER_SIZE + (size_t)i * LOG_BLOB_ENTRY_SIZE];
    const uint8_t* label = &record[LOG_LABEL_OFFSET];
    if (record[0] > TRACK_NETWORK || label[0] == 0 || label[LOG_LABEL_SIZE - 1] != 0) {
      return false;
    }
    for (size_t k = 0; k < LOG_LABEL_SIZE && label[k] != 0; k++) {
      if (label[k] < 0x20 || label[k] >= 0x7F) {
        return false;   // labels are identifiers and network names as shown: printable ASCII
      }
    }
  }

  memset(_log, 0, sizeof(LogEntry) * (size_t)_log_capacity);
  for (int i = 0; i < _capacity; i++) {
    _tracks[i].log_serial = 0;
  }
  for (int i = 0; i < count; i++) {
    const uint8_t* record = &src[LOG_BLOB_HEADER_SIZE + (size_t)i * LOG_BLOB_ENTRY_SIZE];
    LogEntry& entry = _log[i];
    entry.serial = (uint16_t)(i + 1);
    entry.restored = true;
    entry.kind = record[0];
    entry.seen_via = record[1];
    entry.closest_known = (record[2] & LOG_FLAG_CLOSEST_KNOWN) != 0;
    entry.first_epoch = getU32(&record[4]);
    entry.duration_secs = getU32(&record[8]);
    entry.closest_m = (float)getU32(&record[12]);
    strncpy(entry.label, (const char*)&record[LOG_LABEL_OFFSET], sizeof(entry.label) - 1);
  }
  _next_serial = (uint16_t)(count + 1);
  return true;
}

/* --------------------------------------- texts --------------------------------------- */

static void formatAddress(const uint8_t* address, char* dest, size_t dest_size) {
  snprintf(dest, dest_size, "%02X:%02X:%02X:%02X:%02X:%02X", address[0], address[1], address[2], address[3],
           address[4], address[5]);
}

void trackLabel(const Track& track, char* dest, size_t dest_size) {
  if (track.kind == TRACK_NETWORK) {
    if (track.network_name[0]) {
      snprintf(dest, dest_size, "\"%s\"", track.network_name);
    } else {
      char address[18];
      formatAddress(track.addresses[0], address, sizeof(address));
      snprintf(dest, dest_size, "hidden %s", address);
    }
    return;
  }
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

// "310 m NE (42°)": the compass point to grasp it at a glance, the degrees to be exact.
// The degree sign is UTF-8, two bytes; the display, which has no such character, gets
// "deg" instead (see MyMesh::deliverCmdChannelText).
static bool formatBearing(const Position& own, int32_t lat_e7, int32_t lon_e7, char* dest, size_t dest_size) {
  Distance distance = distanceTo(own, lat_e7, lon_e7);
  if (!distance.valid) {
    return false;
  }
  char meters[16];
  formatDistance(distance.meters, meters, sizeof(meters));
  snprintf(dest, dest_size, "%s %s (%u\xC2\xB0)", meters, compassPoint(distance.bearing_deg),
           (unsigned)distance.bearing_deg);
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
  size_t used = appendText(text, sizeof(text), 0, "drone %s,%s%s%s", lat, lon, height[0] ? " " : "", height);
  if (location.speed_valid) {
    used = appendText(text, sizeof(text), used, ", %.1f m/s", (double)location.speed_mps);
  }
  if (with_course && location.direction_valid) {
    appendText(text, sizeof(text), used, ", %u deg", (unsigned)location.direction_deg);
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
  if (track.kind == TRACK_NETWORK) {
    if (track.network_name[0]) {
      reply.printf("POSSIBLE DRONE: WiFi %s (%s) rssi %d", label, track.match_label, (int)track.rssi);
    } else {
      char address[18];
      formatAddress(track.addresses[0], address, sizeof(address));
      reply.printf("POSSIBLE DRONE: hidden WiFi %s (%s) rssi %d", address, track.match_label, (int)track.rssi);
    }
    return;
  }
  reply.printf("DRONE %s (%s) rssi %d", label, seenViaName(track.seen_via), (int)track.rssi);
  if (track.has_location && track.location.position_valid) {
    addDronePositionLine(track, false, reply);
  }
  addRelativeLine(track, own, reply);
}

void describeUpdate(const Track& track, const Position& own, cmdch::Reply& reply) {
  char label[2 * rid::ID_SIZE + 1];
  trackLabel(track, label, sizeof(label));

  if (track.kind == TRACK_NETWORK) {
    char tracked_for[16];
    formatDuration((track.last_seen - track.first_seen) / 1000, tracked_for, sizeof(tracked_for));
    reply.printf("POSSIBLE DRONE %s: rssi %d (was %d), %s", label, (int)track.rssi, (int)track.reported_rssi,
                 tracked_for);
    return;
  }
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
  if (track.kind == TRACK_NETWORK) {
    reply.printf("POSSIBLE DRONE %s lost after %s, strongest rssi %d", label, tracked_for,
                 (int)track.strongest_rssi);
    return;
  }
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

  if (track.kind == TRACK_NETWORK) {
    char quiet[24] = "";
    if (track.quiet && (int32_t)(track.quiet_until - now) > 0) {   // back soon after "lost": no alerts yet
      char left[16];
      formatDuration((track.quiet_until - now) / 1000, left, sizeof(left));
      snprintf(quiet, sizeof(quiet), ", quiet %s", left);
    }
    reply.printf("%d. possible %s (%s) rssi %d, %s ago%s", number, label, track.match_label, (int)track.rssi, age,
                 quiet);
    return;
  }

  // "180 m E, height 60 m, " - each part only when it is known
  char where[72] = "";
  if (track.has_location && track.location.position_valid) {
    char relative[32];
    char height[24];
    formatHeight(track.location, height, sizeof(height));
    size_t used = 0;
    if (formatBearing(own, track.location.lat_e7, track.location.lon_e7, relative, sizeof(relative))) {
      used = appendText(where, sizeof(where), used, "%s, ", relative);
    }
    if (height[0]) {
      appendText(where, sizeof(where), used, "%s, ", height);
    }
  }
  reply.printf("%d. %s %srssi %d, %s ago", number, label, where, (int)track.rssi, age);
}

static void describeNetworkDetails(const Track& track, uint32_t now, cmdch::Reply& reply) {
  char address[18];
  formatAddress(track.addresses[0], address, sizeof(address));
  if (track.network_name[0]) {
    reply.printf("possible drone: WiFi \"%s\" (%s)", track.network_name, track.match_label);
  } else {
    reply.printf("possible drone: hidden WiFi (%s)", track.match_label);
  }
  reply.printf("%s ch %u, rssi %d, strongest %d", address, (unsigned)track.channel, (int)track.rssi,
               (int)track.strongest_rssi);

  char tracked_for[16];
  char age[16];
  formatDuration((track.last_seen - track.first_seen) / 1000, tracked_for, sizeof(tracked_for));
  formatDuration((now - track.last_seen) / 1000, age, sizeof(age));
  reply.printf("tracked %s, last %s ago", tracked_for, age);
}

void describeDetails(const Track& track, const Position& own, uint32_t now, cmdch::Reply& reply) {
  if (track.kind == TRACK_NETWORK) {
    describeNetworkDetails(track, now, reply);
    return;
  }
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

void describeLogLine(const LogEntry& entry, uint32_t now, uint32_t now_epoch, cmdch::Reply& reply) {
  char closest[32] = "";
  if (entry.closest_known) {
    char meters[16];
    formatDistance(entry.closest_m, meters, sizeof(meters));
    snprintf(closest, sizeof(closest), ", closest %s", meters);
  }
  const char* kind = entry.kind == TRACK_NETWORK ? "possible " : "";
  char age[16];
  char tracked_for[16];

  if (entry.restored) {
    // From before the last restart: its age is known only if the clock was set then and is set now.
    formatDuration(entry.duration_secs, tracked_for, sizeof(tracked_for));
    if (entry.first_epoch != 0 && now_epoch >= entry.first_epoch) {
      formatDuration(now_epoch - entry.first_epoch, age, sizeof(age));
      reply.printf("%s ago %s%s for %s%s", age, kind, entry.label, tracked_for, closest);
    } else {
      reply.printf("before restart: %s%s for %s%s", kind, entry.label, tracked_for, closest);
    }
    return;
  }

  formatDuration((now - entry.first_seen) / 1000, age, sizeof(age));
  formatDuration((entry.last_seen - entry.first_seen) / 1000, tracked_for, sizeof(tracked_for));
  if (entry.active) {
    reply.printf("%s ago %s%s, still here%s", age, kind, entry.label, closest);
  } else {
    reply.printf("%s ago %s%s for %s%s", age, kind, entry.label, tracked_for, closest);
  }
}

}  // namespace det
