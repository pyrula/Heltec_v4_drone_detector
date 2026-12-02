#pragma once

#include <stddef.h>
#include <stdint.h>

// Recognising WiFi networks that are typical for drones: by the beginning of the
// network name, or by the maker of the transmitter (the first three bytes of its
// address, as registered with the IEEE).
//
// This is a hint, not a proof. Other devices of the same makers (cameras, remote
// controllers) match too, and anybody can give a hotspot a drone's name. That is why
// such a network is reported as a "possible drone".
//
// To add a pattern, edit the two tables at the top of DronePatterns.cpp.
//
// No hardware dependencies.

namespace det {

const size_t MAX_NETWORK_NAME_LEN = 32;   // the WiFi standard's limit

// What a WiFi network says about itself in a beacon or a probe response.
struct Network {
  uint8_t address[6];                     // of the transmitter
  bool hidden;                            // the name is not broadcast
  uint8_t channel;                        // the channel the network says it is on; 0 = it does not say
  char name[MAX_NETWORK_NAME_LEN + 1];    // printable ASCII; any other byte is shown as '?'
};

enum MatchedBy : uint8_t {
  MATCHED_BY_NAME = 0x01,
  MATCHED_BY_MAKER = 0x02,
};

struct DroneMatch {
  uint8_t matched_by;   // MatchedBy bits
  const char* label;    // "DJI Tello" for a name, "maker DJI" for an address; a constant, never NULL
};

// Reads the network name out of a beacon or probe response (802.11 management frame
// without checksum). False for any other frame and for a damaged one.
bool readNetwork(const uint8_t* frame, size_t len, Network& dest);

// True when the network looks like a drone's; 'dest' then says why.
bool matchDroneNetwork(const Network& network, DroneMatch& dest);

// A network is also heard, weaker, on the channels next to its own. Those frames would
// make its signal strength look as if it changed, so only frames heard on the channel
// the network names are used. A network that names no channel, or one outside 1..13,
// is taken wherever it is heard.
bool heardOnOwnChannel(const Network& network, uint8_t heard_on_channel);

// All steps at once, for the radio side to pre-select frames.
bool isPossibleDroneFrame(const uint8_t* frame, size_t len, uint8_t heard_on_channel);

}  // namespace det
