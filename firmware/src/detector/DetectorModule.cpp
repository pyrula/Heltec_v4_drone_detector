#include "DetectorModule.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "RemoteIdSamples.h"

namespace det {

/* ---------------------------------- settings ---------------------------------- */

static const uint8_t SETTINGS_MAGIC_0 = 'D';
static const uint8_t SETTINGS_MAGIC_1 = 'T';
static const uint8_t SETTINGS_VERSION = 1;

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
}

bool decodeSettings(const uint8_t* src, size_t len, Settings& dest) {
  if (len < SETTINGS_BLOB_SIZE || src[0] != SETTINGS_MAGIC_0 || src[1] != SETTINGS_MAGIC_1) {
    return false;
  }
  if (src[2] != SETTINGS_VERSION) {
    return false;
  }
  uint8_t flags = src[3];
  if ((flags & (FLAG_WIFI | FLAG_BLE)) == 0) {   // both radios off makes no sense: damaged
    return false;
  }
  dest.autostart = (flags & FLAG_AUTOSTART) != 0;
  dest.wifi_enabled = (flags & FLAG_WIFI) != 0;
  dest.ble_enabled = (flags & FLAG_BLE) != 0;
  return true;
}

/* ----------------------------------- helpers ----------------------------------- */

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

/* -------------------------------- DetectorModule -------------------------------- */

DetectorModule::DetectorModule(ScanBackend& backend, SettingsStore& store)
    : _backend(backend), _store(store), _running(false), _wifi_active(false), _ble_active(false),
      _now(0), _started_at(0), _first_loop_done(false), _autostart_pending(false), _autostart_at(0),
      _rate_sample_at(0), _wifi_rate(0), _ble_rate(0), _rid_decoded(0), _rid_rejected(0) {
  memset(&_last, 0, sizeof(_last));
}

void DetectorModule::begin() {
  _store.load(_settings);   // defaults stay when nothing valid is stored
  _autostart_pending = _settings.autostart;
}

