#include "DetectorModule.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "RemoteIdSamples.h"

namespace det {

/* ---------------------------------- settings ---------------------------------- */

static const uint8_t SETTINGS_MAGIC_0 = 'D';
static const uint8_t SETTINGS_MAGIC_1 = 'T';
static const uint8_t SETTINGS_VERSION = 2;   // version 1 had no update interval

static const uint8_t FLAG_AUTOSTART = 0x01;
static const uint8_t FLAG_WIFI = 0x02;
static const uint8_t FLAG_BLE = 0x04;

void encodeSettings(const Settings& src, uint8_t dest[SETTINGS_BLOB_SIZE]) {
  memset(dest, 0, SETTINGS_BLOB_SIZE);
  dest[0] = SETTINGS_MAGIC_0;
  dest[1] = SETTINGS_MAGIC_1;
  dest[2] = SETTINGS_VERSION;
  dest[3] = (src.autostart ? FLAG_AUTOSTART : 0) | (src.wifi_enabled ? FLAG_WIFI : 0) |
            (src.ble_enabled ? FLAG_BLE : 0);
  dest[4] = (uint8_t)(src.update_secs & 0xFF);
  dest[5] = (uint8_t)(src.update_secs >> 8);
}

bool decodeSettings(const uint8_t* src, size_t len, Settings& dest) {
  if (len < SETTINGS_BLOB_SIZE || src[0] != SETTINGS_MAGIC_0 || src[1] != SETTINGS_MAGIC_1) {
    return false;
  }
  uint8_t version = src[2];
  if (version != 1 && version != SETTINGS_VERSION) {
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
  return true;
}

/* ----------------------------------- helpers ----------------------------------- */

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

DetectorModule::DetectorModule(ScanBackend& backend, SettingsStore& store, Tracker& tracker, PositionSource& position)
    : _backend(backend), _store(store), _tracker(tracker), _position(position), _running(false),
      _wifi_active(false), _ble_active(false), _now(0), _started_at(0), _first_loop_done(false),
      _autostart_pending(false), _autostart_at(0), _rate_sample_at(0), _wifi_rate(0), _ble_rate(0),
      _rid_decoded(0), _rid_rejected(0), _alerts_sent(0), _alert_next(0), _alerts_recorded(0) {
}

void DetectorModule::begin() {
  _store.load(_settings);   // defaults stay when nothing valid is stored
  _autostart_pending = _settings.autostart;
}

void DetectorModule::help(cmdch::Reply& reply) {
  reply.line("det - detection state; det on|off");
  reply.line("det list [n] - drones heard now");
  reply.line("det log [all] - past detections");
  reply.line("det autostart on|off; det update <s>|off");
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
  }
  return _running;
}

void DetectorModule::stop() {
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
    if (_settings.update_secs > 0) {
      reply.printf("radios: wifi %s, ble %s | updates: %u s", onOff(_settings.wifi_enabled),
                   onOff(_settings.ble_enabled), (unsigned)_settings.update_secs);
    } else {
      reply.printf("radios: wifi %s, ble %s | updates: off", onOff(_settings.wifi_enabled),
                   onOff(_settings.ble_enabled));
    }
    return;
  }

  char running_for[16];
  formatDuration((_now - _started_at) / 1000, running_for, sizeof(running_for));
  reply.printf("detect ON, autostart %s, running %s", onOff(_settings.autostart), running_for);

  ScanCounters counters;
  _backend.readCounters(counters);

  if (_wifi_active) {
    reply.printf("wifi: %u frames, %u beacons, %u/s", (unsigned)counters.wifi_frames,
                 (unsigned)counters.wifi_beacons, (unsigned)_wifi_rate);
  } else if (!_settings.wifi_enabled) {
    reply.line("wifi: off");
  } else {
    reply.printf("wifi: unavailable (%s)", _backend.wifiError());
  }

