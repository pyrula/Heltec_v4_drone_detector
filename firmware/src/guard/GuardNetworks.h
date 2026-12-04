#pragma once

#include <stddef.h>
#include <stdint.h>

// What the WiFi guard takes from the radio about the networks themselves: how many
// networks that were not there before show up.
//
// A flood of fake networks ("beacon flood") fills the list of WiFi networks on every
// phone and laptop nearby with dozens or thousands of made-up names. The attacker's
// tool announces networks that do not exist: either a fixed list of them, again and
// again, or a new made-up address with every frame.
//
// As with the disconnect frames, the counting is done where the frames arrive (the
// radio task): a flood of thousands of announcements costs a look into a table each.
//
// No hardware dependencies.

namespace guard {

const size_t NETWORK_NAME_SIZE = 33;    // a network name of up to 32 characters
const int NETWORK_CHANNEL_COUNT = 13;   // 2.4 GHz channels 1..13

// A network announcing itself.
struct Beacon {
  uint8_t network[6];             // the address of its access point
  char name[NETWORK_NAME_SIZE];   // printable ASCII, any other byte as '?'; "" when hidden or unreadable
};

// Reads a beacon (802.11 management frame from its frame control field on, without the
// checksum). False for any other frame and for one too short to be a beacon.
bool readBeacon(const uint8_t* frame, size_t len, Beacon& dest);

// One place in the table of networks heard. 12 bytes.
struct KnownNetwork {
  uint8_t address[6];
  uint16_t last_heard;    // in units of 1.024 s
  uint8_t heard_slot;     // the 4-second slot in which it was last counted
  uint8_t crowd;          // the crowd it appeared in (see NetworkCollector); 0 = it came alone
  uint8_t times_heard;    // stops at 255
  uint8_t used;
};

// What happened since the main loop last asked.
struct NetworkReport {
  uint16_t new_networks;       // heard for the first time, or again after a long silence; stops at 65535
  uint16_t crowd_heard;        // networks of the current crowd heard again, each at most once in 4 s
  uint8_t new_per_channel[NETWORK_CHANNEL_COUNT];   // where the new ones were heard; each stops at 255
  int8_t strongest_rssi;       // among the new ones, dBm; -128 when there were none
  char latest_name[NETWORK_NAME_SIZE];   // name of the latest new network that showed one; "" = none
};

const uint32_t NETWORK_FORGET_SECONDS = 600;   // not heard for this long: counts as new when it returns
const int CROWD_BIRTHS = 8;                    // new networks within 4 to 8 seconds that make a crowd

// Keeps the table of networks heard. add() runs in the radio task, the rest in the main
// loop: the owner must not let them run at the same time.
//
// The table is a fixed number of rows of four places; a network's row follows from its
// address. When a row is full, the place given up is one of a network heard only once
// (what a flood of ever-new addresses leaves behind) before one of a network heard
// repeatedly, so a flood does not push the real surroundings out of the table.
//
// Crowds. When at least CROWD_BIRTHS networks appear within a few seconds, they and those
// that follow as closely are marked as part of a crowd. When such a network is heard again, that is
// reported, so the main loop can tell whether the networks of a flood are still on the
// air after no new ones come. newCrowd() starts a new crowd and says what the one so far
// was: not a flood (its networks are ordinary networks from then on), or a flood that is
// over (its networks are forgotten: should the same ones come back, they are new again).
class NetworkCollector {
public:
  NetworkCollector();

  // 'table' holds 'capacity' places (a multiple of 4), all zero, and must stay valid.
  // Without a table nothing is counted.
  void setTable(KnownNetwork* table, int capacity);
  void clear();   // forgets every network and what was counted

  void add(const Beacon& beacon, int8_t rssi, uint8_t channel, uint32_t now_millis);
  void take(NetworkReport& dest);   // hands over what was counted and starts afresh
  void newCrowd(bool was_a_flood);

private:
  void restart();

  KnownNetwork* _table;
  int _rows;
  NetworkReport _counted;
  uint8_t _crowd;              // 1..255, never 0
  uint8_t _flood_crowds[32];   // one bit per crowd number: it was a flood, and is over
  uint8_t _slot;               // the 4-second slot of the latest frame
  uint16_t _births_this_slot;
  uint16_t _births_last_slot;

  // the latest networks that appeared without being a crowd yet: marked after all when
  // enough others follow them
  struct RecentBirth {
    uint16_t place;   // index into the table
    uint8_t slot;
    bool waiting;
  };
  RecentBirth _recent_births[CROWD_BIRTHS - 1];
  uint8_t _recent_next;
};

}  // namespace guard
