#pragma once

#include <stddef.h>
#include <stdint.h>

#include "GuardNetworks.h"

// Watched networks, and what gives away somebody who pretends to be one of them
// (an "evil twin": a network under the same name, set up so that devices connect to it
// instead of the real one).
//
// The user picks networks to watch from a scan of what is on the air. For each the guard
// remembers its name, its transmitters (a network may have several: a router and its
// repeaters) and how it is protected. From then on every announcement under that name is
// compared with what is remembered. Three things give a twin away:
//  - the name comes from a transmitter that is not among the remembered ones;
//  - a remembered transmitter announces the network with weaker protection than
//    remembered (the usual twin is an open network: nobody but the owner knows the password);
//  - a remembered transmitter is heard with two clocks in turns. Every announcement holds
//    the clock of its transmitter; somebody who copies the address has another clock. A
//    router that restarts takes on a new clock (several, when it restarts its radio more
//    than once while it comes up) and never goes back to the old one; a copy next to the
//    original keeps going back and forth between two clocks.
// A new clock that starts near zero is a transmitter just switched on: told as a restart
// of the network, which is no attack.
//
// As with the rest of the guard, the comparing is done where the frames arrive (the radio
// task). No hardware dependencies.

namespace guard {

/* ------------------------------------ protection ------------------------------------ */

enum Security : uint8_t {
  SECURITY_OPEN = 0,   // also "enhanced open" (OWE): encrypted, but anybody can be the network
  SECURITY_WEP,
  SECURITY_WPA,
  SECURITY_WPA2,       // also WPA2 and WPA3 mixed: as strong as its weakest way in
  SECURITY_WPA3,
};

const char* securityName(uint8_t security);   // "open", "WEP", "WPA", "WPA2", "WPA3"

// How a network says it is protected, read from its beacon or its answer to a search
// (802.11 management frame from its frame control field on, without the checksum). A frame
// too short to say anything reads as open.
uint8_t readSecurity(const uint8_t* frame, size_t len);

/* --------------------------------- the watched networks --------------------------------- */

const int WATCH_CAPACITY = 4;        // networks watched at the same time
const int WATCH_TRANSMITTERS = 8;    // transmitters remembered for each

struct WatchedNetwork {
  char name[NETWORK_NAME_SIZE];
  uint8_t security;                  // Security, as it was when the network was taken in
  uint8_t transmitter_count;
  uint8_t transmitters[WATCH_TRANSMITTERS][6];
};

struct WatchList {
  uint8_t count;
  WatchedNetwork networks[WATCH_CAPACITY];
};

// Fixed-size, versioned record of the list, for keeping it across a restart. Unknown or
// impossible data decodes to false and 'dest' is left empty.
const size_t WATCH_BLOB_SIZE = 4 + WATCH_CAPACITY * (NETWORK_NAME_SIZE + 2 + WATCH_TRANSMITTERS * 6);
void encodeWatchList(const WatchList& src, uint8_t dest[WATCH_BLOB_SIZE]);
bool decodeWatchList(const uint8_t* src, size_t len, WatchList& dest);

/* --------------------------------------- a scan --------------------------------------- */

// One transmitter heard during a scan.
struct ScanEntry {
  uint8_t address[6];
  char name[NETWORK_NAME_SIZE];
  uint8_t security;
  uint8_t channel;        // where it was heard loudest
  int8_t rssi;
  uint8_t used;
};

const int SCAN_NETWORKS = 16;        // networks a scan hands on: the strongest ones

// One network of a scan: the transmitters heard under one name.
struct ScanNetwork {
  char name[NETWORK_NAME_SIZE];
  uint8_t security;                  // the weakest among its transmitters
  uint8_t channel;                   // of its loudest transmitter
  int8_t rssi;
  uint8_t transmitter_count;         // all that were heard, also beyond those kept below
  uint8_t transmitters[WATCH_TRANSMITTERS][6];   // the loudest first
};

struct ScanList {
  uint8_t count;
  ScanNetwork networks[SCAN_NETWORKS];   // the loudest first
};

/* ---------------------------------- what was noticed ---------------------------------- */

// What one announcement tells here.
struct Sighting {
  uint8_t network[6];             // the address of the transmitter
  char name[NETWORK_NAME_SIZE];
  uint8_t security;
  uint64_t clock;                 // the transmitter's clock at the moment of sending, microseconds
  uint32_t received_micros;       // when the frame arrived, by a clock of ours (only differences matter)
};

// One kind of finding about one watched network, since the main loop last asked.
struct WatchFinding {
  uint16_t heard;                 // announcements (for a copy: changes of the clock); stops at 65535
  uint8_t address[6];             // of the latest
  uint8_t security;               // as the latest announced it
  int8_t rssi;                    // strongest reception, dBm
  uint8_t channel;                // where that was
};

struct WatchReport {
  WatchFinding stranger[WATCH_CAPACITY];   // the name from a transmitter that is not remembered
  WatchFinding weaker[WATCH_CAPACITY];     // a remembered transmitter with weaker protection
  WatchFinding copied[WATCH_CAPACITY];     // a remembered transmitter heard with two clocks in turns
  WatchFinding restarted[WATCH_CAPACITY];  // a remembered transmitter with a new clock that starts near zero
};

// Two announcements are of one clock when clock minus time of reception agrees to within
// this (as in NetworkCollector: measured 2026-12-04).
const uint32_t WATCH_CLOCK_TOLERANCE_MICROS = 2000;
// A copy next to the original: the clock of a transmitter goes back to one heard before at
// least this often, each time no longer after the one before than the time below. A new
// clock is no such change (found on the air on 2026-12-16: a router that came up at night
// with several new clocks within seconds was taken for a copy).
const int WATCH_CLOCK_CHANGES = 3;
const uint32_t WATCH_CLOCK_CHANGE_SECONDS = 30;
// A new clock below this: the transmitter was switched on within the last ten minutes.
const uint64_t WATCH_RESTART_CLOCK_MICROS = 600000000ull;

// add() runs in the radio task, everything else in the main loop: the owner must not let
// them run at the same time.
class WatchCollector {
public:
  WatchCollector();

