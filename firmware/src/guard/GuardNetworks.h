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
// Two things give such a flood away:
//  - many networks that were not there before appear within seconds;
//  - many networks carry one and the same clock. Every announcement holds the clock of
//    its transmitter (microseconds since it was switched on). Access points that have
//    nothing to do with each other each have their own. One device pretending to be many
//    networks has one clock for all of them - and on the ESP32, which most flood tools run
//    on, the chip writes that clock into the frame itself, whatever the tool put there.
//
// A related trick ("karma"): devices keep asking aloud for the networks they know, and the
// attacker answers "that is me" to every name asked for, so that devices connect to him
// by themselves. What gives it away: one address announcing itself under many names. An
// access point answers with its own name only.
//
// As with the disconnect frames, the counting is done where the frames arrive (the
// radio task): a flood of thousands of announcements costs a look into a table each.
//
// No hardware dependencies.

namespace guard {

const size_t NETWORK_NAME_SIZE = 33;    // a network name of up to 32 characters
const int NETWORK_CHANNEL_COUNT = 13;   // 2.4 GHz channels 1..13

// A network announcing itself: in a beacon, or in its answer to a device that searches
// for networks.
struct Beacon {
  uint8_t network[6];             // the address of its access point
  char name[NETWORK_NAME_SIZE];   // printable ASCII, any other byte as '?'; "" when hidden or unreadable
  uint64_t clock;                 // the transmitter's clock at the moment of sending, microseconds
  uint8_t channel;                // the channel the network says it is on; 0 = not said
};

// Reads a beacon or an answer to a search (802.11 management frame from its frame control
// field on, without the checksum). False for any other frame and for one too short.
bool readBeacon(const uint8_t* frame, size_t len, Beacon& dest);

// One place in the table of networks heard. 16 bytes.
struct KnownNetwork {
  uint8_t address[6];
  uint16_t last_heard;    // in units of 1.024 s
  uint8_t heard_slot;     // the 4-second slot in which it was last counted
  uint8_t crowd;          // the crowd it appeared in (see NetworkCollector); 0 = it came alone
  uint8_t times_heard;    // stops at 255
  uint8_t used;
  uint8_t clock_group;    // the group of networks with one clock it was last counted in; 0 = none
  uint8_t clock_slot;     // the 8-second slot in which it was last counted there
  uint16_t name_hash;     // of the name it last gave; 0 = none yet (a hidden name is none)
};

// What happened since the main loop last asked.
struct NetworkReport {
  uint16_t new_networks;       // heard for the first time, or again after a long silence; stops at 65535
  uint16_t crowd_heard;        // networks of the current crowd heard again, each at most once in 4 s
  uint8_t new_per_channel[NETWORK_CHANNEL_COUNT];   // where the new ones were heard; each stops at 255
  int8_t strongest_rssi;       // among the new ones, dBm; -128 when there were none
  char latest_name[NETWORK_NAME_SIZE];   // name of the latest new network that showed one; "" = none

  // The largest group of networks that carry one clock, as it is now (not "since last asked"):
  uint8_t one_clock_id;        // tells one group from another; 0 = there is no group
  uint16_t one_clock_now;      // different networks of it heard in the current 8 seconds
  uint16_t one_clock_recent;   // ... or in the 8 seconds before, whichever is more
  uint16_t one_clock_heard;    // announcements with this clock since last asked; stops at 65535
  uint32_t one_clock_total;    // different networks that have carried this clock since it appeared
  int8_t one_clock_rssi;       // strongest reception, dBm
  uint8_t one_clock_channel;   // where that was
  char one_clock_name[NETWORK_NAME_SIZE];   // the name of one of them; "" = none seen

  // The address that gave the most different network names within the last minute, as it is now:
  uint8_t names_id;            // tells one such address from another; 0 = no address gave two names
  uint8_t names_address[6];
  uint16_t names_recent;       // different names within the last minute
  uint32_t names_total;        // names counted since it gave its second one
  uint16_t names_heard;        // times it changed its name since last asked; stops at 65535
  int8_t names_rssi;           // strongest reception, dBm
  uint8_t names_channel;       // where that was
  char names_examples[2][NETWORK_NAME_SIZE];   // the latest two of the names
};

const uint32_t NETWORK_FORGET_SECONDS = 600;   // not heard for this long: counts as new when it returns
const int CROWD_BIRTHS = 8;                    // new networks within 4 to 8 seconds that make a crowd

// Two announcements carry "one clock" when clock minus time of reception agrees to within
// this much. Measured on 2026-12-04: networks of one ESP32 agree to the microsecond and
// drift by 0.3 ms in 24 s against our clock; the closest two real networks were 8 ms apart
// (two names of one router), all others 0.7 s and more.
const uint32_t ONE_CLOCK_TOLERANCE_MICROS = 2000;
// Clocks followed at the same time. A group of one is given up when there are more
// clocks around than this; a group forms when its second network is heard before that
// many other clocks were.
const int CLOCK_GROUPS = 48;

// One address, many names.
const int NAME_GIVERS = 6;                     // addresses followed after they gave a second name
const int NAMES_FOLLOWED = 16;                 // names remembered for each of them
const uint32_t NAMES_WINDOW_SECONDS = 60;      // "recent" for a name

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
//
// One clock. Every announcement is put into a group by its clock: the same difference
// between the clock and our time of reception as the group's latest (so a clock that runs
// a little faster or slower than ours is followed), or exactly the same clock value (a
// tool that sends a clock standing still). Each group counts the different networks heard
// in it per 8 seconds. A network of its own is a group of one; with more clocks around
// than groups, the smallest and longest unheard group makes room, so a group that many
// networks share stays.
//
// Many names. The table remembers which name each network last gave. A network that
// gives another one is followed from then on: the different names it gave within the last
// minute are counted.
class NetworkCollector {
public:
  NetworkCollector();

