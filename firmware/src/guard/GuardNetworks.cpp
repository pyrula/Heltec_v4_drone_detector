#include "GuardNetworks.h"

#include <string.h>

namespace guard {

static const size_t MANAGEMENT_HEADER_SIZE = 24;   // frame control, duration, three addresses, sequence
static const size_t BEACON_FIXED_SIZE = 12;        // timestamp, interval, capabilities
static const size_t OFFSET_NETWORK = 16;           // the third address: the network's access point
static const uint8_t FRAME_TYPE_MASK = 0x0C;       // 0 = management
static const uint8_t SUBTYPE_BEACON = 8;
static const uint8_t ELEMENT_NETWORK_NAME = 0;

static const int8_t NO_SIGNAL = -128;
static const int ROW_PLACES = 4;

bool readBeacon(const uint8_t* frame, size_t len, Beacon& dest) {
  if (len < MANAGEMENT_HEADER_SIZE + BEACON_FIXED_SIZE || (frame[0] & FRAME_TYPE_MASK) != 0 ||
      (frame[0] >> 4) != SUBTYPE_BEACON) {
    return false;
  }
  memcpy(dest.network, &frame[OFFSET_NETWORK], 6);
  dest.name[0] = 0;

  // The elements follow: type, length, content. The name is normally the first one.
  size_t at = MANAGEMENT_HEADER_SIZE + BEACON_FIXED_SIZE;
  while (at + 2 <= len) {
    uint8_t type = frame[at];
    size_t element_len = frame[at + 1];
    at += 2;
    if (at + element_len > len) {
      break;   // cut short: whatever it was, it cannot be read
    }
    if (type == ELEMENT_NETWORK_NAME) {
      if (element_len < NETWORK_NAME_SIZE) {   // longer than a name can be: not shown
        bool all_zero = true;                  // a hidden name is sent empty or as zero bytes
        for (size_t i = 0; i < element_len; i++) {
          uint8_t c = frame[at + i];
          all_zero = all_zero && c == 0;
          dest.name[i] = c >= 0x20 && c <= 0x7E ? (char)c : '?';
        }
        dest.name[all_zero ? 0 : element_len] = 0;
      }
      break;
    }
    at += element_len;
  }
  return true;
}

NetworkCollector::NetworkCollector() : _table(NULL), _rows(0), _slot(0) {
  restart();
}

void NetworkCollector::restart() {
  memset(&_counted, 0, sizeof(_counted));
  _counted.strongest_rssi = NO_SIGNAL;
  _crowd = 1;
  memset(_flood_crowds, 0, sizeof(_flood_crowds));
  _births_this_slot = 0;
  _births_last_slot = 0;
  memset(_recent_births, 0, sizeof(_recent_births));
  _recent_next = 0;
}

void NetworkCollector::setTable(KnownNetwork* table, int capacity) {
  _table = table;
  _rows = table != NULL ? capacity / ROW_PLACES : 0;
  restart();
}

void NetworkCollector::clear() {
  if (_rows > 0) {
    memset(_table, 0, sizeof(KnownNetwork) * (size_t)(_rows * ROW_PLACES));
  }
  restart();
}

static bool bitOf(const uint8_t* bits, uint8_t number) {
  return (bits[number >> 3] & (1u << (number & 7))) != 0;
}

void NetworkCollector::newCrowd(bool was_a_flood) {
  if (was_a_flood) {
    _flood_crowds[_crowd >> 3] |= (uint8_t)(1u << (_crowd & 7));
  }
  // The number comes round again after 255 crowds. By then no network carries the old
  // mark of that number: a mark is dealt with when its network is heard (see add()), a
  // network not heard for ten minutes is forgotten altogether, and crowds follow each
  // other several seconds apart at the fastest.
  _crowd = _crowd == 255 ? 1 : (uint8_t)(_crowd + 1);
  _flood_crowds[_crowd >> 3] &= (uint8_t)~(1u << (_crowd & 7));
}

static uint32_t rowOf(const uint8_t* address, int rows) {
  uint32_t hash = 2166136261u;   // FNV-1a
  for (int i = 0; i < 6; i++) {
    hash = (hash ^ address[i]) * 16777619u;
  }
  hash ^= hash >> 15;
  return hash % (uint32_t)rows;
}

static void countUp(uint16_t& counter) {
  if (counter < 0xFFFF) {
    counter++;
  }
}

void NetworkCollector::add(const Beacon& beacon, int8_t rssi, uint8_t channel, uint32_t now_millis) {
  if (_rows == 0) {
    return;
  }
  uint16_t now_seconds = (uint16_t)(now_millis >> 10);
  uint8_t slot = (uint8_t)(now_millis >> 12);
  if (slot != _slot) {
    // births are counted over this 4-second slot and the one before it
    _births_last_slot = (uint8_t)(slot - _slot) == 1 ? _births_this_slot : 0;
    _births_this_slot = 0;
    _slot = slot;
  }

  KnownNetwork* row = &_table[rowOf(beacon.network, _rows) * ROW_PLACES];
  KnownNetwork* place = NULL;    // where a new network goes
  int place_rank = -1;           // the higher, the easier to give up
  uint16_t place_silence = 0;
  for (int i = 0; i < ROW_PLACES; i++) {
    KnownNetwork& entry = row[i];
    uint16_t silence = (uint16_t)(now_seconds - entry.last_heard);
    bool forgotten = entry.used && silence > NETWORK_FORGET_SECONDS;

    if (entry.used && memcmp(entry.address, beacon.network, 6) == 0) {
      if (forgotten || (entry.crowd != _crowd && bitOf(_flood_crowds, entry.crowd))) {
        place = &entry;   // back after a long silence, or part of a flood that was over: new, in its old place
        break;
      }
      entry.last_heard = now_seconds;
      if (entry.times_heard < 255) {
        entry.times_heard++;
      }
      if (entry.crowd != _crowd) {
        entry.crowd = 0;   // the crowd it came with is history: an ordinary network now
      } else if (entry.heard_slot != slot) {
        entry.heard_slot = slot;
        countUp(_counted.crowd_heard);
      }
      return;
    }

    // free, then forgotten, then heard once, then heard repeatedly; among equals the
    // one silent the longest
    int rank = !entry.used ? 3 : forgotten ? 2 : entry.times_heard <= 1 ? 1 : 0;
    if (rank > place_rank || (rank == place_rank && silence > place_silence)) {
      place = &entry;
      place_rank = rank;
      place_silence = silence;
    }
  }

  // a new network
  countUp(_births_this_slot);
  bool in_a_crowd = (uint32_t)_births_this_slot + _births_last_slot >= (uint32_t)CROWD_BIRTHS;
  memcpy(place->address, beacon.network, 6);
  place->last_heard = now_seconds;
  place->heard_slot = slot;
  place->crowd = in_a_crowd ? _crowd : 0;
  place->times_heard = 1;
  place->used = 1;

  const int recent_count = (int)(sizeof(_recent_births) / sizeof(_recent_births[0]));
  if (in_a_crowd) {
    // those that came just before it belong to the crowd as well
    for (int i = 0; i < recent_count; i++) {
      RecentBirth& earlier = _recent_births[i];
      if (earlier.waiting && (uint8_t)(slot - earlier.slot) <= 1) {
        _table[earlier.place].crowd = _crowd;
      }
      earlier.waiting = false;
    }
  } else {
    RecentBirth& latest = _recent_births[_recent_next];
    latest.place = (uint16_t)(place - _table);
    latest.slot = slot;
    latest.waiting = true;
    _recent_next = (uint8_t)((_recent_next + 1) % recent_count);
  }

  countUp(_counted.new_networks);
  if (channel >= 1 && channel <= NETWORK_CHANNEL_COUNT && _counted.new_per_channel[channel - 1] < 255) {
    _counted.new_per_channel[channel - 1]++;
  }
  if (rssi > _counted.strongest_rssi) {
    _counted.strongest_rssi = rssi;
  }
  if (beacon.name[0] != 0) {
    memcpy(_counted.latest_name, beacon.name, NETWORK_NAME_SIZE);
    _counted.latest_name[NETWORK_NAME_SIZE - 1] = 0;
  }
}

void NetworkCollector::take(NetworkReport& dest) {
  dest = _counted;
  memset(&_counted, 0, sizeof(_counted));
  _counted.strongest_rssi = NO_SIGNAL;
}

}  // namespace guard
