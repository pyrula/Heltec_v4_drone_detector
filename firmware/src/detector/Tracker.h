#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../cmd_channel/CommandChannel.h"
#include "DronePatterns.h"
#include "RemoteId.h"
#include "ScanBackend.h"

// Keeps track of the drones currently heard and of past detections.
//
// A drone is usually heard through several transmitters at once (its WiFi and its
// Bluetooth radio have different addresses), and over Bluetooth its identifier and
// its position arrive in separate frames. The tracker puts those pieces together:
// frames from a known address go to that drone, and two pictures that turn out to
// carry the same identifier are merged into one.
//
// Besides drones that identify themselves (Remote ID), it tracks "possible drones":
// WiFi networks whose name or maker is typical for a drone. Those have no position;
// the signal strength is all there is to report.
//
// No hardware dependencies. The tables live in memory handed in by the owner, so on
// the ESP32 they can be placed in external RAM.

namespace det {

// The first alert should say as much as possible, but Bluetooth delivers the identifier,
// the position and the pilot's position in separate frames. So it waits a little:
const uint32_t ANNOUNCE_COMPLETE_MILLIS = 2000;  // identifier and position known: wait for the pilot's position
const uint32_t ANNOUNCE_WITH_ID_MILLIS = 3000;   // identifier known: wait this long for a position
const uint32_t ANNOUNCE_ANYWAY_MILLIS = 6000;    // no identifier yet: report the drone anyway after this
const uint32_t LOST_AFTER_MILLIS = 90000;        // silence after which a drone counts as gone

// A possible drone that was reported lost is not reported again for this long, so a
// network at the edge of range cannot cause a series of alerts. It is still tracked
// and listed in the meantime, and reported when the time is over.
// Kept short on purpose: a drone that comes back after a battery change must not go
// unreported for long. Being silent for LOST_AFTER_MILLIS before "lost" already
// spaces the alerts of one network.
const uint32_t QUIET_AFTER_LOST_MILLIS = 60000;
const int QUIET_CAPACITY = 8;                    // networks remembered that way

const int MAX_TRACK_ADDRESSES = 2;
const int TRACK_CAPACITY = 8;
const int LOG_CAPACITY = 20;

struct Position {
  bool valid;
  int32_t lat_e7;
  int32_t lon_e7;
};

// Where the detector itself is: GPS, or the position set in the app.
class PositionSource {
public:
  virtual ~PositionSource() { }
  virtual Position ownPosition() = 0;
};

// The date and time, for log entries that have to make sense after a restart.
class TimeSource {
public:
  virtual ~TimeSource() { }
  // Seconds since 1970, or 0 while the clock has not been set (after a power cut it
  // starts from a made-up date until the app or the GPS sets it).
  virtual uint32_t epochSeconds() = 0;
};

enum SeenVia : uint8_t {
  SEEN_WIFI = 0x01,
  SEEN_BLE = 0x02,
};

enum TrackKind : uint8_t {
  TRACK_REMOTE_ID = 0,   // a drone that identifies itself
  TRACK_NETWORK,         // a WiFi network that looks like a drone's: a "possible drone"
};

enum TrackState : uint8_t {
  TRACK_FREE = 0,
  TRACK_NEW,         // heard, first alert not sent yet
  TRACK_ANNOUNCED,   // the user has been told about it
  TRACK_LOST,        // gone silent, "lost" alert not sent yet
};

struct Track {
  uint8_t state;
  uint8_t kind;                                  // TrackKind
  uint8_t seen_via;                              // SeenVia bits
  uint8_t address_count;
  uint8_t addresses[MAX_TRACK_ADDRESSES][6];
  int8_t rssi;                                   // of the latest frame
  uint8_t channel;                               // WiFi channel of the latest WiFi frame
  uint32_t first_seen;                           // millis
  uint32_t last_seen;
  uint32_t last_alert_at;
  bool heard_since_alert;
  uint16_t log_serial;                           // its entry in the detection log, 0 = none

  bool has_id;
  rid::BasicId id;
  bool has_location;
  rid::Location location;
  bool has_system;
  rid::System system;
  bool has_operator_id;
  rid::OperatorId operator_id;

  bool closest_known;
  float closest_m;                               // smallest distance to us so far

  // TRACK_NETWORK only. Its 'rssi' is smoothed over the latest frames, because
  // the change of the signal strength is the only hint of its movement.
  char network_name[MAX_NETWORK_NAME_LEN + 1];   // "" while the name is hidden
  uint8_t matched_by;                            // MatchedBy bits
  const char* match_label;                       // "DJI Tello", "maker DJI"
  int16_t rssi_x8;                               // the smoothed value in steps of 1/8 dBm
  int8_t strongest_rssi;
  int8_t reported_rssi;                          // what the previous alert said
  bool quiet;                                    // came back soon after "lost": no alerts ...
  uint32_t quiet_until;                          // ... before this time
};

struct LogEntry {
  uint16_t serial;                               // 0 = unused; counts up with every detection
  bool active;                                   // still being tracked
  bool restored;                                 // read back from flash: from before the last restart
  uint8_t kind;                                  // TrackKind
  uint8_t seen_via;
  uint32_t first_seen;                           // millis; meaningless in a restored entry
  uint32_t last_seen;
  uint32_t first_epoch;                          // when it was first heard, seconds since 1970; 0 = clock was not set
  uint32_t duration_secs;                        // restored entry: how long it had been tracked
  bool closest_known;
  float closest_m;
  char label[2 * rid::ID_SIZE + 1];
};

// The log as it is kept in flash: a header and one fixed-size record per entry.
const size_t LOG_BLOB_HEADER_SIZE = 4;
const size_t LOG_BLOB_ENTRY_SIZE = 56;
const size_t LOG_BLOB_MAX_SIZE = LOG_BLOB_HEADER_SIZE + LOG_CAPACITY * LOG_BLOB_ENTRY_SIZE;

struct Distance {
  bool valid;
  float meters;
  uint16_t bearing_deg;                          // from us to the target, 0 = north
};

Distance distanceTo(const Position& from, int32_t lat_e7, int32_t lon_e7);
const char* compassPoint(uint16_t bearing_deg);                         // "N", "NE", "E", ...
void formatDistance(float meters, char* dest, size_t dest_size);        // "84 m", "310 m", "1.2 km"
void formatDuration(uint32_t seconds, char* dest, size_t dest_size);    // "45s", "12m 05s", "3h 07m", "2d 04h"
// Degrees * 10^7 with 5 decimals (about 1 m), e.g. "52.22968" or "-70.64827"
void formatCoordinate(int32_t value_e7, char* dest, size_t dest_size);

// For texts put together piece by piece: adds formatted text at dest[used] and returns
// the new length. It never writes past the buffer: what does not fit is cut off, and the
// text always ends properly. Start with used = 0.
size_t appendText(char* dest, size_t dest_size, size_t used, const char* format, ...)
    __attribute__((format(printf, 4, 5)));

class Tracker {
public:
  Tracker(Track* tracks, int capacity, LogEntry* log, int log_capacity);