  // 'table' holds 'capacity' places (a multiple of 4), all zero, and must stay valid.
  // Without a table nothing is counted.
  void setTable(KnownNetwork* table, int capacity);
  void clear();   // forgets every network and what was counted

  // 'received_micros': when the frame arrived, by any clock of ours that counts
  // microseconds steadily (only differences matter; it may wrap around).
  void add(const Beacon& beacon, int8_t rssi, uint8_t channel, uint32_t now_millis, uint32_t received_micros);
  void take(NetworkReport& dest, uint32_t now_millis);   // hands over what was counted and starts afresh
  void newCrowd(bool was_a_flood);

private:
  struct ClockGroup {
    uint32_t offset;       // clock minus time of reception at the latest announcement, low 32 bits
    uint64_t clock;        // the clock value of that announcement
    uint32_t total;        // different networks counted in it since the clock appeared (or came back)
    uint16_t this_slot;    // different networks heard in the current 8 seconds
    uint16_t last_slot;    // ... in the 8 seconds before
    uint16_t last_heard;   // in units of 1.024 s
    uint16_t heard;        // announcements since the main loop last asked
    uint8_t slot;          // which 8 seconds 'this_slot' is about
    uint8_t id;            // 1..255
    int8_t rssi;
    uint8_t channel;
    bool used;
  };

  struct NameGiver {
    bool used;
    uint8_t id;            // 1..255
    uint8_t address[6];
    uint16_t names[NAMES_FOLLOWED];   // hashes; 0 = place free
    uint16_t seen[NAMES_FOLLOWED];    // when each was last given, in units of 1.024 s
    uint32_t total;
    uint16_t heard;        // changes of name since the main loop last asked
    uint16_t last_heard;
    int8_t rssi;
    uint8_t channel;
    uint8_t next_example;
    char examples[2][NETWORK_NAME_SIZE];
  };

  void restart();
  void noteName(KnownNetwork& network, const Beacon& beacon, int8_t rssi, uint8_t channel, uint16_t now_seconds);
  NameGiver* giverOf(const uint8_t* address, uint16_t now_seconds);
  void noteClock(KnownNetwork& network, const Beacon& beacon, int8_t rssi, uint8_t channel, uint32_t now_millis,
                 uint32_t received_micros);
  ClockGroup* groupOf(uint32_t offset, uint64_t clock, uint8_t slot, uint16_t now_seconds);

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

  ClockGroup _clock_groups[CLOCK_GROUPS];
  uint8_t _next_group_id;
  char _group_name[NETWORK_NAME_SIZE];   // the name of a network of the group below
  uint8_t _group_name_id;

  NameGiver _name_givers[NAME_GIVERS];
  uint8_t _next_giver_id;
};

// The name and the channel of each network heard, for the alerts that speak of a network:
// disconnect frames carry only its address. Kept where the announcements arrive (note() runs
// in the radio task, find() in the main loop: the owner must not let them run at the same
// time). A fixed table of rows of four places, the row following from the address. When a
// row is full, a network heard only once makes room before one heard repeatedly (a flood of
// ever-new addresses does not push the real surroundings out), then the one unheard longest.
struct NetworkName {
  uint8_t address[6];
  uint8_t channel;                // the network's own channel; 0 = not known
  char name[NETWORK_NAME_SIZE];   // "" = hidden or not known
};

class NetworkNames {
public:
  static const int CAPACITY = 128;

  NetworkNames() { clear(); }
  void clear();

  // A network announced itself. 'heard_on': where, for a network that does not say its channel.
  // A hidden name does not wipe out one it gave before.
  void note(const Beacon& beacon, uint8_t heard_on);
  // What another radio found out about a network (see unitlink::RemoteRadio).
  void put(const NetworkName& known);
  bool find(const uint8_t* address, NetworkName& dest) const;

private:
  struct Place {
    NetworkName known;
    uint32_t used;     // when it was last heard, in notes counted
    uint8_t times;     // times heard, stops at 255; 0 = the place is free
  };
  static const int ROW = 4;
  Place* placeFor(const uint8_t* address);   // its own place, or the one it gets

  Place _places[CAPACITY];
  uint32_t _counter;
};

}  // namespace guard
