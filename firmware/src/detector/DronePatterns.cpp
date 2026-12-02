#include "DronePatterns.h"

#include <string.h>

namespace det {

/* ------------------------------------ the tables ------------------------------------ */

// Beginning of the network name, compared without regard to upper and lower case.
// Sources: the makers' user manuals and the list of the Kismet project (kismet_uav.conf).
struct NamePattern {
  const char* prefix;
  const char* label;
};

static const NamePattern NAME_PATTERNS[] = {
  { "TELLO-", "DJI Tello" },
  { "RMTT-", "DJI RoboMaster TT" },
  { "Spark-", "DJI Spark" },
  { "Mavic-", "DJI Mavic" },
  { "Mavic_", "DJI Mavic" },
  { "DJI-MAVIC3", "DJI Mavic 3" },
  { "DJI-MINI3-Pro-", "DJI Mini 3 Pro" },
  { "Phantom3_", "DJI Phantom 3" },
  { "BebopDrone", "Parrot Bebop" },
  { "Bebop2", "Parrot Bebop 2" },
  { "Anafi-", "Parrot Anafi" },
  { "ardrone_", "Parrot AR.Drone" },
  { "ardrone2_", "Parrot AR.Drone 2" },
  { "SkyController", "Parrot controller" },
  { "SoloLink_", "3DR Solo" },
  { "FPV_WIFI_", "toy drone" },
  { "YD-UFO-", "toy drone" },
  { "YD_UFO_", "toy drone" },
  { "XBM-720P-", "toy drone" },
  { "Propel Sky Rider", "toy drone" },
  { "Propel HD Video Drone", "toy drone" },
  { "Sky Rider Vox-", "toy drone" },
  { "360 Flight-", "toy drone" },
  { "360-L Flight-", "toy drone" },
};

// First three bytes of the transmitter's address. Source: the IEEE registry
// (standards-oui.ieee.org), read on 2026-12-02. Only the companies that build the
// aircraft: DJI Osmo, DJI Ronin and DJI Baiwang (cameras, gimbals) are left out.
struct MakerPrefix {
  uint8_t prefix[3];
  const char* label;
};

static const char MAKER_DJI[] = "maker DJI";
static const char MAKER_PARROT[] = "maker Parrot";
static const char MAKER_SKYDIO[] = "maker Skydio";

static const MakerPrefix MAKER_PREFIXES[] = {
  { { 0x04, 0xA8, 0x5A }, MAKER_DJI },
  { { 0x0C, 0x9A, 0xE6 }, MAKER_DJI },
  { { 0x34, 0xD2, 0x62 }, MAKER_DJI },
  { { 0x48, 0x1C, 0xB9 }, MAKER_DJI },
  { { 0x4C, 0x43, 0xF6 }, MAKER_DJI },
  { { 0x58, 0xB8, 0x58 }, MAKER_DJI },
  { { 0x60, 0x60, 0x1F }, MAKER_DJI },
  { { 0x88, 0x29, 0x85 }, MAKER_DJI },
  { { 0x8C, 0x58, 0x23 }, MAKER_DJI },
  { { 0xE4, 0x7A, 0x2C }, MAKER_DJI },
  { { 0x00, 0x12, 0x1C }, MAKER_PARROT },
  { { 0x00, 0x26, 0x7E }, MAKER_PARROT },
  { { 0x90, 0x03, 0xB7 }, MAKER_PARROT },
  { { 0x90, 0x3A, 0xE6 }, MAKER_PARROT },
  { { 0xA0, 0x14, 0x3D }, MAKER_PARROT },
  { { 0x38, 0x1D, 0x14 }, MAKER_SKYDIO },
};

/* ------------------------------------- matching ------------------------------------- */

static char lowerCase(char c) {
  return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static bool startsWith(const char* text, const char* prefix) {
  while (*prefix) {
    if (lowerCase(*text) != lowerCase(*prefix)) {   // also ends at the end of 'text'
      return false;
    }
    text++;
    prefix++;
  }
  return true;
}

bool matchDroneNetwork(const Network& network, DroneMatch& dest) {
  dest.matched_by = 0;
  dest.label = "";

  for (size_t i = 0; i < sizeof(MAKER_PREFIXES) / sizeof(MAKER_PREFIXES[0]); i++) {
    if (memcmp(network.address, MAKER_PREFIXES[i].prefix, 3) == 0) {
      dest.matched_by |= MATCHED_BY_MAKER;
      dest.label = MAKER_PREFIXES[i].label;
      break;
    }
  }
  if (!network.hidden) {
    for (size_t i = 0; i < sizeof(NAME_PATTERNS) / sizeof(NAME_PATTERNS[0]); i++) {
      if (startsWith(network.name, NAME_PATTERNS[i].prefix)) {
        dest.matched_by |= MATCHED_BY_NAME;
        dest.label = NAME_PATTERNS[i].label;   // the name says more than the maker
        break;
      }
    }
  }
  return dest.matched_by != 0;
}

/* -------------------------------------- frames -------------------------------------- */

static const size_t MANAGEMENT_HEADER_SIZE = 24;
static const size_t BEACON_FIXED_FIELDS_SIZE = 12;   // timestamp, interval, capabilities
static const uint8_t FRAME_TYPE_MASK = 0x0C;         // 0 = management
static const uint8_t SUBTYPE_PROBE_RESPONSE = 5;
static const uint8_t SUBTYPE_BEACON = 8;
static const uint8_t ELEMENT_NETWORK_NAME = 0;
static const uint8_t ELEMENT_CHANNEL = 3;
static const uint8_t LAST_SCANNED_CHANNEL = 13;

bool readNetwork(const uint8_t* frame, size_t len, Network& dest) {
  if (len < MANAGEMENT_HEADER_SIZE + BEACON_FIXED_FIELDS_SIZE) {
    return false;
  }
  uint8_t subtype = (uint8_t)(frame[0] >> 4);
  if ((frame[0] & FRAME_TYPE_MASK) != 0 || (subtype != SUBTYPE_BEACON && subtype != SUBTYPE_PROBE_RESPONSE)) {
    return false;
  }

  // a list of elements: identifier, length, content
  bool name_found = false;
  dest.channel = 0;
  size_t offset = MANAGEMENT_HEADER_SIZE + BEACON_FIXED_FIELDS_SIZE;
  while (offset + 2 <= len) {
    uint8_t element_id = frame[offset];
    size_t element_len = frame[offset + 1];
    const uint8_t* content = &frame[offset + 2];
    if (offset + 2 + element_len > len) {
      break;   // cut off, here or by the sender: what was read so far has to do
    }
    if (element_id == ELEMENT_NETWORK_NAME && !name_found) {
      if (element_len > MAX_NETWORK_NAME_LEN) {
        return false;
      }
      name_found = true;
      memcpy(dest.address, &frame[10], sizeof(dest.address));
      dest.hidden = true;   // an empty name, or one blanked out with zero bytes
      for (size_t i = 0; i < element_len; i++) {
        uint8_t c = content[i];
        if (c != 0) {
          dest.hidden = false;
        }
        dest.name[i] = c >= 0x20 && c < 0x7F ? (char)c : '?';
      }
      dest.name[dest.hidden ? 0 : element_len] = 0;
    } else if (element_id == ELEMENT_CHANNEL && element_len == 1) {
      dest.channel = content[0];
      if (name_found) {
        break;   // nothing else is of interest
      }
    }
    offset += 2 + element_len;
  }
  return name_found;
}

bool heardOnOwnChannel(const Network& network, uint8_t heard_on_channel) {
  if (network.channel == 0 || network.channel > LAST_SCANNED_CHANNEL) {
    return true;
  }
  return network.channel == heard_on_channel;
}

bool isPossibleDroneFrame(const uint8_t* frame, size_t len, uint8_t heard_on_channel) {
  Network network;
  DroneMatch match;
  return readNetwork(frame, len, network) && heardOnOwnChannel(network, heard_on_channel) &&
         matchDroneNetwork(network, match);
}

}  // namespace det
