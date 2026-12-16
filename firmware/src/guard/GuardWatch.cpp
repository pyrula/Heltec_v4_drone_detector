#include "GuardWatch.h"

#include <string.h>

namespace guard {

static const size_t OFFSET_CAPABILITIES = 34;      // after the header, the clock and the interval
static const size_t OFFSET_ELEMENTS = 36;
static const uint8_t FRAME_TYPE_MASK = 0x0C;       // 0 = management
static const uint8_t CAPABILITY_PRIVACY = 0x10;    // "data is encrypted here"
static const uint8_t ELEMENT_RSN = 48;             // how a WPA2/WPA3 network says what it accepts
static const uint8_t ELEMENT_VENDOR = 221;

static const int8_t NO_SIGNAL = -128;

/* ------------------------------------ protection ------------------------------------ */

const char* securityName(uint8_t security) {
  switch (security) {
    case SECURITY_OPEN:
      return "open";
    case SECURITY_WEP:
      return "WEP";
    case SECURITY_WPA:
      return "WPA";
    case SECURITY_WPA2:
      return "WPA2";
    case SECURITY_WPA3:
      return "WPA3";
    default:
      return "?";
  }
}

// The ways in ("key management") an RSN element lists, as far as it can be read.
struct KeyManagement {
  bool password_or_login;   // WPA2: a shared password, or a login per user
  bool wpa3;                // SAE and its relatives
  bool none;                // "enhanced open": encryption without anybody proving who he is
};

static void readKeyManagement(const uint8_t* rsn, size_t len, KeyManagement& dest) {
  static const uint8_t STANDARD[3] = { 0x00, 0x0F, 0xAC };
  dest.password_or_login = false;
  dest.wpa3 = false;
  dest.none = false;
  // version (2), group cipher (4), number of pairwise ciphers (2) and they (4 each),
  // number of ways in (2) and they (4 each)
  if (len < 8) {
    dest.password_or_login = true;   // nothing listed: the standard's default, a login per user
    return;
  }
  size_t pairwise_count = (size_t)rsn[6] | ((size_t)rsn[7] << 8);
  size_t at = 8 + 4 * pairwise_count;
  if (at + 2 > len) {
    dest.password_or_login = true;
    return;
  }
  size_t count = (size_t)rsn[at] | ((size_t)rsn[at + 1] << 8);
  at += 2;
  if (count == 0 || at + 4 * count > len) {
    dest.password_or_login = true;   // cut short or impossible: an RSN element is there, that much is known
    return;
  }
  for (size_t i = 0; i < count; i++, at += 4) {
    uint8_t kind = rsn[at + 3];
    if (memcmp(&rsn[at], STANDARD, 3) != 0) {
      dest.password_or_login = true;   // a maker's own way in: counted as no better than WPA2
    } else if (kind == 8 || kind == 9 || kind == 11 || kind == 12 || kind == 13 || kind == 24 || kind == 25) {
      dest.wpa3 = true;
    } else if (kind == 18) {
      dest.none = true;
    } else {
      dest.password_or_login = true;   // 1..6 and anything this code does not know
    }
  }
}

uint8_t readSecurity(const uint8_t* frame, size_t len) {
  if (len < OFFSET_ELEMENTS || (frame[0] & FRAME_TYPE_MASK) != 0) {
    return SECURITY_OPEN;
  }
  bool privacy = (frame[OFFSET_CAPABILITIES] & CAPABILITY_PRIVACY) != 0;
  bool wpa = false;
  bool rsn = false;
  KeyManagement ways;
  ways.password_or_login = false;
  ways.wpa3 = false;
  ways.none = false;

  size_t at = OFFSET_ELEMENTS;
  while (at + 2 <= len) {
    uint8_t type = frame[at];
    size_t element_len = frame[at + 1];
    at += 2;
    if (at + element_len > len) {
      break;   // cut short
    }
    if (type == ELEMENT_RSN && !rsn) {
      rsn = true;
      readKeyManagement(&frame[at], element_len, ways);
    } else if (type == ELEMENT_VENDOR && element_len >= 4) {
      static const uint8_t WPA_MARK[4] = { 0x00, 0x50, 0xF2, 0x01 };
      if (memcmp(&frame[at], WPA_MARK, 4) == 0) {
        wpa = true;
      }
    }
    at += element_len;
  }

  if (rsn) {
    if (ways.password_or_login) {
      return SECURITY_WPA2;   // as strong as its weakest way in
    }
    if (ways.wpa3) {
      return SECURITY_WPA3;
    }
    return SECURITY_OPEN;     // "enhanced open" only
  }
  if (wpa) {
    return SECURITY_WPA;
  }
  return privacy ? (uint8_t)SECURITY_WEP : (uint8_t)SECURITY_OPEN;
}

/* --------------------------------- the list, stored --------------------------------- */

static const uint8_t LIST_MAGIC_0 = 'G';
static const uint8_t LIST_MAGIC_1 = 'W';
static const uint8_t LIST_VERSION = 1;
static const size_t LIST_HEADER_SIZE = 4;
static const size_t LIST_ENTRY_SIZE = NETWORK_NAME_SIZE + 2 + WATCH_TRANSMITTERS * 6;

void encodeWatchList(const WatchList& src, uint8_t dest[WATCH_BLOB_SIZE]) {
  memset(dest, 0, WATCH_BLOB_SIZE);
  dest[0] = LIST_MAGIC_0;
  dest[1] = LIST_MAGIC_1;
  dest[2] = LIST_VERSION;
  uint8_t count = src.count <= WATCH_CAPACITY ? src.count : (uint8_t)WATCH_CAPACITY;
  dest[3] = count;
  for (uint8_t i = 0; i < count; i++) {
    const WatchedNetwork& network = src.networks[i];
    uint8_t* entry = &dest[LIST_HEADER_SIZE + i * LIST_ENTRY_SIZE];
    size_t name_len = strnlen(network.name, NETWORK_NAME_SIZE - 1);
    memcpy(entry, network.name, name_len);
    entry[NETWORK_NAME_SIZE] = network.security;
    uint8_t transmitters = network.transmitter_count <= WATCH_TRANSMITTERS ? network.transmitter_count
                                                                           : (uint8_t)WATCH_TRANSMITTERS;
    entry[NETWORK_NAME_SIZE + 1] = transmitters;
    memcpy(&entry[NETWORK_NAME_SIZE + 2], network.transmitters, (size_t)transmitters * 6);
  }
}

bool decodeWatchList(const uint8_t* src, size_t len, WatchList& dest) {
  memset(&dest, 0, sizeof(dest));
  if (len < WATCH_BLOB_SIZE || src[0] != LIST_MAGIC_0 || src[1] != LIST_MAGIC_1 || src[2] != LIST_VERSION ||
      src[3] > WATCH_CAPACITY) {
    return false;
  }
  WatchList read;
  memset(&read, 0, sizeof(read));
  read.count = src[3];
  for (uint8_t i = 0; i < read.count; i++) {
    const uint8_t* entry = &src[LIST_HEADER_SIZE + i * LIST_ENTRY_SIZE];
    WatchedNetwork& network = read.networks[i];
    // a name: at least one character, printable, ended within its place
    if (entry[0] == 0 || entry[NETWORK_NAME_SIZE - 1] != 0) {
      return false;
    }
    for (size_t c = 0; c < NETWORK_NAME_SIZE && entry[c] != 0; c++) {
      if (entry[c] < 0x20 || entry[c] > 0x7E) {
        return false;
      }
      network.name[c] = (char)entry[c];
    }
    network.security = entry[NETWORK_NAME_SIZE];
    network.transmitter_count = entry[NETWORK_NAME_SIZE + 1];
    if (network.security > SECURITY_WPA3 || network.transmitter_count == 0 ||
        network.transmitter_count > WATCH_TRANSMITTERS) {
      return false;
    }
    memcpy(network.transmitters, &entry[NETWORK_NAME_SIZE + 2], (size_t)network.transmitter_count * 6);
  }
  dest = read;
  return true;
}

/* ------------------------------------ the collector ------------------------------------ */

WatchCollector::WatchCollector() : _scan(NULL), _scan_capacity(0), _scanning(false) {
  memset(&_list, 0, sizeof(_list));
  clear();
}

static void forget(WatchReport& report) {
  memset(&report, 0, sizeof(report));
  for (int i = 0; i < WATCH_CAPACITY; i++) {
    report.stranger[i].rssi = NO_SIGNAL;
    report.weaker[i].rssi = NO_SIGNAL;
    report.copied[i].rssi = NO_SIGNAL;
  report.restarted[i].rssi = NO_SIGNAL;
  }
}

void WatchCollector::clear() {
  forget(_noticed);
  memset(_clocks, 0, sizeof(_clocks));
  _scanning = false;
  if (_scan != NULL) {
    memset(_scan, 0, sizeof(ScanEntry) * (size_t)_scan_capacity);
  }
}

void WatchCollector::setWatchList(const WatchList& list) {
  _list = list;
  if (_list.count > WATCH_CAPACITY) {
    _list.count = WATCH_CAPACITY;
  }
  for (uint8_t i = 0; i < _list.count; i++) {
    _list.networks[i].name[NETWORK_NAME_SIZE - 1] = 0;
    if (_list.networks[i].transmitter_count > WATCH_TRANSMITTERS) {
      _list.networks[i].transmitter_count = WATCH_TRANSMITTERS;
    }
  }
  // what was noticed and the clocks belonged to the list as it was
  forget(_noticed);
  memset(_clocks, 0, sizeof(_clocks));
}

void WatchCollector::setScanTable(ScanEntry* table, int capacity) {
  _scan = table;
  _scan_capacity = table != NULL ? capacity : 0;
  _scanning = false;
}

void WatchCollector::startScan() {
  if (_scan != NULL) {
    memset(_scan, 0, sizeof(ScanEntry) * (size_t)_scan_capacity);
  }
  _scanning = _scan != NULL;
}

void WatchCollector::noteScan(const Sighting& heard, int8_t rssi, uint8_t channel) {
  ScanEntry* entry = NULL;
  for (int i = 0; i < _scan_capacity; i++) {
    if (!_scan[i].used) {
      if (entry == NULL) {
        entry = &_scan[i];
      }
    } else if (memcmp(_scan[i].address, heard.network, 6) == 0) {
      entry = &_scan[i];
      break;
    }
  }
  if (entry == NULL) {
    return;   // more transmitters around than the table holds
  }
  if (!entry->used) {
    memset(entry, 0, sizeof(*entry));
    memcpy(entry->address, heard.network, 6);
    entry->used = 1;
    entry->rssi = NO_SIGNAL;
  }
  if (heard.name[0] != 0) {   // (a transmitter may hide its name in beacons and give it in answers)
    memcpy(entry->name, heard.name, NETWORK_NAME_SIZE);
    entry->name[NETWORK_NAME_SIZE - 1] = 0;
    entry->security = heard.security;
  }
  if (rssi >= entry->rssi) {
    entry->rssi = rssi;
    entry->channel = channel;
  }
}

void WatchCollector::finishScan(ScanList& dest) {
  memset(&dest, 0, sizeof(dest));
  _scanning = false;
  // The loudest transmitter not looked at yet, again and again: so the networks come out
  // loudest first, and each one's transmitters as well.
  while (true) {
    ScanEntry* loudest = NULL;
    for (int i = 0; i < _scan_capacity; i++) {
      if (_scan[i].used == 1 && (loudest == NULL || _scan[i].rssi > loudest->rssi)) {
        loudest = &_scan[i];
      }
    }
    if (loudest == NULL) {
      break;
    }
    loudest->used = 2;   // looked at
    if (loudest->name[0] == 0) {
      continue;   // never gave a name: nothing to watch it by
    }
    ScanNetwork* network = NULL;
    for (uint8_t n = 0; n < dest.count; n++) {
      if (strcmp(dest.networks[n].name, loudest->name) == 0) {
        network = &dest.networks[n];
        break;
      }
    }
    if (network == NULL) {
      if (dest.count >= SCAN_NETWORKS) {
        continue;   // weaker than all that are kept
      }
      network = &dest.networks[dest.count++];
      memcpy(network->name, loudest->name, NETWORK_NAME_SIZE);
      network->security = loudest->security;
      network->channel = loudest->channel;
      network->rssi = loudest->rssi;
    }
    if (loudest->security < network->security) {
      network->security = loudest->security;
    }
    if (network->transmitter_count < WATCH_TRANSMITTERS) {
      memcpy(network->transmitters[network->transmitter_count], loudest->address, 6);
    }
    if (network->transmitter_count < 0xFF) {
      network->transmitter_count++;
    }
  }
}

static bool sameClock(uint32_t a, uint32_t b) {
  return (uint32_t)(a - b) <= WATCH_CLOCK_TOLERANCE_MICROS || (uint32_t)(b - a) <= WATCH_CLOCK_TOLERANCE_MICROS;
}

// Is this transmitter heard with two clocks in turns? True for the announcement that
// changes the clock once more (not for those in between): when the copy leaves, the changes
// stop at once.
WatchCollector::ClockSays WatchCollector::checkClock(ClockTrack& track, const Sighting& heard,
                                                     uint16_t now_seconds) {
  uint32_t offset = (uint32_t)heard.clock - heard.received_micros;
  int which = -1;
  for (int k = 0; k < 2; k++) {
    if (track.known[k] && sameClock(offset, track.offset[k])) {
      which = k;
    }
  }
  if (which < 0) {
    if (!track.known[0]) {   // the first announcement of this transmitter
      track.known[0] = true;
      track.offset[0] = offset;
      track.latest = 0;
      track.changes = 0;
      return CLOCK_NOTHING;
    }
    // A clock not heard under this address so far: it takes the place of the one that is
    // not the latest (a restart of the router, a clock that drifted while it was not heard,
    // or the first sign of a copy). By itself it is no sign of a copy: that shows when the
    // transmitter goes back to a clock heard before.
    which = 1 - track.latest;
    track.known[which] = true;
    track.offset[which] = offset;
    track.latest = (uint8_t)which;
    track.changes = 0;
    track.last_change = now_seconds;
    return heard.clock < WATCH_RESTART_CLOCK_MICROS ? CLOCK_RESTARTED : CLOCK_NOTHING;
  }
  track.offset[which] = offset;   // follows a clock that runs a little faster or slower than ours

  bool long_ago = (uint16_t)(now_seconds - track.last_change) > WATCH_CLOCK_CHANGE_SECONDS;
  bool changed = which != track.latest;
  if (changed) {
    track.changes = (track.changes == 0 || long_ago) ? 1 : (uint8_t)(track.changes < 0xFF ? track.changes + 1 : 0xFF);
    track.last_change = now_seconds;
    track.latest = (uint8_t)which;
  } else if (track.changes > 0 && long_ago) {
    track.changes = 0;   // it stayed with one clock: whatever that was, it is over
  }
  return changed && track.changes >= WATCH_CLOCK_CHANGES ? CLOCK_COPIED : CLOCK_NOTHING;
}

static void note(WatchFinding& finding, const Sighting& heard, int8_t rssi, uint8_t channel) {
  if (finding.heard < 0xFFFF) {
    finding.heard++;
  }
  memcpy(finding.address, heard.network, 6);
  finding.security = heard.security;
  if (rssi >= finding.rssi) {
    finding.rssi = rssi;
    finding.channel = channel;
  }
}

void WatchCollector::add(const Sighting& heard, int8_t rssi, uint8_t channel, uint32_t now_millis) {
  if (_scanning) {
    noteScan(heard, rssi, channel);
  }
  if (heard.name[0] == 0) {
    return;
  }
  uint16_t now_seconds = (uint16_t)(now_millis >> 10);
  for (uint8_t i = 0; i < _list.count; i++) {
    const WatchedNetwork& network = _list.networks[i];
    if (strcmp(network.name, heard.name) != 0) {
      continue;
    }
    int transmitter = -1;
    for (uint8_t t = 0; t < network.transmitter_count; t++) {
      if (memcmp(network.transmitters[t], heard.network, 6) == 0) {
        transmitter = t;
        break;
      }
    }
    if (transmitter < 0) {
      note(_noticed.stranger[i], heard, rssi, channel);
    } else {
      if (heard.security < network.security) {
        note(_noticed.weaker[i], heard, rssi, channel);
      }
      ClockSays clock = checkClock(_clocks[i][transmitter], heard, now_seconds);
      if (clock == CLOCK_COPIED) {
        note(_noticed.copied[i], heard, rssi, channel);
      } else if (clock == CLOCK_RESTARTED) {
        note(_noticed.restarted[i], heard, rssi, channel);
      }
    }
    break;   // a name is on the list once
  }
}

void WatchCollector::take(WatchReport& dest) {
  dest = _noticed;
  forget(_noticed);
}

}  // namespace guard
