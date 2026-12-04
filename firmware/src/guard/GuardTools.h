#pragma once

#include <stddef.h>
#include <stdint.h>

#include "GuardNetworks.h"
#include "ToolPatterns.h"

// What the WiFi guard takes from the radio about attack tools: the traces known tools
// leave in the announcements of networks (beacons and answers to searches).
//
//  - A Pwnagotchi announcing itself.
//  - Networks under the name a tool gives the network it sets up for its own use.
//  - Networks whose running number stands still. Every frame carries a number its
//    transmitter counts up; a tool that sends a prepared frame again and again leaves the
//    same number in all of them. A network whose announcements keep one number is not a
//    network: it is such a tool, whichever it is. The number itself tells which, when it
//    is a known one.
//  - Network names from a list a tool brings along.
//
// The last two also find fake networks that are too few for the flood rules.
//
// As with the rest of the guard, the counting is done where the frames arrive (the radio
// task). No hardware dependencies.

namespace guard {

// What is needed of an announcement here, beyond what Beacon holds.
struct Announcement {
  uint8_t network[6];
  char name[NETWORK_NAME_SIZE];
  uint16_t sequence;        // the running number, with its fragment part, as it is in the frame
  bool marked_repeat;       // sent again because nobody answered: the same number is in order then
  bool pwnagotchi;          // sent the way a Pwnagotchi announces itself
  char unit_name[NETWORK_NAME_SIZE];   // the name such a unit gives itself; "" when it cannot be read
};

// Completes what readBeacon() read of the same frame. 'frame' must be the frame 'beacon'
// was read from.
void readAnnouncement(const uint8_t* frame, size_t len, const Beacon& beacon, Announcement& dest);

// What was heard since the main loop last asked, and how things stand now.
struct ToolReport {
  // A Pwnagotchi announcing itself: the latest one heard.
  uint16_t pwnagotchi_heard;      // its announcements; stops at 65535
  uint8_t pwnagotchi_unit[6];     // the unit's own address
  char pwnagotchi_name[NETWORK_NAME_SIZE];
  int8_t pwnagotchi_rssi;         // strongest reception, dBm
  uint8_t pwnagotchi_channel;     // where that was

  // A network under the name of a tool's own network: the latest one heard.
  uint16_t own_heard;
  uint8_t own_tool;               // Tool
  uint8_t own_address[6];
  char own_name[NETWORK_NAME_SIZE];
  int8_t own_rssi;
  uint8_t own_channel;

  // Networks whose running number stands still.
  uint16_t standing_now;          // different ones heard within the last TOOL_RECENT_SECONDS
  uint16_t standing_heard;        // their announcements since last asked
  uint8_t standing_tool;          // the tool that writes the number of the latest; TOOL_NONE = not a known one
  int8_t standing_rssi;
  uint8_t standing_channel;
  char standing_name[NETWORK_NAME_SIZE];   // the name of the latest that showed one

  // Announcements that carry a number a known tool writes, whichever network they were of.
  uint16_t numbered_heard;
  uint8_t numbered_tool;

  // Names from a tool's list: the list most names of which were heard within the last TOOL_RECENT_SECONDS.
  uint16_t listed_now;            // different names of it
  uint16_t listed_heard;          // announcements with a name of any list since last asked
  uint8_t listed_tool;
  uint8_t listed_list;            // NameList
  int8_t listed_rssi;
  uint8_t listed_channel;
  char listed_name[NETWORK_NAME_SIZE];     // the latest such name
};

const uint32_t TOOL_RECENT_SECONDS = 15;
const int NUMBER_PLACES = 128;   // networks whose latest running number is remembered

// add() runs in the radio task, take() and clear() in the main loop: the owner must not
// let them run at the same time.
class ToolCollector {
public:
  ToolCollector();

  void clear();
  void add(const Announcement& heard, int8_t rssi, uint8_t channel, uint32_t now_millis);
  void take(ToolReport& dest, uint32_t now_millis);   // hands over what was counted and starts afresh

private:
  struct NumberPlace {
    uint8_t address[6];
    uint16_t sequence;
    uint16_t last_heard;   // in units of 1.024 s
    uint8_t used;
    uint8_t standing;      // its latest announcements carried one number
  };

  void restartCounts();
  void noteNumber(const Announcement& heard, int8_t rssi, uint8_t channel, uint16_t now_seconds);

  ToolReport _counted;
  NumberPlace _numbers[NUMBER_PLACES];
  uint16_t _listed_seen[LIST_COUNT][LIST_MAX_NAMES];   // when each name was last heard, in units of 1.024 s
  uint16_t _listed_known[LIST_COUNT];                  // one bit per name: heard at all
};

}  // namespace guard
