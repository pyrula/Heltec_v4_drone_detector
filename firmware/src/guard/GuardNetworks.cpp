#include "GuardNetworks.h"

#include <string.h>

namespace guard {

static const size_t MANAGEMENT_HEADER_SIZE = 24;   // frame control, duration, three addresses, sequence
static const size_t BEACON_FIXED_SIZE = 12;        // timestamp, interval, capabilities
static const size_t OFFSET_NETWORK = 16;           // the third address: the network's access point
static const size_t OFFSET_CLOCK = 24;             // first of the fixed fields: 8 bytes, lowest first
static const uint8_t FRAME_TYPE_MASK = 0x0C;       // 0 = management
static const uint8_t SUBTYPE_BEACON = 8;
static const uint8_t SUBTYPE_ANSWER = 5;           // "probe response": the answer to a device searching for networks
static const uint8_t ELEMENT_NETWORK_NAME = 0;
static const uint8_t ELEMENT_CHANNEL = 3;          // "DS parameter set": the channel, in the 2.4 GHz band
static const uint8_t ELEMENT_HT_OPERATION = 61;    // its first byte: the primary channel, in either band

static const int8_t NO_SIGNAL = -128;
static const int ROW_PLACES = 4;

bool readBeacon(const uint8_t* frame, size_t len, Beacon& dest) {
  if (len < MANAGEMENT_HEADER_SIZE + BEACON_FIXED_SIZE || (frame[0] & FRAME_TYPE_MASK) != 0) {
    return false;
  }
  uint8_t subtype = (uint8_t)(frame[0] >> 4);
  if (subtype != SUBTYPE_BEACON && subtype != SUBTYPE_ANSWER) {   // the two are built alike
    return false;
  }
  memcpy(dest.network, &frame[OFFSET_NETWORK], 6);
  dest.name[0] = 0;
  dest.clock = 0;
  dest.channel = 0;
  for (int i = 7; i >= 0; i--) {
    dest.clock = (dest.clock << 8) | frame[OFFSET_CLOCK + (size_t)i];
  }

  // The elements follow: type, length, content. The name is normally the first one, the
  // channel follows soon after.
  size_t at = MANAGEMENT_HEADER_SIZE + BEACON_FIXED_SIZE;
  bool name_read = false;
  while (at + 2 <= len && !(name_read && dest.channel != 0)) {
    uint8_t type = frame[at];
    size_t element_len = frame[at + 1];
    at += 2;
    if (at + element_len > len) {
      break;   // cut short: whatever it was, it cannot be read
    }
    if (type == ELEMENT_NETWORK_NAME && !name_read) {
      name_read = true;
      if (element_len < NETWORK_NAME_SIZE) {   // longer than a name can be: not shown
        bool all_zero = true;                  // a hidden name is sent empty or as zero bytes
        for (size_t i = 0; i < element_len; i++) {
          uint8_t c = frame[at + i];
          all_zero = all_zero && c == 0;
          dest.name[i] = c >= 0x20 && c <= 0x7E ? (char)c : '?';
        }
        dest.name[all_zero ? 0 : element_len] = 0;
      }
    } else if ((type == ELEMENT_CHANNEL || type == ELEMENT_HT_OPERATION) && element_len >= 1 &&
               dest.channel == 0) {
      dest.channel = frame[at];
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
  memset(_clock_groups, 0, sizeof(_clock_groups));
  _next_group_id = 1;
  _group_name[0] = 0;
  _group_name_id = 0;
  memset(_name_givers, 0, sizeof(_name_givers));
  _next_giver_id = 1;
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

/* ------------------------------- networks with one clock ------------------------------- */

// The 8 seconds a time belongs to.
static uint8_t clockSlot(uint32_t now_millis) {
  return (uint8_t)(now_millis >> 13);
}

// Moves a group's counts on to the given 8 seconds.
static void rollTo(uint16_t& this_slot, uint16_t& last_slot, uint8_t& counted_slot, uint8_t slot) {
  uint8_t passed = (uint8_t)(slot - counted_slot);
  if (passed == 0) {
    return;
  }
  last_slot = passed == 1 ? this_slot : 0;
  this_slot = 0;
  counted_slot = slot;
}

static uint16_t larger(uint16_t a, uint16_t b) {
  return a > b ? a : b;
}

// The group this clock belongs to: the one it agrees with, else a new one in a free place
// or in the place of the smallest group, the longest unheard among equals.
NetworkCollector::ClockGroup* NetworkCollector::groupOf(uint32_t offset, uint64_t clock, uint8_t slot,
                                                        uint16_t now_seconds) {
  ClockGroup* place = NULL;
  uint16_t place_size = 0;
  uint16_t place_silence = 0;
  for (int i = 0; i < CLOCK_GROUPS; i++) {
    ClockGroup& group = _clock_groups[i];
    if (!group.used) {
      if (place == NULL || place->used) {
        place = &group;
      }
      continue;
    }
    rollTo(group.this_slot, group.last_slot, group.slot, slot);
    int32_t apart = (int32_t)(offset - group.offset);
    if ((apart <= (int32_t)ONE_CLOCK_TOLERANCE_MICROS && apart >= -(int32_t)ONE_CLOCK_TOLERANCE_MICROS) ||
        clock == group.clock) {
      if (group.this_slot == 0 && group.last_slot == 0) {
        // The clock is back after a silence: what is counted from here on is a new
        // appearance, with its networks counted afresh.
        group.id = _next_group_id;
        _next_group_id = _next_group_id == 255 ? 1 : (uint8_t)(_next_group_id + 1);
        group.total = 0;
        group.rssi = NO_SIGNAL;
        group.channel = 0;
      }
      return &group;
    }
    uint16_t size = larger(group.this_slot, group.last_slot);
    uint16_t silence = (uint16_t)(now_seconds - group.last_heard);
    if (place == NULL || (place->used && (size < place_size || (size == place_size && silence > place_silence)))) {
      place = &group;
      place_size = size;
      place_silence = silence;
    }
  }
  memset(place, 0, sizeof(*place));
  place->used = true;
  place->id = _next_group_id;
  _next_group_id = _next_group_id == 255 ? 1 : (uint8_t)(_next_group_id + 1);
  place->slot = slot;
  place->rssi = NO_SIGNAL;
  return place;
}

void NetworkCollector::noteClock(KnownNetwork& network, const Beacon& beacon, int8_t rssi, uint8_t channel,
                                 uint32_t now_millis, uint32_t received_micros) {
  uint32_t offset = (uint32_t)beacon.clock - received_micros;
  uint8_t slot = clockSlot(now_millis);
  uint16_t now_seconds = (uint16_t)(now_millis >> 10);

  ClockGroup& group = *groupOf(offset, beacon.clock, slot, now_seconds);
  group.offset = offset;
  group.clock = beacon.clock;
  group.last_heard = now_seconds;
  countUp(group.heard);
  if (rssi >= group.rssi) {
    group.rssi = rssi;
    group.channel = channel;
  }
  if (network.clock_group != group.id) {   // not counted in this group before
    network.clock_group = group.id;
    network.clock_slot = (uint8_t)(slot - 1);
    if (group.total < 0xFFFFFFFFu) {
      group.total++;
    }
  }
  if (network.clock_slot != slot) {   // each network once per 8 seconds
    network.clock_slot = slot;
    countUp(group.this_slot);
    if (beacon.name[0] != 0 && group.this_slot >= 3) {
      memcpy(_group_name, beacon.name, NETWORK_NAME_SIZE);
      _group_name[NETWORK_NAME_SIZE - 1] = 0;
      _group_name_id = group.id;
    }
  }
}

/* ---------------------------------- one address, many names ---------------------------------- */

// Never 0: that stands for "no name".
static uint16_t nameHash(const char* name) {
  uint32_t hash = 2166136261u;   // FNV-1a
  for (const char* c = name; *c != 0; c++) {
    hash = (hash ^ (uint8_t)*c) * 16777619u;
  }
  uint16_t folded = (uint16_t)(hash ^ (hash >> 16));
  return folded != 0 ? folded : 1;
}

// How many of its names an address gave within the last minute.
static uint16_t recentNames(const uint16_t* names, const uint16_t* seen, uint16_t now_seconds) {
  uint16_t count = 0;
  for (int i = 0; i < NAMES_FOLLOWED; i++) {
    if (names[i] != 0 && (uint16_t)(now_seconds - seen[i]) <= NAMES_WINDOW_SECONDS) {
      count++;
    }
  }
  return count;
}

// The entry of an address that gives several names: its own, else a new one in a free
// place or in the place of the address with the fewest recent names, the longest unheard
// among equals.
NetworkCollector::NameGiver* NetworkCollector::giverOf(const uint8_t* address, uint16_t now_seconds) {
  NameGiver* place = NULL;
  uint16_t place_names = 0;
  uint16_t place_silence = 0;
  for (int i = 0; i < NAME_GIVERS; i++) {
    NameGiver& giver = _name_givers[i];
    if (!giver.used) {
      if (place == NULL || place->used) {
        place = &giver;
      }
      continue;
    }
    if (memcmp(giver.address, address, 6) == 0) {
      return &giver;
    }
    uint16_t names = recentNames(giver.names, giver.seen, now_seconds);
    uint16_t silence = (uint16_t)(now_seconds - giver.last_heard);
    if (place == NULL || (place->used && (names < place_names || (names == place_names && silence > place_silence)))) {
      place = &giver;
      place_names = names;
      place_silence = silence;
    }
  }
  memset(place, 0, sizeof(*place));
  place->used = true;
  place->id = _next_giver_id;
  _next_giver_id = _next_giver_id == 255 ? 1 : (uint8_t)(_next_giver_id + 1);
  memcpy(place->address, address, 6);
  place->rssi = NO_SIGNAL;
  return place;
}

static void rememberName(uint16_t* names, uint16_t* seen, uint16_t hash, uint16_t now_seconds, bool& was_new) {
  int place = 0;
  uint16_t place_age = 0;
  bool place_free = false;
  for (int i = 0; i < NAMES_FOLLOWED; i++) {
    if (names[i] == hash) {
      seen[i] = now_seconds;
      was_new = false;
      return;
    }
    // where a new name goes: a free place, else that of the name not given the longest
    uint16_t age = (uint16_t)(now_seconds - seen[i]);
    if (!place_free && (names[i] == 0 || age >= place_age)) {
      place = i;
      place_age = age;
      place_free = names[i] == 0;
    }
  }
  names[place] = hash;
  seen[place] = now_seconds;
  was_new = true;
}

void NetworkCollector::noteName(KnownNetwork& network, const Beacon& beacon, int8_t rssi, uint8_t channel,
                                uint16_t now_seconds) {
  if (beacon.name[0] == 0) {
    return;   // a hidden name says nothing
  }
  uint16_t hash = nameHash(beacon.name);
  uint16_t before = network.name_hash;
  network.name_hash = hash;
  if (before == 0 || before == hash) {
    return;   // its first name, or the same as last time: what every access point does
  }

  // it gave another name than last time
  NameGiver& giver = *giverOf(network.address, now_seconds);
  if (giver.total != 0 && recentNames(giver.names, giver.seen, now_seconds) == 0) {
    // Quiet for a minute: what comes now is a new appearance, counted and described afresh.
    uint8_t address[6];
    memcpy(address, giver.address, 6);
    memset(&giver, 0, sizeof(giver));
    giver.used = true;
    giver.id = _next_giver_id;
    _next_giver_id = _next_giver_id == 255 ? 1 : (uint8_t)(_next_giver_id + 1);
    memcpy(giver.address, address, 6);
    giver.rssi = NO_SIGNAL;
  }
  bool was_new = false;
  if (giver.total == 0) {
    rememberName(giver.names, giver.seen, before, now_seconds, was_new);   // the name it had until now counts too
    giver.total = 1;
  }
  rememberName(giver.names, giver.seen, hash, now_seconds, was_new);
  if (was_new) {
    if (giver.total < 0xFFFFFFFFu) {
      giver.total++;
    }
    memcpy(giver.examples[giver.next_example], beacon.name, NETWORK_NAME_SIZE);
    giver.examples[giver.next_example][NETWORK_NAME_SIZE - 1] = 0;
    giver.next_example = (uint8_t)((giver.next_example + 1) % 2);
  }
  countUp(giver.heard);
  giver.last_heard = now_seconds;
  if (rssi >= giver.rssi) {
    giver.rssi = rssi;
    giver.channel = channel;
  }
}

/* --------------------------------------- the table --------------------------------------- */

void NetworkCollector::add(const Beacon& beacon, int8_t rssi, uint8_t channel, uint32_t now_millis,
                           uint32_t received_micros) {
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
      noteClock(entry, beacon, rssi, channel, now_millis, received_micros);
      noteName(entry, beacon, rssi, channel, now_seconds);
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
  place->clock_group = 0;
  place->clock_slot = 0;
  place->name_hash = 0;
  noteClock(*place, beacon, rssi, channel, now_millis, received_micros);
  noteName(*place, beacon, rssi, channel, now_seconds);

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

void NetworkCollector::take(NetworkReport& dest, uint32_t now_millis) {
  dest = _counted;
  memset(&_counted, 0, sizeof(_counted));
  _counted.strongest_rssi = NO_SIGNAL;

  // the largest group of networks with one clock, as it stands now
  uint8_t slot = clockSlot(now_millis);
  const ClockGroup* largest = NULL;
  uint16_t largest_size = 0;
  for (int i = 0; i < CLOCK_GROUPS; i++) {
    ClockGroup& group = _clock_groups[i];
    if (!group.used) {
      continue;
    }
    rollTo(group.this_slot, group.last_slot, group.slot, slot);
    uint16_t size = larger(group.this_slot, group.last_slot);
    if (size > largest_size || (size == largest_size && largest != NULL && group.this_slot > largest->this_slot)) {
      largest = &group;
      largest_size = size;
    }
  }
  dest.one_clock_rssi = NO_SIGNAL;
  if (largest != NULL) {
    dest.one_clock_id = largest->id;
    dest.one_clock_now = largest->this_slot;
    dest.one_clock_recent = largest_size;
    dest.one_clock_heard = largest->heard;
    dest.one_clock_total = largest->total;
    dest.one_clock_rssi = largest->rssi;
    dest.one_clock_channel = largest->channel;
    if (_group_name_id == largest->id) {
      memcpy(dest.one_clock_name, _group_name, NETWORK_NAME_SIZE);
    }
  }
  for (int i = 0; i < CLOCK_GROUPS; i++) {
    _clock_groups[i].heard = 0;
  }

  // the address that gave the most names within the last minute
  uint16_t now_seconds = (uint16_t)(now_millis >> 10);
  const NameGiver* busiest = NULL;
  uint16_t busiest_names = 0;
  for (int i = 0; i < NAME_GIVERS; i++) {
    const NameGiver& giver = _name_givers[i];
    if (!giver.used) {
      continue;
    }
    uint16_t names = recentNames(giver.names, giver.seen, now_seconds);
    if (names > busiest_names || (names == busiest_names && busiest != NULL && giver.total > busiest->total)) {
      busiest = &giver;
      busiest_names = names;
    }
  }
  dest.names_rssi = NO_SIGNAL;
  if (busiest != NULL && busiest_names >= 2) {
    dest.names_id = busiest->id;
    memcpy(dest.names_address, busiest->address, 6);
    dest.names_recent = busiest_names;
    dest.names_total = busiest->total;
    dest.names_heard = busiest->heard;
    dest.names_rssi = busiest->rssi;
    dest.names_channel = busiest->channel;
    // the latest name first
    int latest = (busiest->next_example + 1) % 2;
    memcpy(dest.names_examples[0], busiest->examples[latest], NETWORK_NAME_SIZE);
    memcpy(dest.names_examples[1], busiest->examples[busiest->next_example], NETWORK_NAME_SIZE);
  }
  for (int i = 0; i < NAME_GIVERS; i++) {
    _name_givers[i].heard = 0;
  }
}

/* ------------------------------- names of the networks ------------------------------- */

void NetworkNames::clear() {
  memset(_places, 0, sizeof(_places));
  _counter = 0;
}

static int rowOfName(const uint8_t* address, int rows) {
  uint32_t hash = 2166136261u;   // FNV-1a over the address
  for (int i = 0; i < 6; i++) {
    hash = (hash ^ address[i]) * 16777619u;
  }
  return (int)(hash % (uint32_t)rows);
}

NetworkNames::Place* NetworkNames::placeFor(const uint8_t* address) {
  Place* row = &_places[rowOfName(address, CAPACITY / ROW) * ROW];
  Place* choice = NULL;
  for (int i = 0; i < ROW; i++) {
    Place& place = row[i];
    if (place.times != 0 && memcmp(place.known.address, address, 6) == 0) {
      return &place;
    }
  }
  for (int i = 0; i < ROW; i++) {   // a free place, else one heard once, else the one unheard longest
    Place& place = row[i];
    if (place.times == 0) {
      choice = &place;
      break;
    }
    if (choice == NULL || (place.times == 1) > (choice->times == 1) ||
        ((place.times == 1) == (choice->times == 1) && _counter - place.used > _counter - choice->used)) {
      choice = &place;
    }
  }
  memset(choice, 0, sizeof(*choice));
  memcpy(choice->known.address, address, 6);
  return choice;
}

void NetworkNames::note(const Beacon& beacon, uint8_t heard_on) {
  Place* place = placeFor(beacon.network);
  if (beacon.name[0] != 0) {
    memcpy(place->known.name, beacon.name, NETWORK_NAME_SIZE);
    place->known.name[NETWORK_NAME_SIZE - 1] = 0;
  }
  uint8_t channel = beacon.channel != 0 ? beacon.channel : heard_on;
  if (channel != 0) {
    place->known.channel = channel;
  }
  place->used = ++_counter;
  if (place->times < 255) {
    place->times++;
  }
}

void NetworkNames::put(const NetworkName& known) {
  Place* place = placeFor(known.address);
  if (known.name[0] != 0) {
    memcpy(place->known.name, known.name, NETWORK_NAME_SIZE);
    place->known.name[NETWORK_NAME_SIZE - 1] = 0;
  }
  if (known.channel != 0) {
    place->known.channel = known.channel;
  }
  place->used = ++_counter;
  place->times = 2;   // told about because it mattered: not the first to make room
}

bool NetworkNames::find(const uint8_t* address, NetworkName& dest) const {
  const Place* row = &_places[rowOfName(address, CAPACITY / ROW) * ROW];
  for (int i = 0; i < ROW; i++) {
    if (row[i].times != 0 && memcmp(row[i].known.address, address, 6) == 0) {
      dest = row[i].known;
      return true;
    }
  }
  return false;
}

}  // namespace guard