  if (_ble_active && _backend.bleError()[0] == 0) {
    reply.printf("ble: %u adverts, %u/s", (unsigned)counters.ble_adverts, (unsigned)_ble_rate);
  } else if (!_settings.ble_enabled) {
    reply.line("ble: off");
  } else {
    reply.printf("ble: unavailable (%s)", _backend.bleError());
  }

  reply.printf("rid: %u decoded, %u rejected", (unsigned)_rid_decoded, (unsigned)_rid_rejected);
  int visible = _tracker.visibleCount();
  reply.printf("now: %d %s | alerts: %u", visible, visible == 1 ? "drone" : "drones", (unsigned)_alerts_sent);

  if (counters.dropped_frames > 0) {
    reply.printf("dropped: %u frames", (unsigned)counters.dropped_frames);
  }
  if (_tracker.ignoredFrames() > 0) {
    reply.printf("table full: %u frames ignored", (unsigned)_tracker.ignoredFrames());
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
  int used = snprintf(text, sizeof(text), "wifi frames by channel:");
  for (int i = 0; i < WIFI_CHANNEL_COUNT; i++) {   // longest result is 131 characters
    char count[8];
    formatCount(counters.wifi_per_channel[i], count, sizeof(count));
    used += snprintf(&text[used], sizeof(text) - used, " %d:%s", i + 1, count);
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

void DetectorModule::showLog(const char* argument, cmdch::Reply& reply) {
  int total = _tracker.logCount();
  if (total == 0) {
    reply.line("No detections yet");
    return;
  }
  int shown = strcmp(argument, "all") == 0 ? total : LOG_LINES_DEFAULT;
  if (shown > total) {
    shown = total;
  }
  for (int rank = 0; rank < shown; rank++) {
    describeLogLine(*_tracker.logEntry(rank), _now, reply);
  }
  if (shown < total) {
    reply.printf("+%d older, use 'det log all'", total - shown);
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
    return NULL;
  }
  decoded++;
  const uint8_t trackable = rid::HAS_BASIC_ID | rid::HAS_LOCATION | rid::HAS_SYSTEM | rid::HAS_OPERATOR_ID;
  if ((report.present & trackable) == 0) {
    return NULL;   // only free text or authentication data: nothing to track
  }
  return tracker.update(frame, report, _now, _position.ownPosition());
}

// At most ALERTS_PER_MINUTE alerts in any minute. Whoever is refused tries again later.
bool DetectorModule::allowAlert() {
  if (_alerts_recorded >= ALERTS_PER_MINUTE && _now - _alert_times[_alert_next] < ALERT_WINDOW_MILLIS) {
    return false;   // the oldest of the last alerts is still inside the window
  }
  _alert_times[_alert_next] = _now;
  _alert_next = (_alert_next + 1) % ALERTS_PER_MINUTE;
  if (_alerts_recorded < ALERTS_PER_MINUTE) {
    _alerts_recorded++;
  }
  _alerts_sent++;
  return true;
}

void DetectorModule::driveAlerts(cmdch::CommandChannel& channel) {
  Position own = _position.ownPosition();

  for (int i = 0; i < _tracker.capacity(); i++) {
    Track& track = _tracker.at(i);

    if (track.state == TRACK_NEW) {
      if (_tracker.hasGoneSilent(track, _now)) {
        _tracker.release(track);   // gone before we could say anything useful about it
      } else if (_tracker.readyToAnnounce(track, _now) && allowAlert()) {
        cmdch::Reply alert(channel.sink(), channel.maxMessageLen(), true);
        describeNew(track, own, alert);
        _tracker.markAnnounced(track, _now);
      }
    } else if (track.state == TRACK_ANNOUNCED) {
      if (_tracker.hasGoneSilent(track, _now)) {
        track.state = TRACK_LOST;
      } else if (_settings.update_secs > 0 && track.heard_since_alert &&
                 _now - track.last_alert_at >= (uint32_t)_settings.update_secs * 1000 && allowAlert()) {
        cmdch::Reply alert(channel.sink(), channel.maxMessageLen(), true);
        describeUpdate(track, own, alert);
        track.last_alert_at = _now;
        track.heard_since_alert = false;
      }
    }

    if (track.state == TRACK_LOST && allowAlert()) {
      cmdch::Reply alert(channel.sink(), channel.maxMessageLen(), true);
      describeLost(track, alert);
      _tracker.release(track);
    }
  }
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

// Runs the built-in sample frames through decoder, tracker and alert text, the same
// code that handles frames from the radio. It works on a table of its own, so the
// real counters, drones and log are not touched.
void DetectorModule::selfTest(cmdch::Reply& reply) {
  Track tracks[2];
  LogEntry log[2];
  Tracker tracker(tracks, 2, log, 2);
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

  // the intact beacon last: its drone stays in the table for the sample alert
  makeSampleFrame(_frame, TRANSPORT_WIFI, rid_samples::WIFI_BEACON, sizeof(rid_samples::WIFI_BEACON));
  feed(_frame, tracker, decoded, rejected);
  bool beacon_ok = sampleDroneTracked(tracker, true);
  bool alert_ok = beacon_ok && tracker.readyToAnnounce(*tracker.visible(1), _now);

  bool all_ok = ble_ok && beacon_ok && nan_ok && reject_ok && alert_ok;
  reply.printf("selftest %s", all_ok ? "OK" : "FAILED");
  reply.printf("ble %s, wifi beacon %s, wifi nan %s", ble_ok ? "ok" : "FAIL", beacon_ok ? "ok" : "FAIL",
               nan_ok ? "ok" : "FAIL");
  reply.printf("damaged frame %s", reject_ok ? "rejected" : "NOT rejected");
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
    if (_running) {
      reply.line("Detect is already ON");
      return true;
    }
    _autostart_pending = false;
    char state[200];
    bool started = start();
    describeStart(state, sizeof(state));
    reply.printf(started ? "Detect ON: %s" : "Detect NOT started: %s", state);
    return true;
  }

  if (strcmp(sub, "off") == 0) {
    _autostart_pending = false;
    if (_running) {
      stop();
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
  if (strcmp(sub, "log") == 0) {
    showLog(value, reply);
    return true;
  }
  if (strcmp(sub, "ch") == 0) {
    showChannels(reply);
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

  bool is_autostart = strcmp(sub, "autostart") == 0;
  bool is_wifi = strcmp(sub, "wifi") == 0;
  bool is_ble = strcmp(sub, "ble") == 0;
  if (is_autostart || is_wifi || is_ble) {
    int choice = parseOnOff(value);
    if (choice < 0) {
      reply.printf("Usage: det %s on|off", sub);
      return true;
    }
    if (is_autostart) {
      _settings.autostart = choice == 1;
      reply.printf("Autostart %s%s", onOff(_settings.autostart), saveNote());
    } else {
      setRadio(is_wifi, choice == 1, reply);
    }
    return true;
  }

  reply.line("Usage: det [on|off|list|log|ch|selftest] | det autostart|wifi|ble on|off | det update <s>|off");
  return true;
}

void DetectorModule::loop(cmdch::CommandChannel& channel, uint32_t now_millis) {
  _now = now_millis;

  if (!_first_loop_done) {
    _first_loop_done = true;
    _autostart_at = now_millis + AUTOSTART_DELAY_MILLIS;
  }

  // (int32_t) difference stays correct when millis() wraps around
  if (_autostart_pending && (int32_t)(now_millis - _autostart_at) >= 0) {
    _autostart_pending = false;
    if (!_running) {
      char state[200];
      bool started = start();
      describeStart(state, sizeof(state));
      channel.alert(started ? "Detect started after reboot: %s" : "Detect autostart FAILED: %s", state);
    }
  }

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
  }
}

}  // namespace det
