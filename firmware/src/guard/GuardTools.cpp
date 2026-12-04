#include "GuardTools.h"

#include <string.h>

namespace guard {

static const size_t OFFSET_SENDER = 10;            // the second address
static const size_t OFFSET_SEQUENCE = 22;
static const size_t OFFSET_ELEMENTS = 36;          // after the header and the fixed fields of a beacon
static const uint8_t SUBTYPE_BEACON = 8;
static const uint8_t FLAG_REPEAT = 0x08;           // second byte: "this is a retransmission"

static const int8_t NO_SIGNAL = -128;

static bool isSpace(uint8_t c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Takes the value of "name" out of a Pwnagotchi's description of itself, which is JSON
// text: {"name":"pwny","version":...}. The text comes from a stranger: only printable
// characters are taken over, and no more than a network name is long.
static void readUnitName(const uint8_t* text, size_t len, char* dest) {
  static const char KEY[] = "\"name\"";
  const size_t key_len = sizeof(KEY) - 1;
  dest[0] = 0;
  for (size_t at = 0; at + key_len <= len; at++) {
    if (memcmp(&text[at], KEY, key_len) != 0) {
      continue;
    }
    size_t value = at + key_len;
    while (value < len && isSpace(text[value])) {
      value++;
    }
    if (value >= len || text[value] != ':') {
      continue;   // the word "name" inside some other text
    }
    value++;
    while (value < len && isSpace(text[value])) {
      value++;
    }
    if (value >= len || text[value] != '"') {
      return;   // not a text value
    }
    value++;
    size_t copied = 0;
    while (value < len && text[value] != '"' && copied < NETWORK_NAME_SIZE - 1) {
      uint8_t c = text[value++];
      dest[copied++] = c >= 0x20 && c <= 0x7E && c != '\\' ? (char)c : '?';
    }
    dest[copied] = 0;
    return;
  }
}

void readAnnouncement(const uint8_t* frame, size_t len, const Beacon& beacon, Announcement& dest) {
  memcpy(dest.network, beacon.network, 6);
  memcpy(dest.name, beacon.name, NETWORK_NAME_SIZE);
  dest.name[NETWORK_NAME_SIZE - 1] = 0;
  dest.sequence = 0;
  dest.marked_repeat = false;
  dest.pwnagotchi = false;
  dest.unit_name[0] = 0;
  if (len < OFFSET_ELEMENTS) {
    return;   // (readBeacon() takes no frame this short)
  }
  dest.sequence = (uint16_t)(frame[OFFSET_SEQUENCE] | (frame[OFFSET_SEQUENCE + 1] << 8));
  dest.marked_repeat = (frame[1] & FLAG_REPEAT) != 0;

  if ((frame[0] >> 4) != SUBTYPE_BEACON || !isPwnagotchiSender(&frame[OFFSET_SENDER])) {
    return;
  }
  // The address alone could be somebody's joke: its own elements have to be there as well.
  bool compressed = false;
  bool name_looked_for = false;
  size_t at = OFFSET_ELEMENTS;
  while (at + 2 <= len) {
    uint8_t type = frame[at];
    size_t element_len = frame[at + 1];
    at += 2;
    if (at + element_len > len) {
      break;
    }
    if (isPwnagotchiElement(type)) {
      dest.pwnagotchi = true;
      if (type == PWNAGOTCHI_COMPRESSED_ELEMENT) {
        compressed = true;
      } else if (type == PWNAGOTCHI_DESCRIPTION_ELEMENT && !compressed && !name_looked_for) {
        name_looked_for = true;   // the name is at the beginning of the description: its first piece
        readUnitName(&frame[at], element_len, dest.unit_name);
      }
    }
    at += element_len;
  }
}

ToolCollector::ToolCollector() {
  clear();
}

void ToolCollector::restartCounts() {
  memset(&_counted, 0, sizeof(_counted));
  _counted.pwnagotchi_rssi = NO_SIGNAL;
  _counted.own_rssi = NO_SIGNAL;
  _counted.standing_rssi = NO_SIGNAL;
  _counted.listed_rssi = NO_SIGNAL;
}

void ToolCollector::clear() {
  restartCounts();
  memset(_numbers, 0, sizeof(_numbers));
  memset(_listed_seen, 0, sizeof(_listed_seen));
  memset(_listed_known, 0, sizeof(_listed_known));
}

static void countUp(uint16_t& counter) {
  if (counter < 0xFFFF) {
    counter++;
  }
}

static void copyName(char* dest, const char* src) {
  memcpy(dest, src, NETWORK_NAME_SIZE);
  dest[NETWORK_NAME_SIZE - 1] = 0;
}

static int placeOf(const uint8_t* address) {
  uint32_t mixed = 2166136261u;
  for (int i = 0; i < 6; i++) {
    mixed = (mixed ^ address[i]) * 16777619u;
  }
  return (int)((mixed ^ (mixed >> 15)) % NUMBER_PLACES);
}

// Does this network's running number stand still?
void ToolCollector::noteNumber(const Announcement& heard, int8_t rssi, uint8_t channel, uint16_t now_seconds) {
  uint8_t tool = toolOfBeaconNumber(heard.sequence);
  if (tool != TOOL_NONE) {
    countUp(_counted.numbered_heard);
    _counted.numbered_tool = tool;
  }

  // One place per network, found by its address; another network that falls on the same
  // place takes it over. Fake networks are announced again and again, so they get their turn.
  NumberPlace& place = _numbers[placeOf(heard.network)];
  if (place.used && memcmp(place.address, heard.network, 6) == 0) {
    if (place.sequence == heard.sequence) {
      place.standing = 1;
      countUp(_counted.standing_heard);
      _counted.standing_tool = tool;
      if (rssi >= _counted.standing_rssi) {
        _counted.standing_rssi = rssi;
        _counted.standing_channel = channel;
      }
      if (heard.name[0] != 0) {
        copyName(_counted.standing_name, heard.name);
      }
    } else {
      place.standing = 0;
      place.sequence = heard.sequence;
    }
  } else {
    memcpy(place.address, heard.network, 6);
    place.sequence = heard.sequence;
    place.used = 1;
    place.standing = 0;
  }
  place.last_heard = now_seconds;
}

void ToolCollector::add(const Announcement& heard, int8_t rssi, uint8_t channel, uint32_t now_millis) {
  uint16_t now_seconds = (uint16_t)(now_millis >> 10);

  if (heard.pwnagotchi) {
    countUp(_counted.pwnagotchi_heard);
    memcpy(_counted.pwnagotchi_unit, heard.network, 6);
    if (heard.unit_name[0] != 0) {
      copyName(_counted.pwnagotchi_name, heard.unit_name);
    }
    if (rssi >= _counted.pwnagotchi_rssi) {
      _counted.pwnagotchi_rssi = rssi;
      _counted.pwnagotchi_channel = channel;
    }
    return;   // not a network: nothing else to look at
  }

  if (heard.name[0] != 0) {
    uint8_t own = toolOfOwnNetwork(heard.name);
    if (own != TOOL_NONE) {
      countUp(_counted.own_heard);
      _counted.own_tool = own;
      memcpy(_counted.own_address, heard.network, 6);
      copyName(_counted.own_name, heard.name);
      if (rssi >= _counted.own_rssi) {
        _counted.own_rssi = rssi;
        _counted.own_channel = channel;
      }
    }

    ListedName listed;
    if (findListedName(heard.name, listed) && listed.list < LIST_COUNT && listed.index < LIST_MAX_NAMES) {
      _listed_seen[listed.list][listed.index] = now_seconds;
      _listed_known[listed.list] |= (uint16_t)(1u << listed.index);
      countUp(_counted.listed_heard);
      copyName(_counted.listed_name, heard.name);
      if (rssi >= _counted.listed_rssi) {
        _counted.listed_rssi = rssi;
        _counted.listed_channel = channel;
      }
    }
  }

  if (!heard.marked_repeat) {   // a frame sent again carries its number again, rightly
    noteNumber(heard, rssi, channel, now_seconds);
  }
}

void ToolCollector::take(ToolReport& dest, uint32_t now_millis) {
  uint16_t now_seconds = (uint16_t)(now_millis >> 10);
  dest = _counted;

  uint16_t standing = 0;
  for (int i = 0; i < NUMBER_PLACES; i++) {
    NumberPlace& place = _numbers[i];
    if (!place.used || !place.standing) {
      continue;
    }
    if ((uint16_t)(now_seconds - place.last_heard) > TOOL_RECENT_SECONDS) {
      place.standing = 0;   // gone quiet; should it come back, it has to show its number twice again
      place.used = 0;
    } else {
      standing++;
    }
  }
  dest.standing_now = standing;

  dest.listed_now = 0;
  dest.listed_list = LIST_NONE;
  dest.listed_tool = TOOL_NONE;
  for (uint8_t list = 1; list < LIST_COUNT; list++) {
    uint16_t names = 0;
    for (int index = 0; index < LIST_MAX_NAMES; index++) {
      uint16_t bit = (uint16_t)(1u << index);
      if ((_listed_known[list] & bit) == 0) {
        continue;
      }
      if ((uint16_t)(now_seconds - _listed_seen[list][index]) > TOOL_RECENT_SECONDS) {
        _listed_known[list] &= (uint16_t)~bit;
      } else {
        names++;
      }
    }
    if (names > dest.listed_now) {
      dest.listed_now = names;
      dest.listed_list = list;
      dest.listed_tool = toolOfList(list);
    }
  }

  restartCounts();
}

}  // namespace guard
