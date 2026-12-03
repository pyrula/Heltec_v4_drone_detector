#pragma once

#include <stddef.h>
#include <stdint.h>

// What the WiFi guard takes from the radio: the frames that tell a device "you are
// disconnected" (deauthentication, disassociation), counted per network.
//
// An attacker sends them in bulk with a faked sender, to throw devices off their
// network: as a nuisance, or to catch the login that follows when they reconnect.
//
// The counting is done where the frames arrive (the radio task), so that a flood of
// thousands of frames costs a few counters and never fills the queue that carries
// drone frames to the main loop.
//
// No hardware dependencies.

namespace guard {

enum DisconnectKind : uint8_t {
  DISCONNECT_DEAUTH = 0,
  DISCONNECT_DISASSOC = 1,
};

struct Disconnect {
  uint8_t kind;          // DisconnectKind
  bool to_everyone;      // addressed to all devices of the network at once
  uint8_t network[6];    // the network (its access point's address) the frame is about
  uint16_t reason;       // reason code; 0 when the frame carries none that can be read
};

// Reads a deauthentication or disassociation frame (802.11 management frame from its
// frame control field on, without the checksum). False for any other frame.
bool readDisconnect(const uint8_t* frame, size_t len, Disconnect& dest);

const int DISCONNECT_BUCKETS = 16;

struct DisconnectBucket {
  uint8_t network[6];
  uint8_t channel;        // where it was heard loudest: frames are also heard, weaker, on the channels next to their own
  int8_t strongest_rssi;  // dBm
  uint16_t frames;        // all of them; stops at 65535
  uint16_t to_everyone;   // of those: addressed to all devices
  uint16_t deauth;        // of those: deauthentications (the rest are disassociations)
};

// What was heard since the main loop last asked.
struct DisconnectReport {
  uint8_t count;                           // buckets in use
  DisconnectBucket buckets[DISCONNECT_BUCKETS];
  uint32_t other_frames;                   // frames about further networks, when more were hit than the table holds
  int8_t other_strongest_rssi;
};

// Counts between two visits of the main loop. add() runs in the radio task and take()
// in the main loop: the owner must not let them run at the same time.
class DisconnectCollector {
public:
  DisconnectCollector();

  void add(const Disconnect& frame, int8_t rssi, uint8_t channel);
  void take(DisconnectReport& dest);   // hands over what was counted and starts afresh

private:
  DisconnectReport _counted;
};

}  // namespace guard
