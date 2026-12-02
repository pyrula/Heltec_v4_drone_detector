#pragma once

#include <stddef.h>
#include <stdint.h>

// Decoder for drone Remote ID broadcasts (ASTM F3411 / ASD-STAN EN 4709-002,
// "Open Drone ID"), as received over
//   - WiFi beacons (vendor element FA-0B-BC, type 0x0D),
//   - WiFi NAN service discovery frames (service "org.opendroneid.remoteid"),
//   - Bluetooth 4 advertisements (service data 0xFFFA, application code 0x0D).
//
// No hardware or operating system dependencies. Tested on a PC against frames built
// by the reference implementation (opendroneid-core-c), with which it shares no code.

namespace rid {

const size_t MESSAGE_SIZE = 25;
const size_t ID_SIZE = 20;
const size_t TEXT_SIZE = 23;
const int MAX_PACK_MESSAGES = 9;
const int MAX_BASIC_IDS = 2;

enum IdType : uint8_t {
  ID_TYPE_NONE = 0,
  ID_TYPE_SERIAL_NUMBER = 1,       // ANSI/CTA-2063-A serial number of the drone
  ID_TYPE_CAA_REGISTRATION = 2,    // registration issued by an aviation authority
  ID_TYPE_UTM_UUID = 3,
  ID_TYPE_SPECIFIC_SESSION = 4,
};

enum Status : uint8_t {
  STATUS_UNDECLARED = 0,
  STATUS_GROUND = 1,
  STATUS_AIRBORNE = 2,
  STATUS_EMERGENCY = 3,
  STATUS_SYSTEM_FAILURE = 4,
};

enum OperatorLocationType : uint8_t {
  OPERATOR_AT_TAKEOFF = 0,   // the position is where the drone took off
  OPERATOR_LIVE = 1,         // live position of the pilot
  OPERATOR_FIXED = 2,
};

struct BasicId {
  uint8_t id_type;
  uint8_t ua_type;
  char id[2 * ID_SIZE + 1];   // text; binary identifiers (UUID, session) as hex
};

struct Location {
  uint8_t status;
  uint8_t height_type;        // 0 = above take-off point, 1 = above ground

  bool position_valid;
  int32_t lat_e7;             // degrees * 10^7
  int32_t lon_e7;

  bool direction_valid;
  uint16_t direction_deg;     // 0..359, clockwise from true north

  bool speed_valid;
  float speed_mps;            // horizontal

  bool vertical_speed_valid;
  float vertical_speed_mps;   // positive = climbing

  bool alt_baro_valid;
  float alt_baro_m;
  bool alt_geo_valid;
  float alt_geo_m;            // above the WGS84 ellipsoid
  bool height_valid;
  float height_m;             // see height_type

  bool timestamp_valid;
  float timestamp_s;          // seconds after the full hour (UTC)
};

struct System {
  uint8_t operator_location_type;
  uint8_t classification_type;   // 1 = EU
  uint8_t category_eu;           // 1 open, 2 specific, 3 certified
  uint8_t class_eu;              // 1 = C0 ... 7 = C6

  bool operator_position_valid;
  int32_t operator_lat_e7;
  int32_t operator_lon_e7;

  bool operator_alt_valid;
  float operator_alt_geo_m;

  uint16_t area_count;
  uint16_t area_radius_m;
  uint32_t timestamp;            // seconds since 2019-01-01 00:00 UTC
};

struct OperatorId {
  uint8_t type;
  char id[ID_SIZE + 1];
};

struct SelfId {
  uint8_t type;
  char text[TEXT_SIZE + 1];
};

enum Presence : uint8_t {
  HAS_BASIC_ID = 0x01,
  HAS_LOCATION = 0x02,
  HAS_SYSTEM = 0x04,
  HAS_OPERATOR_ID = 0x08,
  HAS_SELF_ID = 0x10,
  HAS_AUTH = 0x20,       // an authentication message was present (its content is not decoded)
};

// What one received frame told us. A Bluetooth 4 advertisement carries a single
// message, so most fields stay empty; a WiFi frame carries a pack with several.
struct Report {
  uint8_t present;                 // Presence bits
  uint8_t protocol_version;
  uint8_t message_counter;         // transport counter, increments with each new content
  uint8_t skipped_messages;        // messages of a pack that were unknown or damaged

  uint8_t basic_id_count;
  BasicId basic_ids[MAX_BASIC_IDS];
  Location location;
  System system;
  OperatorId operator_id;
  SelfId self_id;

  // The identifier to show: the serial number if there is one, else the first one. NULL if none.
  const BasicId* primaryId() const;
};

enum Result {
  NOT_REMOTE_ID,   // the frame has nothing to do with Remote ID
  DECODED,         // 'report' is filled in
  MALFORMED,       // announced itself as Remote ID but is damaged or nonsensical
};

void clear(Report& report);

// One 25-byte message, or a message pack. Fields are added to 'report'.
Result decodeMessage(const uint8_t* data, size_t len, Report& report);
Result decodeMessagePack(const uint8_t* data, size_t len, Report& report);

// A whole frame as it comes from the radio. 'report' is cleared first.
// Bluetooth: the advertisement payload (a list of length/type/data elements).
// WiFi: the 802.11 management frame from its frame control field on, without the FCS.
Result decodeBleAdvertisement(const uint8_t* payload, size_t len, Report& report);
Result decodeWifiFrame(const uint8_t* frame, size_t len, Report& report);

// Cheap tests for the radio callbacks: does this frame carry Remote ID at all?
bool isBleRemoteId(const uint8_t* payload, size_t len);
bool isWifiRemoteId(const uint8_t* frame, size_t len);

// Transmitter address of a WiFi management frame (6 bytes), or NULL if the frame is too short.
const uint8_t* wifiSourceAddress(const uint8_t* frame, size_t len);

const char* uaTypeName(uint8_t ua_type);     // "multirotor", "aeroplane", ...
const char* statusName(uint8_t status);      // "airborne", "ground", ...

}  // namespace rid
