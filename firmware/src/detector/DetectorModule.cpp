#include "DetectorModule.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "RemoteIdSamples.h"
#include "TimeText.h"
#include "TimeZone.h"

namespace det {

/* ---------------------------------- settings ---------------------------------- */

static const uint8_t SETTINGS_MAGIC_0 = 'D';
static const uint8_t SETTINGS_MAGIC_1 = 'T';
static const uint8_t SETTINGS_VERSION = 3;   // 1: no update interval; 2: no "possible drone" switch

static const uint8_t FLAG_AUTOSTART = 0x01;
static const uint8_t FLAG_WIFI = 0x02;
static const uint8_t FLAG_BLE = 0x04;
static const uint8_t FLAG_POSSIBLE = 0x08;

void encodeSettings(const Settings& src, uint8_t dest[SETTINGS_BLOB_SIZE]) {
  memset(dest, 0, SETTINGS_BLOB_SIZE);
  dest[0] = SETTINGS_MAGIC_0;
  dest[1] = SETTINGS_MAGIC_1;
  dest[2] = SETTINGS_VERSION;
  dest[3] = (src.autostart ? FLAG_AUTOSTART : 0) | (src.wifi_enabled ? FLAG_WIFI : 0) |
            (src.ble_enabled ? FLAG_BLE : 0) | (src.possible_enabled ? FLAG_POSSIBLE : 0);
  dest[4] = (uint8_t)(src.update_secs & 0xFF);
  dest[5] = (uint8_t)(src.update_secs >> 8);
}

bool decodeSettings(const uint8_t* src, size_t len, Settings& dest) {
  if (len < SETTINGS_BLOB_SIZE || src[0] != SETTINGS_MAGIC_0 || src[1] != SETTINGS_MAGIC_1) {
    return false;
  }
  uint8_t version = src[2];
  if (version < 1 || version > SETTINGS_VERSION) {
    return false;
  }
  uint8_t flags = src[3];
  if ((flags & (FLAG_WIFI | FLAG_BLE)) == 0) {   // both radios off makes no sense: damaged
    return false;
  }
  uint16_t update_secs = DEFAULT_UPDATE_SECS;
  if (version >= 2) {
    update_secs = (uint16_t)(src[4] | (src[5] << 8));
    if (update_secs != 0 && (update_secs < MIN_UPDATE_SECS || update_secs > MAX_UPDATE_SECS)) {
      return false;
    }
  }
  dest.autostart = (flags & FLAG_AUTOSTART) != 0;
  dest.wifi_enabled = (flags & FLAG_WIFI) != 0;
  dest.ble_enabled = (flags & FLAG_BLE) != 0;
  dest.update_secs = update_secs;
  dest.possible_enabled = version < 3 || (flags & FLAG_POSSIBLE) != 0;   // older files: the default, on
  return true;
}

static const uint8_t IGNORE_MAGIC_0 = 'D';
static const uint8_t IGNORE_MAGIC_1 = 'I';
static const uint8_t IGNORE_VERSION = 1;
static const size_t IGNORE_ENTRY_SIZE = 6 + IGNORED_NAME_SIZE;

void encodeIgnoreList(const IgnoreList& src, uint8_t dest[IGNORE_BLOB_SIZE]) {
  memset(dest, 0, IGNORE_BLOB_SIZE);
  dest[0] = IGNORE_MAGIC_0;
  dest[1] = IGNORE_MAGIC_1;
  dest[2] = IGNORE_VERSION;
  dest[3] = src.count;
  for (int i = 0; i < src.count && i < IGNORE_CAPACITY; i++) {
    uint8_t* entry = &dest[4 + i * IGNORE_ENTRY_SIZE];
    memcpy(entry, src.entries[i].address, 6);
    strncpy((char*)&entry[6], src.entries[i].name, IGNORED_NAME_SIZE - 1);
  }
}

bool decodeIgnoreList(const uint8_t* src, size_t len, IgnoreList& dest) {
  if (len < IGNORE_BLOB_SIZE || src[0] != IGNORE_MAGIC_0 || src[1] != IGNORE_MAGIC_1 || src[2] != IGNORE_VERSION ||
      src[3] > IGNORE_CAPACITY) {
    return false;
  }
  for (int i = 0; i < src[3]; i++) {
    const uint8_t* name = &src[4 + i * IGNORE_ENTRY_SIZE + 6];
    if (name[IGNORED_NAME_SIZE - 1] != 0) {
      return false;   // a name without an end
    }
    for (size_t k = 0; k < IGNORED_NAME_SIZE && name[k] != 0; k++) {
      if (name[k] < 0x20 || name[k] >= 0x7F) {
        return false;   // names are stored as they are shown: printable ASCII only
      }
    }
  }
  dest.count = src[3];
  for (int i = 0; i < dest.count; i++) {
    const uint8_t* entry = &src[4 + i * IGNORE_ENTRY_SIZE];
    memcpy(dest.entries[i].address, entry, 6);
    memcpy(dest.entries[i].name, &entry[6], IGNORED_NAME_SIZE);
  }
  return true;
}

/* ----------------------------------- helpers ----------------------------------- */

static const char STORAGE_DAMAGED_NOTE[] = "storage: a damaged file was ignored";

static const char* onOff(bool value) {
  return value ? "on" : "off";
}

// At most 5 characters: "9999", "4200k", "4294M"
static void formatCount(uint32_t count, char* dest, size_t dest_size) {
  if (count < 10000) {
    snprintf(dest, dest_size, "%u", (unsigned)count);
  } else if (count < 10000000) {
    snprintf(dest, dest_size, "%uk", (unsigned)(count / 1000));
  } else {
    snprintf(dest, dest_size, "%uM", (unsigned)(count / 1000000));
  }
}

// Splits "word rest" in place. Returns the rest ("" when there is none).
static char* splitWord(char* text) {
  char* rest = text;
  while (*rest && *rest != ' ' && *rest != '\t') {
    if (*rest >= 'A' && *rest <= 'Z') {
      *rest += 'a' - 'A';
    }
    rest++;
  }
  if (*rest) {
    *rest++ = 0;
    while (*rest == ' ' || *rest == '\t') {
      rest++;
    }
  }
  return rest;
}

// "on" -> 1, "off" -> 0, anything else -> -1
static int parseOnOff(const char* word) {
  if (strcmp(word, "on") == 0) {
    return 1;
  }
  if (strcmp(word, "off") == 0) {
    return 0;
  }
  return -1;
}

// A whole number and nothing else; -1 otherwise.
static long parseNumber(const char* word) {
  if (*word == 0) {
    return -1;
  }
  char* end;
  long value = strtol(word, &end, 10);
  return *end == 0 ? value : -1;
}

/* -------------------------------- DetectorModule -------------------------------- */

DetectorModule::DetectorModule(ScanBackend& backend, SettingsStore& store, Tracker& tracker, PositionSource& position,
                               TimeSource& clock)
    : _backend(backend), _store(store), _tracker(tracker), _position(position), _clock(clock), _running(false),
      _wifi_active(false), _ble_active(false), _now(0), _started_at(0), _first_loop_done(false),
      _autostart_pending(false), _autostart_at(0), _rate_sample_at(0), _wifi_rate(0), _ble_rate(0),
      _rid_decoded(0), _rid_rejected(0), _alerts_sent(0), _stats(NULL),
      _stats_save_millis(STATS_SAVE_MILLIS), _totals_changed(false), _totals_saved_at(0),
      _totals_save_failed(false), _counted_at(0), _counted_millis(0), _rid_decoded_counted(0),
      _rid_rejected_counted(0), _events(NULL), _budget(&_own_budget), _wanted(false), _paused(false), _resumed(false),
      _start_delay(AUTOSTART_DELAY_MILLIS) {
  memset(_totals, 0, sizeof(_totals));
  _since.begin(0, 0);
  memset(_ignored.entries, 0, sizeof(_ignored.entries));
  memset(&_frame, 0, sizeof(_frame));
}

void DetectorModule::begin() {
  _store.load(_settings);   // defaults stay when nothing valid is stored
  _store.loadIgnoreList(_ignored);
  _autostart_pending = _settings.autostart;
  _wanted = _settings.autostart;
  loadTotals();
}

void DetectorModule::pause() {
  if (_paused) {
    return;
  }
  _autostart_pending = false;
  if (_running) {
    stop("the work moved to the other board");
  }
  if (_totals_changed) {
    saveTotals();   // (stop() has written them when it ran: this is for a reset while off)
  }
  _paused = true;
}

void DetectorModule::resume(bool work) {
  if (_running) {
    stop("detection restarted");   // (not paused before: start afresh all the same)
  }
  _paused = false;

  // Everything that came from the files is read again: the other board may have changed it.
  _store.reopen();
  if (_stats != NULL) {
    _stats->reopen();
  }
  _settings = Settings();
  _ignored.count = 0;
  memset(_ignored.entries, 0, sizeof(_ignored.entries));
  _tracker.clear();
  begin();

  _wanted = work;
  _autostart_pending = work;
  _resumed = true;
  _start_delay = RESUME_DELAY_MILLIS;
  _first_loop_done = false;   // the delay counts from the next loop() pass
}

bool DetectorModule::describeState(char* text, size_t size) const {
  if (_paused) {
    return false;   // the work is on the detector unit, which tells its state itself
  }
  snprintf(text, size, "det %s", _running ? "ON" : "OFF");
  return true;
}

void DetectorModule::help(cmdch::Reply& reply) {
  reply.line("det - detection state; det on|off");
  reply.line("det list [n] - drones heard now");
  reply.line("det log [n|day|clear] - past detections, kept in flash");
  reply.line("det stats [reset] - counters since the last reset");
  reply.line("det autostart on|off; det update <s>|off");
  reply.line("det possible on|off - WiFi that looks like a drone");
  reply.line("det ignore [n|clear] - possible drones not to report");
  reply.line("det selftest - check decoder and alert");
}

const char* DetectorModule::saveNote() {
  return _store.save(_settings) ? "" : " (NOT saved: storage error)";
}

bool DetectorModule::start() {
  _wifi_active = _settings.wifi_enabled && _backend.startWifi();
  _ble_active = _settings.ble_enabled && _backend.startBle();
  _running = _wifi_active || _ble_active;
  if (_running) {
    _started_at = _now;
    _rate_sample_at = _now;
    _backend.readCounters(_rate_previous);
    _wifi_rate = 0;
    _ble_rate = 0;
    countSince(_now);
  }
  return _running;
}

void DetectorModule::stop(const char* reason) {
  if (_running) {
    logStopped(reason, false);
    addToTotals();
    saveTotals();   // the other board, or the next start, goes on from here
  }
  if (_wifi_active) {
    _backend.stopWifi();
  }
  if (_ble_active) {
    _backend.stopBle();
  }
  _wifi_active = false;
  _ble_active = false;
  _running = false;
  _tracker.clear();   // nothing is "lost": we stopped listening ourselves
}

// One line saying what is listening and, for a radio that is not, why.
void DetectorModule::describeStart(char* dest, size_t dest_size) const {
  char wifi[96];
  char ble[96];
  if (_wifi_active) {
    strcpy(wifi, "wifi scanning");
  } else if (!_settings.wifi_enabled) {
    strcpy(wifi, "wifi off");
  } else {
    snprintf(wifi, sizeof(wifi), "wifi unavailable (%s)", _backend.wifiError());
  }
  if (_ble_active) {
    strcpy(ble, "ble scanning");
  } else if (!_settings.ble_enabled) {
    strcpy(ble, "ble off");
  } else {
    snprintf(ble, sizeof(ble), "ble unavailable (%s)", _backend.bleError());
  }
  snprintf(dest, dest_size, "%s, %s", wifi, ble);
}

void DetectorModule::showStatus(cmdch::Reply& reply) {
  if (!_running) {
    reply.printf("detect OFF, autostart %s", onOff(_settings.autostart));
    const char* possible = _settings.possible_enabled ? "" : " | possible off";
    if (_settings.update_secs > 0) {
      reply.printf("radios: wifi %s, ble %s | updates: %u s%s", onOff(_settings.wifi_enabled),
                   onOff(_settings.ble_enabled), (unsigned)_settings.update_secs, possible);
    } else {
      reply.printf("radios: wifi %s, ble %s | updates: off%s", onOff(_settings.wifi_enabled),
                   onOff(_settings.ble_enabled), possible);
    }
    if (_store.damagedDataFound()) {
      reply.line(STORAGE_DAMAGED_NOTE);
    }
    return;
  }

  char running_for[16];
  formatDuration((_now - _started_at) / 1000, running_for, sizeof(running_for));
  reply.printf("detect ON, autostart %s, running %s", onOff(_settings.autostart), running_for);

  // The counts are those since the last 'det stats reset', over restarts and both boards.
  addToTotals();
  char counting[96];
  describeCounting(counting, sizeof(counting));
  reply.line(counting);

  ScanCounters counters;
  _backend.readCounters(counters);

  if (_wifi_active) {
    reply.printf("wifi: %u frames, %u beacons, %u/s", (unsigned)_totals[TOTAL_WIFI_FRAMES],
                 (unsigned)_totals[TOTAL_WIFI_BEACONS], (unsigned)_wifi_rate);
    if (counters.wifi_5ghz || _totals[TOTAL_WIFI_5GHZ] > 0) {   // how much of that came from 5 GHz
      reply.printf("wifi 5 GHz: %u frames", (unsigned)_totals[TOTAL_WIFI_5GHZ]);
    }
  } else if (!_settings.wifi_enabled) {
    reply.line("wifi: off");
  } else {
    reply.printf("wifi: unavailable (%s)", _backend.wifiError());
  }

  if (_ble_active && _backend.bleError()[0] == 0) {
    reply.printf("ble: %u adverts, %u/s", (unsigned)_totals[TOTAL_BLE_ADVERTS], (unsigned)_ble_rate);
  } else if (!_settings.ble_enabled) {
    reply.line("ble: off");
  } else {
    reply.printf("ble: unavailable (%s)", _backend.bleError());
  }

  reply.printf("rid: %u decoded, %u rejected", (unsigned)_totals[TOTAL_RID_DECODED],
               (unsigned)_totals[TOTAL_RID_REJECTED]);
  int drones = _tracker.visibleCount(TRACK_REMOTE_ID);
  int possible = _tracker.visibleCount(TRACK_NETWORK);
  char now_text[48];
  size_t used = appendText(now_text, sizeof(now_text), 0, "now: %d %s", drones, drones == 1 ? "drone" : "drones");
  if (!_settings.possible_enabled) {
    appendText(now_text, sizeof(now_text), used, " (possible off)");
  } else if (possible > 0) {
    appendText(now_text, sizeof(now_text), used, ", %d possible", possible);
  }
  reply.printf("%s | alerts: %u", now_text, (unsigned)_totals[TOTAL_ALERTS]);

  // How full the queue between the radio and the main loop has been: the firmware's own
  // pauses (it rewrites its contact file in the main loop) show up here.
  if (counters.queue_capacity > 0 && counters.dropped_frames > 0) {
    reply.printf("queue: peak %u of %u, dropped %u frames", (unsigned)counters.queue_peak,
                 (unsigned)counters.queue_capacity, (unsigned)counters.dropped_frames);
  } else if (counters.queue_capacity > 0) {
    reply.printf("queue: peak %u of %u", (unsigned)counters.queue_peak, (unsigned)counters.queue_capacity);
  } else if (counters.dropped_frames > 0) {
    reply.printf("dropped: %u frames", (unsigned)counters.dropped_frames);
  }
  if (_tracker.ignoredFrames() > 0) {
    reply.printf("table full: %u frames ignored", (unsigned)_tracker.ignoredFrames());
  }
  if (_totals_save_failed) {
    reply.line("counters NOT saved: storage error");
  }
  if (_store.damagedDataFound()) {
    reply.line(STORAGE_DAMAGED_NOTE);
  }
}

void DetectorModule::showChannels(cmdch::Reply& reply) {
  if (!_wifi_active) {
    reply.line("WiFi scan is not running");
    return;
  }
  ScanCounters counters;
  _backend.readCounters(counters);

  char text[160];
  size_t used = appendText(text, sizeof(text), 0, "wifi frames by channel:");
  for (int i = 0; i < WIFI_CHANNEL_COUNT; i++) {   // longest result is 131 characters
    char count[8];
    formatCount(counters.wifi_per_channel[i], count, sizeof(count));
    used = appendText(text, sizeof(text), used, " %d:%s", i + 1, count);
  }
  reply.line(text);
}

void DetectorModule::showList(const char* argument, cmdch::Reply& reply) {
  Position own = _position.ownPosition();

  if (*argument) {   // details of one drone
    long number = parseNumber(argument);
    const Track* track = number > 0 ? _tracker.visible((int)number) : NULL;
    if (track == NULL) {
      reply.printf("No drone number %s (see 'det list')", argument);
    } else {
      describeDetails(*track, own, _now, reply);
    }
    return;
  }

  int count = _tracker.visibleCount();
  if (count == 0) {
    reply.line(_running ? "No drones heard now" : "No drones: detection is OFF");
    return;
  }
  for (int number = 1; number <= count; number++) {
    describeListLine(*_tracker.visible(number), number, own, _now, reply);
  }
}

void DetectorModule::setRadio(bool is_wifi, bool enable, cmdch::Reply& reply) {
  bool& setting = is_wifi ? _settings.wifi_enabled : _settings.ble_enabled;
  bool other = is_wifi ? _settings.ble_enabled : _settings.wifi_enabled;
  const char* radio = is_wifi ? "wifi" : "ble";

  if (!enable && !other) {
    reply.line("At least one of wifi/ble must stay on. Use 'det off' to stop.");
    return;
  }
  setting = enable;
  const char* note = saveNote();

  if (_running) {   // apply right away
    bool& active = is_wifi ? _wifi_active : _ble_active;
    if (enable && !active) {
      active = is_wifi ? _backend.startWifi() : _backend.startBle();
    } else if (!enable && active) {
      if (is_wifi) {
        _backend.stopWifi();
      } else {
        _backend.stopBle();
      }
      active = false;
    }
    char state[200];
    describeStart(state, sizeof(state));
    reply.printf("%s %s%s. Now: %s", radio, onOff(enable), note, state);
  } else {
    reply.printf("%s %s%s", radio, onOff(enable), note);
  }
}

void DetectorModule::setUpdate(const char* value, cmdch::Reply& reply) {
  if (strcmp(value, "off") == 0) {
    _settings.update_secs = 0;
    reply.printf("Updates off%s", saveNote());
    return;
  }
  long seconds = parseNumber(value);
  if (seconds < MIN_UPDATE_SECS || seconds > MAX_UPDATE_SECS) {
    reply.printf("Usage: det update <%d-%d seconds>|off", MIN_UPDATE_SECS, MAX_UPDATE_SECS);
    return;
  }
  _settings.update_secs = (uint16_t)seconds;
  reply.printf("Updates every %u s%s", (unsigned)_settings.update_secs, saveNote());
}

void DetectorModule::setPossible(bool enable, cmdch::Reply& reply) {
  _settings.possible_enabled = enable;
  if (!enable) {
    logStopped("possible drones off", true);
    _tracker.dropNetworks();   // no "lost" alerts for what we stop looking at ourselves
  }
  reply.printf("Possible-drone alerts %s%s", onOff(enable), saveNote());
}

bool DetectorModule::isIgnored(const uint8_t* address) const {
  for (int i = 0; i < _ignored.count; i++) {
    if (memcmp(_ignored.entries[i].address, address, 6) == 0) {
      return true;
    }
  }
  return false;
}

// "det ignore": show the list; "det ignore clear": empty it; "det ignore <n>": add
// possible drone number n of 'det list'.
void DetectorModule::ignoreCommand(const char* argument, cmdch::Reply& reply) {
  if (*argument == 0) {
    if (_ignored.count == 0) {
      reply.line("Ignore list is empty");
      return;
    }
    for (int i = 0; i < _ignored.count; i++) {
      const IgnoredNetwork& entry = _ignored.entries[i];
      const uint8_t* a = entry.address;
      if (entry.name[0]) {
        reply.printf("%d. \"%s\" %02X:%02X:%02X:%02X:%02X:%02X", i + 1, entry.name, a[0], a[1], a[2], a[3], a[4], a[5]);
      } else {
        reply.printf("%d. hidden %02X:%02X:%02X:%02X:%02X:%02X", i + 1, a[0], a[1], a[2], a[3], a[4], a[5]);
      }
    }
    return;
  }

  if (strcmp(argument, "clear") == 0) {
    _ignored.count = 0;
    reply.printf("Ignore list cleared%s", _store.saveIgnoreList(_ignored) ? "" : " (NOT saved: storage error)");
    return;
  }

  long number = parseNumber(argument);
  const Track* track = number > 0 ? _tracker.visible((int)number) : NULL;
  if (track == NULL) {
    reply.printf("No drone number %s (see 'det list')", argument);
    return;
  }
  if (track->kind != TRACK_NETWORK) {
    reply.line("Only a possible drone can be ignored, not one with Remote ID");
    return;
  }
  if (_ignored.count >= IGNORE_CAPACITY) {
    reply.printf("Ignore list is full (%d). Use 'det ignore clear'", IGNORE_CAPACITY);
    return;
  }

  IgnoredNetwork& entry = _ignored.entries[_ignored.count++];
  memcpy(entry.address, track->addresses[0], 6);
  strncpy(entry.name, track->network_name, sizeof(entry.name) - 1);
  entry.name[sizeof(entry.name) - 1] = 0;

  char label[2 * rid::ID_SIZE + 1];
  trackLabel(*track, label, sizeof(label));
  Track& ignored = _tracker.at((int)(track - &_tracker.at(0)));
  if (ignored.logged) {
    logLost(ignored);   // its end, as far as the log goes
  }
  _tracker.release(ignored);   // gone from the list, without a "lost" alert
  reply.printf("Ignoring %s from now on%s", label,
               _store.saveIgnoreList(_ignored) ? "" : " (NOT saved: storage error)");
}

/* ------------------------------ frames, tracking, alerts ------------------------------ */

// Decodes one frame and hands the result to a tracker. The same path serves the radio
// and the self-test.
Track* DetectorModule::feed(const Frame& frame, Tracker& tracker, uint32_t& decoded, uint32_t& rejected) {
  rid::Report report;
  rid::Result result = frame.transport == TRANSPORT_BLE
                           ? rid::decodeBleAdvertisement(frame.data, frame.len, report)
                           : rid::decodeWifiFrame(frame.data, frame.len, report);
  if (result == rid::MALFORMED) {
    rejected++;
    return NULL;
  }
  if (result != rid::DECODED) {
    // not Remote ID; it can still be a network that looks like a drone's
    bool look = frame.transport == TRANSPORT_WIFI && _settings.possible_enabled;
    return look ? feedNetwork(frame, tracker, true) : NULL;
  }
  decoded++;
  const uint8_t trackable = rid::HAS_BASIC_ID | rid::HAS_LOCATION | rid::HAS_SYSTEM | rid::HAS_OPERATOR_ID;
  if ((report.present & trackable) == 0) {
    return NULL;   // only free text or authentication data: nothing to track
  }
  if (&tracker == &_tracker) {
    // A possible drone that now identifies itself ends as such (the tracker reports it afresh
    // as a drone): that is its end in the log.
    for (int i = 0; i < tracker.capacity(); i++) {
      Track& track = tracker.at(i);
      if (track.state == TRACK_FREE || track.kind != TRACK_NETWORK || !track.logged) {
        continue;
      }
      for (int a = 0; a < track.address_count; a++) {
        if (memcmp(track.addresses[a], frame.address, 6) == 0) {
          char label[2 * rid::ID_SIZE + 1];
          char text[96];
          trackLabel(track, label, sizeof(label));
          snprintf(text, sizeof(text), "POSSIBLE DRONE %s is a drone with Remote ID", label);
          logEvent(evlog::EVENT_OVER, text, 0);
          track.logged = false;
          break;
        }
      }
    }
  }
  return tracker.update(frame, report, _now, _position.ownPosition());
}

// A WiFi frame without Remote ID: is it a network with a drone's name or maker?
// Any other network is forgotten here; nothing about it is kept.
Track* DetectorModule::feedNetwork(const Frame& frame, Tracker& tracker, bool use_ignore_list) {
  Network network;
  DroneMatch match;
  if (!readNetwork(frame.data, frame.len, network) || !heardOnOwnChannel(network, frame.channel) ||
      !matchDroneNetwork(network, match)) {
    return NULL;
  }
  if (use_ignore_list && isIgnored(network.address)) {
    return NULL;
  }
  return tracker.updateNetwork(frame, network, match, _now);
}

// At most ALERTS_PER_MINUTE alerts in any minute. Whoever is refused tries again later.
bool DetectorModule::allowAlert() {
  if (!_budget->allow(_now)) {
    return false;
  }
  _alerts_sent++;
  _totals[TOTAL_ALERTS]++;
  _totals_changed = true;
  return true;
}

void DetectorModule::driveAlerts(cmdch::CommandChannel& channel) {
  Position own = _position.ownPosition();

  for (int i = 0; i < _tracker.capacity(); i++) {
    Track& track = _tracker.at(i);

    if (track.state == TRACK_NEW) {
      if (_tracker.hasGoneSilent(track, _now)) {
        if (track.logged) {
          logLost(track);   // its beginning is in the log (the limit on alerts held it back): its end too
        }
        _tracker.release(track);   // gone before we could say anything useful about it
      } else if (_tracker.readyToAnnounce(track, _now)) {
        if (allowAlert()) {
          cmdch::Reply alert(channel.sink(), channel.maxMessageLen(), true);
          describeNew(track, own, alert);
          logBegin(track, own);
          _tracker.markAnnounced(track, _now);
        } else {
          logBegin(track, own);   // the limit on alerts holds it back; the log has it all the same
        }
      }
    } else if (track.state == TRACK_ANNOUNCED) {
      if (_tracker.hasGoneSilent(track, _now)) {
        track.state = TRACK_LOST;
      } else if (_settings.update_secs > 0 && track.heard_since_alert &&
                 _now - track.last_alert_at >= (uint32_t)_settings.update_secs * 1000 && allowAlert()) {
        cmdch::Reply alert(channel.sink(), channel.maxMessageLen(), true);
        describeUpdate(track, own, alert);
        _tracker.markUpdated(track, _now);
      }
    }

    if (track.state == TRACK_LOST && allowAlert()) {
      cmdch::Reply alert(channel.sink(), channel.maxMessageLen(), true);
      describeLost(track, alert);
      logLost(track);
      _tracker.releaseLost(track, _now);
    }
  }
}

/* -------------------------------------- the log -------------------------------------- */

namespace {

// Gathers what a Reply would send, all of it in one text, for the log.
class TextCapture : public cmdch::Sink {
public:
  TextCapture() : _len(0) { _text[0] = 0; }
  void deliver(const char* text, bool) override {
    size_t len = strlen(text);
    if (_len > 0 && _len < sizeof(_text) - 1) {
      _text[_len++] = '\n';
    }
    size_t room = sizeof(_text) - 1 - _len;
    if (len > room) {
      len = room;
    }
    memcpy(&_text[_len], text, len);
    _len += len;
    _text[_len] = 0;
  }
  const char* text() const { return _text; }

private:
  char _text[evlog::EVENT_TEXT_MAX + 1];
  size_t _len;
};

}  // namespace

void DetectorModule::logEvent(uint8_t kind, const char* text, uint32_t age_millis) {
  if (_events != NULL) {
    _events->record(kind, text, age_millis);
  }
}

// The first alert about a drone, once; dated to its first frame.
void DetectorModule::logBegin(Track& track, const Position& own) {
  if (track.logged) {
    return;
  }
  track.logged = true;
  if (_events == NULL) {
    return;
  }
  TextCapture capture;
  {
    cmdch::Reply text(capture, cmdch::MAX_MESSAGE_LEN);
    describeNew(track, own, text);
  }
  logEvent(evlog::EVENT_BEGINS, capture.text(), _now - track.first_seen);
}

// The note that it is gone; dated to its last frame.
void DetectorModule::logLost(const Track& track) {
  if (_events == NULL) {
    return;
  }
  TextCapture capture;
  {
    cmdch::Reply text(capture, cmdch::MAX_MESSAGE_LEN);
    describeLost(track, text);
  }
  logEvent(evlog::EVENT_OVER, capture.text(), _now - track.last_seen);
}

// Detection stops (or stops for possible drones): what is still heard is not followed further.
// What went silent already is gone, and logged so.
void DetectorModule::logStopped(const char* reason, bool networks_only) {
  if (_events == NULL) {
    return;
  }
  Position own = _position.ownPosition();
  for (int i = 0; i < _tracker.capacity(); i++) {
    Track& track = _tracker.at(i);
    if (track.state == TRACK_FREE || (networks_only && track.kind != TRACK_NETWORK)) {
      continue;
    }
    if (track.state == TRACK_LOST) {
      logLost(track);
      continue;
    }
    if (track.state == TRACK_NEW && !_tracker.readyToAnnounce(track, _now) && !track.logged) {
      continue;   // heard for a moment, not yet a detection
    }
    logBegin(track, own);
    TextCapture capture;
    {
      cmdch::Reply text(capture, cmdch::MAX_MESSAGE_LEN);
      describeUpdate(track, own, text);
    }
    char line[evlog::EVENT_TEXT_MAX + 1];
    snprintf(line, sizeof(line), "%s (not followed further: %s)", capture.text(), reason);
    logEvent(evlog::EVENT_INTERRUPTED, line, 0);
  }
}

/* ------------------------------ counters kept in flash ------------------------------ */

void DetectorModule::loadTotals() {
  bool stored = _stats != NULL && _stats->load(STATS_PART_DETECTOR, _totals, DETECTOR_TOTAL_COUNT);
  if (stored) {
    _since.epoch = _totals[TOTAL_SINCE];   // 0: began while the clock was not set; estimated once it is
    _since.pending = false;
    _totals_changed = false;
  } else {
    memset(_totals, 0, sizeof(_totals));
    _since.begin(_now, _clock.epochSeconds());
    _totals[TOTAL_SINCE] = _since.epoch;
    _totals_changed = _stats != NULL;
  }
  _totals_saved_at = _now;
  _totals_save_failed = false;
}

void DetectorModule::countSince(uint32_t now_millis) {
  _backend.readCounters(_counted);
  _counted_at = now_millis;
  _counted_millis = 0;
  _rid_decoded_counted = _rid_decoded;
  _rid_rejected_counted = _rid_rejected;
}

// What was counted since the last time goes into the totals. A counter that went back (the
// radio side started anew) gives nothing this time and is the new baseline.
void DetectorModule::addToTotals() {
  if (!_running) {
    return;
  }
  ScanCounters counters;
  _backend.readCounters(counters);
  struct Growth {
    DetectorTotal total;
    uint32_t now;
    uint32_t before;
    bool counts;   // the radio this is about listens for the detector (the other module may use it too)
  };
  const Growth growths[] = {
    { TOTAL_WIFI_FRAMES, counters.wifi_frames, _counted.wifi_frames, _wifi_active },
    { TOTAL_WIFI_BEACONS, counters.wifi_beacons, _counted.wifi_beacons, _wifi_active },
    { TOTAL_WIFI_5GHZ, counters.wifi_frames_5ghz, _counted.wifi_frames_5ghz, _wifi_active },
    { TOTAL_BLE_ADVERTS, counters.ble_adverts, _counted.ble_adverts, _ble_active },
    { TOTAL_RID_DECODED, _rid_decoded, _rid_decoded_counted, true },
    { TOTAL_RID_REJECTED, _rid_rejected, _rid_rejected_counted, true },
  };
  for (size_t i = 0; i < sizeof(growths) / sizeof(growths[0]); i++) {
    const Growth& growth = growths[i];
    if (growth.counts && growth.now > growth.before) {
      _totals[growth.total] += growth.now - growth.before;
      _totals_changed = true;
    }
  }
  uint32_t elapsed = _now - _counted_at + _counted_millis;
  if (elapsed >= 1000) {
    _totals[TOTAL_SECONDS] += elapsed / 1000;
    _totals_changed = true;
  }
  _counted_millis = elapsed % 1000;
  _counted = counters;
  _counted_at = _now;
  _rid_decoded_counted = _rid_decoded;
  _rid_rejected_counted = _rid_rejected;
}

bool DetectorModule::saveTotals() {
  _totals_changed = false;
  _totals_saved_at = _now;
  if (_stats == NULL) {
    return true;
  }
  _totals[TOTAL_SINCE] = _since.epoch;
  _totals_save_failed = !_stats->save(STATS_PART_DETECTOR, _totals, DETECTOR_TOTAL_COUNT);
  return !_totals_save_failed;
}

void DetectorModule::saveTotalsWhenDue() {
  if (_stats != NULL && _totals_changed && _now - _totals_saved_at >= _stats_save_millis) {
    addToTotals();
    saveTotals();
  }
}

// "counting since 2026-12-16 21:04 UTC, detecting 3d 04h"
void DetectorModule::describeCounting(char* dest, size_t dest_size) {
  char detecting[16];
  formatDuration(_totals[TOTAL_SECONDS], detecting, sizeof(detecting));
  if (_since.epoch != 0) {
    char when[24];
    char zone[16];
    formatDateTime(localTime(_since.epoch), true, when, sizeof(when));
    formatZoneAt(_since.epoch, zone, sizeof(zone));
    snprintf(dest, dest_size, "counting since %s%s %s, detecting %s",
             _totals[TOTAL_SINCE_ESTIMATED] != 0 ? "before " : "", when, zone, detecting);
  } else if (_since.pending) {
    char counting_for[16];
    formatDuration((_now - _since.began_millis) / 1000, counting_for, sizeof(counting_for));
    snprintf(dest, dest_size, "counting for %s (clock not set), detecting %s", counting_for, detecting);
  } else {
    snprintf(dest, dest_size, "counting since: not known (clock not set), detecting %s", detecting);
  }
}

void DetectorModule::showTotals(cmdch::Reply& reply) {
  char counting[96];
  describeCounting(counting, sizeof(counting));
  reply.line(counting);
  char five[24] = "";
  if (_totals[TOTAL_WIFI_5GHZ] > 0) {
    snprintf(five, sizeof(five), " (5 GHz %u)", (unsigned)_totals[TOTAL_WIFI_5GHZ]);
  }
  reply.printf("totals: wifi %u frames%s, ble %u adverts, rid %u decoded, %u rejected, alerts %u",
               (unsigned)_totals[TOTAL_WIFI_FRAMES], five, (unsigned)_totals[TOTAL_BLE_ADVERTS],
               (unsigned)_totals[TOTAL_RID_DECODED], (unsigned)_totals[TOTAL_RID_REJECTED],
               (unsigned)_totals[TOTAL_ALERTS]);
}

void DetectorModule::statsCommand(const char* argument, cmdch::Reply& reply) {
  if (*argument == 0) {
    addToTotals();
    showTotals(reply);
    return;
  }
  if (strcmp(argument, "reset") != 0) {
    reply.line("Usage: det stats [reset]");
    return;
  }
  memset(_totals, 0, sizeof(_totals));
  _since.begin(_now, _clock.epochSeconds());
  countSince(_now);
  _totals_changed = true;
  reply.printf("Detect counters reset%s", saveTotals() ? "" : " (NOT saved: storage error)");
}

/* ------------------------------------ self-test ------------------------------------ */

static void makeSampleFrame(Frame& frame, uint8_t transport, const uint8_t* data, size_t len) {
  memset(&frame, 0, offsetof(Frame, data));
  frame.transport = transport;
  frame.rssi = -50;
  frame.channel = transport == TRANSPORT_WIFI ? 6 : 0;
  memcpy(frame.address, rid_samples::TRANSMITTER_ADDRESS, sizeof(frame.address));
  frame.len = (uint16_t)len;
  memcpy(frame.data, data, len);
}

// A beacon of a network called "TELLO-SELFTEST", from an address of no particular maker.
static void makeSampleNetworkFrame(Frame& frame) {
  static const uint8_t BEACON[] = {
    0x80, 0x00, 0x00, 0x00,                          // beacon
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,              // to everybody
    0x02, 0x54, 0x45, 0x53, 0x54, 0x01,              // from
    0x02, 0x54, 0x45, 0x53, 0x54, 0x01,              // network address
    0x00, 0x00,                                      // sequence
    0, 0, 0, 0, 0, 0, 0, 0, 0x64, 0x00, 0x01, 0x04,  // timestamp, interval, capabilities
    0x00, 14, 'T', 'E', 'L', 'L', 'O', '-', 'S', 'E', 'L', 'F', 'T', 'E', 'S', 'T',
    0x03, 0x01, 0x06,                                // channel 6
  };
  memset(&frame, 0, offsetof(Frame, data));
  frame.transport = TRANSPORT_WIFI;
  frame.rssi = -50;
  frame.channel = 6;
  memcpy(frame.address, &BEACON[10], sizeof(frame.address));
  frame.len = sizeof(BEACON);
  memcpy(frame.data, BEACON, sizeof(BEACON));
}

static bool sampleDroneTracked(const Tracker& tracker, bool expect_operator) {
  if (tracker.visibleCount() != 1) {
    return false;
  }
  const Track& track = *tracker.visible(1);
  if (!track.has_id || strcmp(track.id.id, rid_samples::DRONE_ID) != 0) {
    return false;
  }
  if (!track.has_location || !track.location.position_valid || track.location.lat_e7 != rid_samples::DRONE_LAT_E7 ||
      track.location.lon_e7 != rid_samples::DRONE_LON_E7) {
    return false;
  }
  if (expect_operator) {
    return track.has_system && track.system.operator_position_valid &&
           track.system.operator_lat_e7 == rid_samples::OPERATOR_LAT_E7 &&
           track.system.operator_lon_e7 == rid_samples::OPERATOR_LON_E7;
  }
  return true;
}

struct SelfTestTables {
  static const int CAPACITY = 2;
  Track* tracks;