  void clear();   // forgets what was noticed and any scan; the list of watched networks stays
  void setWatchList(const WatchList& list);

  // 'table' holds 'capacity' entries and must stay valid. Without a table a scan finds nothing.
  void setScanTable(ScanEntry* table, int capacity);
  void startScan();                     // from now on every transmitter heard is noted
  void finishScan(ScanList& dest);      // stops noting and hands over the networks, loudest first

  void add(const Sighting& heard, int8_t rssi, uint8_t channel, uint32_t now_millis);
  void take(WatchReport& dest);         // hands over what was noticed and starts afresh

private:
  // The clocks a watched transmitter was last heard with: its own, and whatever else
  // turned up under its address.
  struct ClockTrack {
    uint32_t offset[2];       // clock minus time of reception, low 32 bits
    bool known[2];
    uint8_t latest;           // which of the two the latest announcement had
    uint8_t changes;          // changes from one to the other in a row, each soon after the one before
    uint16_t last_change;     // in units of 1.024 s
  };

  enum ClockSays : uint8_t {
    CLOCK_NOTHING = 0,
    CLOCK_COPIED,      // back to a clock heard before, often enough: a copy next to the original
    CLOCK_RESTARTED,   // a new clock that starts near zero
  };

  void noteScan(const Sighting& heard, int8_t rssi, uint8_t channel);
  ClockSays checkClock(ClockTrack& track, const Sighting& heard, uint16_t now_seconds);

  WatchList _list;
  ClockTrack _clocks[WATCH_CAPACITY][WATCH_TRANSMITTERS];
  WatchReport _noticed;

  ScanEntry* _scan;
  int _scan_capacity;
  bool _scanning;
};

}  // namespace guard