  void clear();          // forget the tracked drones (their log entries are closed), keep the log
  void clearLog();

  // Takes in one decoded frame. Returns the drone it belongs to, or NULL when the table
  // is full and this transmitter is weaker than every tracked one.
  Track* update(const Frame& frame, const rid::Report& report, uint32_t now, const Position& own);

  // Takes in one frame of a network that matched a drone pattern. Returns its track;
  // the track of the Remote ID drone when that transmitter is already known as one;
  // or NULL when the table is full. A possible drone never displaces a Remote ID drone.
  Track* updateNetwork(const Frame& frame, const Network& network, const DroneMatch& match, uint32_t now);
  void dropNetworks();   // forget the possible drones without a word

  int capacity() const { return _capacity; }
  Track& at(int index) { return _tracks[index]; }
  const Track& at(int index) const { return _tracks[index]; }
  int visibleCount() const;                      // drones heard recently (not yet counted as lost)
  int visibleCount(uint8_t kind) const;          // ... of one TrackKind
  const Track* visible(int number) const;        // 1-based, in table order; NULL if there is no such drone

  bool readyToAnnounce(const Track& track, uint32_t now) const;
  // 'now_epoch': the date and time, 0 when the clock is not set.
  void markAnnounced(Track& track, uint32_t now, uint32_t now_epoch = 0);
  void markUpdated(Track& track, uint32_t now);  // an update alert went out
  bool hasGoneSilent(const Track& track, uint32_t now) const;
  void release(Track& track);                    // drone gone: close its log entry, free the slot
  void releaseLost(Track& track, uint32_t now);  // the same after its "lost" alert went out
  uint32_t quietMillisLeft(const Track& track, uint32_t now) const;   // 0 = alerts are not held back

  int logCount() const;
  const LogEntry* logEntry(int age_rank) const;  // 0 = newest

  // Counts up whenever the log changes in a way worth keeping: a detection added,
  // reported again, ended, or the log cleared.
  uint32_t logRevision() const { return _log_revision; }

  // The log for flash, oldest entry first. Returns the number of bytes written to
  // 'dest', which must hold LOG_BLOB_MAX_SIZE.
  size_t exportLog(uint8_t* dest, uint32_t now, uint32_t now_epoch) const;
  // Replaces the log with a saved one; its entries count as ended. False, and nothing
  // changed, when the data is damaged.
  bool importLog(const uint8_t* src, size_t len);

  uint32_t ignoredFrames() const { return _ignored_frames; }   // table full, transmitter too weak
  uint32_t evictedTracks() const { return _evicted_tracks; }   // dropped to make room for a stronger one

private:
  Track* findByAddress(const uint8_t* address);
  Track* findById(const rid::BasicId& id, const Track* except);
  Track* allocate(int8_t rssi, uint8_t kind);
  void addAddress(Track& track, const uint8_t* address);
  void merge(Track& from, Track& into);
  LogEntry* logEntryOf(const Track& track);
  void syncLog(const Track& track);

  Track* _tracks;
  int _capacity;
  LogEntry* _log;
  int _log_capacity;
  uint16_t _next_serial;
  uint32_t _log_revision;
  uint32_t _ignored_frames;
  uint32_t _evicted_tracks;

  struct QuietNetwork {   // a possible drone that was reported lost a short while ago
    bool used;
    uint8_t address[6];
    uint32_t until;
  };
  QuietNetwork _quiet[QUIET_CAPACITY];
};

// What to call a drone: its identifier, or "noID-" plus the end of its address.
// A possible drone: its network name in quotes, or "hidden" plus its address.
void trackLabel(const Track& track, char* dest, size_t dest_size);

// Texts for the command channel. Each adds lines to 'reply'.
void describeNew(const Track& track, const Position& own, cmdch::Reply& reply);
void describeUpdate(const Track& track, const Position& own, cmdch::Reply& reply);
void describeLost(const Track& track, cmdch::Reply& reply);
void describeListLine(const Track& track, int number, const Position& own, uint32_t now, cmdch::Reply& reply);
void describeDetails(const Track& track, const Position& own, uint32_t now, cmdch::Reply& reply);
void describeLogLine(const LogEntry& entry, uint32_t now, uint32_t now_epoch, cmdch::Reply& reply);

}  // namespace det