  SelfTestTables() : tracks((Track*)malloc(sizeof(Track) * CAPACITY)) { }
  ~SelfTestTables() { free(tracks); }
  bool allocated() const { return tracks != NULL; }

private:
  SelfTestTables(const SelfTestTables&);
  SelfTestTables& operator=(const SelfTestTables&);
};

// Runs the built-in sample frames through decoder, tracker and alert text, the same
// code that handles frames from the radio. It works on a table of its own, so the
// real counters, drones and log are not touched.
void DetectorModule::selfTest(cmdch::Reply& reply) {
  // The tables come from the heap for the duration of the test: on the stack they made
  // this function the largest single item of the deepest call chain in the firmware.
  SelfTestTables tables;
  if (!tables.allocated()) {
    reply.line("selftest FAILED: out of memory");
    return;
  }
  Tracker tracker(tables.tracks, SelfTestTables::CAPACITY);
  uint32_t decoded = 0;
  uint32_t rejected = 0;

  // Bluetooth: identifier and position arrive in separate advertisements
  makeSampleFrame(_frame, TRANSPORT_BLE, rid_samples::BLE_BASIC_ID, sizeof(rid_samples::BLE_BASIC_ID));
  feed(_frame, tracker, decoded, rejected);
  makeSampleFrame(_frame, TRANSPORT_BLE, rid_samples::BLE_LOCATION, sizeof(rid_samples::BLE_LOCATION));
  feed(_frame, tracker, decoded, rejected);
  bool ble_ok = sampleDroneTracked(tracker, false);

  tracker.clear();
  makeSampleFrame(_frame, TRANSPORT_WIFI, rid_samples::WIFI_NAN, sizeof(rid_samples::WIFI_NAN));
  feed(_frame, tracker, decoded, rejected);
  bool nan_ok = sampleDroneTracked(tracker, true);

  // a beacon whose Remote ID pack states a wrong message size must be rejected
  tracker.clear();
  uint32_t rejected_before = rejected;
  makeSampleFrame(_frame, TRANSPORT_WIFI, rid_samples::WIFI_BEACON, sizeof(rid_samples::WIFI_BEACON));
  for (size_t i = 36; i + 8 < _frame.len; i++) {
    if (_frame.data[i] == 0xDD && _frame.data[i + 2] == 0xFA && _frame.data[i + 3] == 0x0B &&
        _frame.data[i + 4] == 0xBC && _frame.data[i + 5] == 0x0D) {
      _frame.data[i + 8] = 24;   // element header, OUI and type, counter, pack header: message size
      break;
    }
  }
  feed(_frame, tracker, decoded, rejected);
  bool reject_ok = rejected == rejected_before + 1 && tracker.visibleCount() == 0;

  // a network with a drone's name becomes a possible drone, whatever the 'det possible' setting
  tracker.clear();
  makeSampleNetworkFrame(_frame);
  feedNetwork(_frame, tracker, false);
  bool network_ok = tracker.visibleCount(TRACK_NETWORK) == 1 &&
                    strcmp(tracker.visible(1)->network_name, "TELLO-SELFTEST") == 0 &&
                    strcmp(tracker.visible(1)->match_label, "DJI Tello") == 0;

  // the intact beacon last: its drone stays in the table for the sample alert
  tracker.clear();
  makeSampleFrame(_frame, TRANSPORT_WIFI, rid_samples::WIFI_BEACON, sizeof(rid_samples::WIFI_BEACON));
  feed(_frame, tracker, decoded, rejected);
  bool beacon_ok = sampleDroneTracked(tracker, true);
  bool alert_ok = beacon_ok && tracker.readyToAnnounce(*tracker.visible(1), _now);

  bool all_ok = ble_ok && beacon_ok && nan_ok && reject_ok && network_ok && alert_ok;
  reply.printf("selftest %s", all_ok ? "OK" : "FAILED");
  reply.printf("ble %s, wifi beacon %s, wifi nan %s", ble_ok ? "ok" : "FAIL", beacon_ok ? "ok" : "FAIL",
               nan_ok ? "ok" : "FAIL");
  reply.printf("damaged frame %s", reject_ok ? "rejected" : "NOT rejected");
  reply.printf("possible drone %s", network_ok ? "ok" : "FAIL");
  if (alert_ok) {
    reply.line("sample alert:");
    describeNew(*tracker.visible(1), _position.ownPosition(), reply);
  } else {
    reply.line("sample alert: NOT produced");
  }
}

/* ------------------------------------- commands ------------------------------------- */

bool DetectorModule::handleCommand(const char* command, const char* args, cmdch::Reply& reply) {
  if (strcmp(command, "det") != 0) {
    return false;
  }

  if (_paused) {   // (the commands go to the other board then: this is not expected to show)
    reply.line("Detect is paused: the detector unit has taken over");
    return true;
  }

  char text[64];
  strncpy(text, args, sizeof(text) - 1);
  text[sizeof(text) - 1] = 0;
  char* sub = text;
  char* value = splitWord(sub);
  splitWord(value);   // lower-case the value, ignore anything after it

  if (*sub == 0) {
    showStatus(reply);
    return true;
  }

  if (strcmp(sub, "on") == 0) {
    _wanted = true;   // also when the radio refuses: another board may be able to
    if (_running) {
      reply.line("Detect is already ON");
      return true;
    }
    _autostart_pending = false;
    char state[200];
    bool started = start();
    describeStart(state, sizeof(state));
    reply.printf(started ? "Detect ON: %s" : "Detect NOT started: %s", state);
    if (started) {
      logEvent(evlog::EVENT_NOTE, "Detect ON", 0);
    }
    return true;
  }

  if (strcmp(sub, "off") == 0) {
    _wanted = false;
    _autostart_pending = false;
    if (_running) {
      stop("det off");
      logEvent(evlog::EVENT_NOTE, "Detect OFF", 0);
      reply.line("Detect OFF");
    } else {
      reply.line("Detect is already OFF");
    }
    return true;
  }

  if (strcmp(sub, "list") == 0) {
    showList(value, reply);
    return true;
  }
  if (strcmp(sub, "ch") == 0) {
    showChannels(reply);
    return true;
  }
  if (strcmp(sub, "stats") == 0) {
    statsCommand(value, reply);
    return true;
  }
  if (strcmp(sub, "selftest") == 0) {
    selfTest(reply);
    return true;
  }
  if (strcmp(sub, "update") == 0) {
    setUpdate(value, reply);
    return true;
  }
  if (strcmp(sub, "ignore") == 0) {
    ignoreCommand(value, reply);
    return true;
  }

  bool is_autostart = strcmp(sub, "autostart") == 0;
  bool is_wifi = strcmp(sub, "wifi") == 0;
  bool is_ble = strcmp(sub, "ble") == 0;
  bool is_possible = strcmp(sub, "possible") == 0;
  if (is_autostart || is_wifi || is_ble || is_possible) {
    int choice = parseOnOff(value);
    if (choice < 0) {
      reply.printf("Usage: det %s on|off", sub);
      return true;
    }
    if (is_autostart) {
      _settings.autostart = choice == 1;
      reply.printf("Autostart %s%s", onOff(_settings.autostart), saveNote());
    } else if (is_possible) {
      setPossible(choice == 1, reply);
    } else {
      setRadio(is_wifi, choice == 1, reply);
    }
    return true;
  }

  reply.line("Usage: det [on|off|list|log|ch|stats|selftest] | det autostart|wifi|ble|possible on|off | "
             "det update <s>|off | det ignore [n|clear] | det log [n|day]");
  return true;
}

void DetectorModule::loop(cmdch::CommandChannel& channel, uint32_t now_millis) {
  _now = now_millis;
  if (_paused) {
    return;
  }

  if (!_first_loop_done) {
    _first_loop_done = true;
    _autostart_at = now_millis + _start_delay;
    // (begin() runs before the first pass, at a time the module may not know: on the unit the
    // modules stand still while paused) the counters' clocks start from here
    _totals_saved_at = now_millis;
    if (_since.pending) {
      _since.began_millis = now_millis;
    }
  }

  // (int32_t) difference stays correct when millis() wraps around
  if (_autostart_pending && (int32_t)(now_millis - _autostart_at) >= 0) {
    _autostart_pending = false;
    if (!_running) {
      char state[200];
      bool started = start();
      describeStart(state, sizeof(state));
      if (_resumed) {
        channel.alert(started ? "Detect started: %s" : "Detect start FAILED: %s", state);
      } else {
        channel.alert(started ? "Detect started after reboot: %s" : "Detect autostart FAILED: %s", state);
      }
    }
  }

  // A count that began while the clock was not set gets its start once the clock is set.
  if (_since.epoch == 0) {
    uint32_t epoch_now = _clock.epochSeconds();
    if (_since.settle(now_millis, epoch_now)) {
      _totals_changed = true;
    } else if (epoch_now != 0 && !_since.pending) {
      // begun in an earlier run: it is at least as old as the time spent detecting since
      addToTotals();
      _since.epoch = epoch_now > _totals[TOTAL_SECONDS] ? epoch_now - _totals[TOTAL_SECONDS] : 1;
      _totals[TOTAL_SINCE_ESTIMATED] = 1;
      _totals_changed = true;
    }
  }
  saveTotalsWhenDue();

  if (!_running) {
    return;
  }

  _backend.loop(now_millis);

  for (int i = 0; i < MAX_FRAMES_PER_PASS && _backend.pollFrame(_frame); i++) {
    feed(_frame, _tracker, _rid_decoded, _rid_rejected);
  }
  driveAlerts(channel);

  uint32_t elapsed = now_millis - _rate_sample_at;
  if (elapsed >= RATE_WINDOW_MILLIS) {
    ScanCounters counters;
    _backend.readCounters(counters);
    _wifi_rate = (uint32_t)((uint64_t)(counters.wifi_frames - _rate_previous.wifi_frames) * 1000 / elapsed);
    _ble_rate = (uint32_t)((uint64_t)(counters.ble_adverts - _rate_previous.ble_adverts) * 1000 / elapsed);
    _rate_previous = counters;
    _rate_sample_at = now_millis;
    addToTotals();
  }
}

}  // namespace det
