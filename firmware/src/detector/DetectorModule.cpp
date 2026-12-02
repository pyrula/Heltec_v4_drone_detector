#include "DetectorModule.h"

#include <stdio.h>
#include <string.h>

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
      _rate_sample_at(0), _wifi_rate(0), _ble_rate(0) {
}

void DetectorModule::begin() {
  _store.load(_settings);   // defaults stay when nothing valid is stored
  _autostart_pending = _settings.autostart;
}

void DetectorModule::help(cmdch::Reply& reply) {
  reply.line("det - detection state; det on|off");
  reply.line("det autostart on|off - start after reboot");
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

  reply.line("Usage: det [on|off|ch] | det autostart|wifi|ble on|off");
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