void DetectorModule::help(cmdch::Reply& reply) {
  reply.line("det - detection state; det on|off");
  reply.line("det autostart on|off - start after reboot");
  reply.line("det rid - last Remote ID heard");
  reply.line("det selftest - check the decoder");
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
    _wifi_rate = _ble_rate = 0;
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
  _wifi_active = _ble_active = false;
  _running = false;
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
    reply.printf("radios: wifi %s, ble %s", onOff(_settings.wifi_enabled), onOff(_settings.ble_enabled));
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

  if (_last.valid) {
    char age[16];
    formatDuration((_now - _last.seen_at) / 1000, age, sizeof(age));
    reply.printf("rid: %u decoded, %u rejected, last %s ago", (unsigned)_rid_decoded, (unsigned)_rid_rejected, age);
  } else {
    reply.printf("rid: %u decoded, %u rejected", (unsigned)_rid_decoded, (unsigned)_rid_rejected);
  }
  if (counters.dropped_frames > 0) {
    reply.printf("dropped: %u frames", (unsigned)counters.dropped_frames);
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
  for (int i = 0; i < WIFI_CHANNEL_COUNT; i++) {   // longest result is 127 characters
    char count[8];
    formatCount(counters.wifi_per_channel[i], count, sizeof(count));
    used += snprintf(&text[used], sizeof(text) - used, " %d:%s", i + 1, count);
  }
  reply.line(text);
}

/* ----------------------------------- Remote ID ----------------------------------- */

void DetectorModule::remember(const Frame& frame, const rid::Report& report) {
  if (!_last.valid || memcmp(_last.address, frame.address, sizeof(_last.address)) != 0) {
    memset(&_last, 0, sizeof(_last));   // another transmitter: start a fresh picture
    memcpy(_last.address, frame.address, sizeof(_last.address));
    _last.valid = true;
  }
  _last.transport = frame.transport;
  _last.channel = frame.channel;
  _last.rssi = frame.rssi;
  _last.seen_at = _now;

  const rid::BasicId* id = report.primaryId();
  if (id != NULL) {
    _last.has_id = true;
    _last.id = *id;
  }
  if (report.present & rid::HAS_LOCATION) {
    _last.has_location = true;
    _last.location = report.location;
  }
  if (report.present & rid::HAS_SYSTEM) {
    _last.has_system = true;
    _last.system = report.system;
  }
  if (report.present & rid::HAS_OPERATOR_ID) {
    _last.has_operator_id = true;
    _last.operator_id = report.operator_id;
  }
}

void DetectorModule::handleFrame(const Frame& frame) {
  rid::Report report;
  rid::Result result = frame.transport == TRANSPORT_BLE
                           ? rid::decodeBleAdvertisement(frame.data, frame.len, report)
                           : rid::decodeWifiFrame(frame.data, frame.len, report);
  if (result == rid::MALFORMED) {
    _rid_rejected++;
  } else if (result == rid::DECODED) {
    _rid_decoded++;
    remember(frame, report);
  }
}

void DetectorModule::showRemoteId(cmdch::Reply& reply) {
  if (!_last.valid) {
    reply.line("No Remote ID heard yet");
    return;
  }

  if (_last.has_id) {
    if (_last.has_location) {
      reply.printf("%s %s, %s", _last.id.id, rid::uaTypeName(_last.id.ua_type), rid::statusName(_last.location.status));
    } else {
      reply.printf("%s %s", _last.id.id, rid::uaTypeName(_last.id.ua_type));
    }
  } else {
    reply.line("(identifier not heard yet)");
  }

  char age[16];
  formatDuration((_now - _last.seen_at) / 1000, age, sizeof(age));
  if (_last.transport == TRANSPORT_BLE) {
    reply.printf("via BLE, rssi %d, %s ago", (int)_last.rssi, age);
  } else {
    reply.printf("via WiFi ch %u, rssi %d, %s ago", (unsigned)_last.channel, (int)_last.rssi, age);
  }

  if (_last.has_location && _last.location.position_valid) {
    const rid::Location& location = _last.location;
    char lat[16];
    char lon[16];
    formatCoordinate(location.lat_e7, lat, sizeof(lat));
    formatCoordinate(location.lon_e7, lon, sizeof(lon));

    char text[120];
    int used = snprintf(text, sizeof(text), "drone %s,%s", lat, lon);
    if (location.height_valid) {
      used += snprintf(&text[used], sizeof(text) - used, " height %ld m", lroundf(location.height_m));
    } else if (location.alt_geo_valid) {
      used += snprintf(&text[used], sizeof(text) - used, " alt %ld m", lroundf(location.alt_geo_m));
    }
    if (location.speed_valid) {
      used += snprintf(&text[used], sizeof(text) - used, ", %.1f m/s", location.speed_mps);
    }
    if (location.direction_valid) {
      snprintf(&text[used], sizeof(text) - used, ", %u deg", (unsigned)location.direction_deg);
    }
    reply.line(text);
  } else if (_last.has_location) {
    reply.line("drone position unknown");
  }

  if (_last.has_system && _last.system.operator_position_valid) {
    char lat[16];
    char lon[16];
    formatCoordinate(_last.system.operator_lat_e7, lat, sizeof(lat));
    formatCoordinate(_last.system.operator_lon_e7, lon, sizeof(lon));
    const char* what = _last.system.operator_location_type == rid::OPERATOR_AT_TAKEOFF ? "takeoff" : "pilot";
    reply.printf("%s %s,%s", what, lat, lon);
  }
  if (_last.has_operator_id) {
    reply.printf("operator %s", _last.operator_id.id);
  }
}

static void makeSampleFrame(Frame& frame, uint8_t transport, const uint8_t* data, size_t len) {
  memset(&frame, 0, sizeof(frame));
  frame.transport = transport;
  frame.rssi = -50;
  frame.channel = transport == TRANSPORT_WIFI ? 6 : 0;
  memcpy(frame.address, rid_samples::TRANSMITTER_ADDRESS, sizeof(frame.address));
  frame.len = (uint16_t)len;
  memcpy(frame.data, data, len);
}

static bool sampleDroneSeen(const LastSeen& last, bool expect_operator) {
  if (!last.valid || !last.has_id || strcmp(last.id.id, rid_samples::DRONE_ID) != 0) {
    return false;
  }
  if (!last.has_location || !last.location.position_valid || last.location.lat_e7 != rid_samples::DRONE_LAT_E7 ||
      last.location.lon_e7 != rid_samples::DRONE_LON_E7) {
    return false;
  }
  if (expect_operator) {
    return last.has_system && last.system.operator_position_valid &&
           last.system.operator_lat_e7 == rid_samples::OPERATOR_LAT_E7 &&
           last.system.operator_lon_e7 == rid_samples::OPERATOR_LON_E7;
  }
  return true;
}

// Runs the built-in sample frames through the same path as frames from the radio and
// checks what comes out. Leaves the counters and the "last heard" record untouched.
void DetectorModule::selfTest(cmdch::Reply& reply) {
  LastSeen saved_last = _last;
  uint32_t saved_decoded = _rid_decoded;
  uint32_t saved_rejected = _rid_rejected;

  // Bluetooth: identifier and position arrive in separate advertisements
  _last.valid = false;
  makeSampleFrame(_frame, TRANSPORT_BLE, rid_samples::BLE_BASIC_ID, sizeof(rid_samples::BLE_BASIC_ID));
  handleFrame(_frame);
  makeSampleFrame(_frame, TRANSPORT_BLE, rid_samples::BLE_LOCATION, sizeof(rid_samples::BLE_LOCATION));
  handleFrame(_frame);
  bool ble_ok = sampleDroneSeen(_last, false);

  _last.valid = false;
  makeSampleFrame(_frame, TRANSPORT_WIFI, rid_samples::WIFI_BEACON, sizeof(rid_samples::WIFI_BEACON));
  handleFrame(_frame);
  bool beacon_ok = sampleDroneSeen(_last, true);

  _last.valid = false;
  makeSampleFrame(_frame, TRANSPORT_WIFI, rid_samples::WIFI_NAN, sizeof(rid_samples::WIFI_NAN));
  handleFrame(_frame);
  bool nan_ok = sampleDroneSeen(_last, true);

  // a beacon whose Remote ID pack states a wrong message size must be rejected
  _last.valid = false;
  uint32_t rejected_before = _rid_rejected;
  makeSampleFrame(_frame, TRANSPORT_WIFI, rid_samples::WIFI_BEACON, sizeof(rid_samples::WIFI_BEACON));
  for (size_t i = 36; i + 8 < _frame.len; i++) {
    if (_frame.data[i] == 0xDD && _frame.data[i + 2] == 0xFA && _frame.data[i + 3] == 0x0B &&
        _frame.data[i + 4] == 0xBC && _frame.data[i + 5] == 0x0D) {
      _frame.data[i + 8] = 24;   // element header, OUI and type, counter, pack header: message size
      break;
    }
  }
  handleFrame(_frame);
  bool reject_ok = _rid_rejected == rejected_before + 1 && !_last.valid;

  _last = saved_last;
  _rid_decoded = saved_decoded;
  _rid_rejected = saved_rejected;

  bool all_ok = ble_ok && beacon_ok && nan_ok && reject_ok;
  reply.printf("selftest %s", all_ok ? "OK" : "FAILED");
  reply.printf("ble %s, wifi beacon %s, wifi nan %s", ble_ok ? "ok" : "FAIL", beacon_ok ? "ok" : "FAIL",
               nan_ok ? "ok" : "FAIL");
  reply.printf("damaged frame %s", reject_ok ? "rejected" : "NOT rejected");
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
    if (start()) {
      describeStart(state, sizeof(state));
      reply.printf("Detect ON: %s", state);
    } else {
      describeStart(state, sizeof(state));
      reply.printf("Detect NOT started: %s", state);
    }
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

  if (strcmp(sub, "ch") == 0) {
    showChannels(reply);
    return true;
  }

  if (strcmp(sub, "rid") == 0) {
    showRemoteId(reply);
    return true;
  }

  if (strcmp(sub, "selftest") == 0) {
    selfTest(reply);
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

  reply.line("Usage: det [on|off|rid|ch|selftest] | det autostart|wifi|ble on|off");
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
      if (start()) {
        describeStart(state, sizeof(state));
        channel.alert("Detect started after reboot: %s", state);
      } else {
        describeStart(state, sizeof(state));
        channel.alert("Detect autostart FAILED: %s", state);
      }
    }
  }

  if (!_running) {
    return;
  }

  _backend.loop(now_millis);

  for (int i = 0; i < MAX_FRAMES_PER_PASS && _backend.pollFrame(_frame); i++) {
    handleFrame(_frame);
  }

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
