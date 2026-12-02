#include "RemoteId.h"

#include <stdio.h>
#include <string.h>

namespace rid {

/* ----------------------------- message format constants ----------------------------- */

enum MessageType : uint8_t {
  MESSAGE_BASIC_ID = 0x0,
  MESSAGE_LOCATION = 0x1,
  MESSAGE_AUTH = 0x2,
  MESSAGE_SELF_ID = 0x3,
  MESSAGE_SYSTEM = 0x4,
  MESSAGE_OPERATOR_ID = 0x5,
  MESSAGE_PACK = 0xF,
};

static const size_t PACK_HEADER_SIZE = 3;   // type/version, message size, message count

static const int32_t MAX_LAT_E7 = 900000000;
static const int32_t MAX_LON_E7 = 1800000000;

static const float SPEED_UNKNOWN = 255.0f;
static const float VERTICAL_SPEED_UNKNOWN = 63.0f;
static const uint16_t ALTITUDE_UNKNOWN_ENCODED = 0;   // decodes to -1000 m
static const uint16_t TIMESTAMP_UNKNOWN_ENCODED = 0xFFFF;
static const uint16_t TIMESTAMP_MAX_ENCODED = 36000;  // tenths of a second in one hour

/* ------------------------------ transport constants ------------------------------ */

static const uint8_t BLE_AD_SERVICE_DATA_16 = 0x16;
static const uint8_t ODID_APP_CODE = 0x0D;
static const uint8_t BLE_SERVICE_UUID[2] = { 0xFA, 0xFF };   // 0xFFFA, little endian

static const size_t WIFI_HEADER_SIZE = 24;
static const size_t WIFI_BEACON_FIXED_SIZE = 12;   // timestamp, interval, capabilities
static const uint8_t WIFI_SUBTYPE_PROBE_RESPONSE = 5;
static const uint8_t WIFI_SUBTYPE_BEACON = 8;
static const uint8_t WIFI_SUBTYPE_ACTION = 13;

static const uint8_t ELEMENT_VENDOR_SPECIFIC = 0xDD;
static const uint8_t ODID_WIFI_OUI[3] = { 0xFA, 0x0B, 0xBC };

static const uint8_t ACTION_CATEGORY_PUBLIC = 0x04;
static const uint8_t ACTION_VENDOR_SPECIFIC = 0x09;
static const uint8_t WFA_OUI[3] = { 0x50, 0x6F, 0x9A };
static const uint8_t WFA_OUI_TYPE_NAN = 0x13;
static const uint8_t NAN_ATTRIBUTE_SERVICE_DESCRIPTOR = 0x03;
// first 6 bytes of SHA-256("org.opendroneid.remoteid")
static const uint8_t ODID_NAN_SERVICE_ID[6] = { 0x88, 0x69, 0x19, 0x9D, 0x92, 0x09 };

static const uint8_t NAN_CONTROL_MATCHING_FILTER = 0x04;
static const uint8_t NAN_CONTROL_RESPONSE_FILTER = 0x08;
static const uint8_t NAN_CONTROL_SERVICE_INFO = 0x10;
static const uint8_t NAN_CONTROL_BINDING_BITMAP = 0x40;

/* ----------------------------------- helpers ----------------------------------- */

static uint16_t readU16(const uint8_t* data) {
  return (uint16_t)(data[0] | (data[1] << 8));
}

static uint32_t readU32(const uint8_t* data) {
  return (uint32_t)data[0] | ((uint32_t)data[1] << 8) | ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
}

static int32_t readI32(const uint8_t* data) {
  return (int32_t)readU32(data);
}

static bool positionInRange(int32_t lat_e7, int32_t lon_e7) {
  return lat_e7 >= -MAX_LAT_E7 && lat_e7 <= MAX_LAT_E7 && lon_e7 >= -MAX_LON_E7 && lon_e7 <= MAX_LON_E7;
}

static float decodeAltitude(uint16_t encoded) {
  return encoded * 0.5f - 1000.0f;
}

// Copies a NUL-padded text field. Returns false when it holds anything but printable
// ASCII followed by padding, which real identifiers never do.
static bool copyAsciiField(const uint8_t* field, size_t field_size, char* dest) {
  size_t len = 0;
  while (len < field_size && field[len] != 0) {
    if (field[len] < 0x20 || field[len] > 0x7E) {
      return false;
    }
    dest[len] = (char)field[len];
    len++;
  }
  for (size_t i = len; i < field_size; i++) {
    if (field[i] != 0) {
      return false;   // text after the terminator
    }
  }
  dest[len] = 0;
  return true;
}

// Binary identifiers as upper-case hex, without the trailing zero padding.
static void copyHexField(const uint8_t* field, size_t field_size, char* dest) {
  size_t len = field_size;
  while (len > 1 && field[len - 1] == 0) {
    len--;
  }
  for (size_t i = 0; i < len; i++) {
    snprintf(&dest[2 * i], 3, "%02X", field[i]);
  }
  dest[2 * len] = 0;
}

/* ------------------------------- single messages ------------------------------- */

static bool decodeBasicId(const uint8_t* message, Report& report) {
  BasicId basic;
  basic.id_type = message[1] >> 4;
  basic.ua_type = message[1] & 0x0F;

  const uint8_t* field = &message[2];
  if (basic.id_type == ID_TYPE_NONE) {
    return true;   // a valid message that identifies nothing: no entry
  }
  if (basic.id_type == ID_TYPE_SERIAL_NUMBER || basic.id_type == ID_TYPE_CAA_REGISTRATION) {
    if (!copyAsciiField(field, ID_SIZE, basic.id) || basic.id[0] == 0) {
      return false;
    }
  } else {
    copyHexField(field, ID_SIZE, basic.id);
  }

  for (int i = 0; i < report.basic_id_count; i++) {   // the same ID repeated in one pack
    if (report.basic_ids[i].id_type == basic.id_type && strcmp(report.basic_ids[i].id, basic.id) == 0) {
      return true;
    }
  }
  if (report.basic_id_count < MAX_BASIC_IDS) {
    report.basic_ids[report.basic_id_count++] = basic;
    report.present |= HAS_BASIC_ID;
  }
  return true;
}

static bool decodeLocation(const uint8_t* message, Report& report) {
  Location location;
  memset(&location, 0, sizeof(location));

  uint8_t flags = message[1];
  bool speed_coarse = (flags & 0x01) != 0;
  bool direction_east = (flags & 0x02) != 0;   // adds 180 degrees
  location.height_type = (flags >> 2) & 0x01;
  location.status = flags >> 4;

  // 361 is the official "unknown"; anything else from 360 up is treated the same way
  // rather than throwing away a message that still has a usable position
  uint16_t direction = (uint16_t)message[2] + (direction_east ? 180 : 0);
  if (direction < 360) {
    location.direction_valid = true;
    location.direction_deg = direction;
  }

  float speed = speed_coarse ? message[3] * 0.75f + 255 * 0.25f : message[3] * 0.25f;
  if (speed < SPEED_UNKNOWN) {
    location.speed_valid = true;
    location.speed_mps = speed;
  }

  float vertical_speed = (int8_t)message[4] * 0.5f;
  if (vertical_speed > -VERTICAL_SPEED_UNKNOWN && vertical_speed < VERTICAL_SPEED_UNKNOWN) {
    location.vertical_speed_valid = true;
    location.vertical_speed_mps = vertical_speed;
  }

  location.lat_e7 = readI32(&message[5]);
  location.lon_e7 = readI32(&message[9]);
  if (!positionInRange(location.lat_e7, location.lon_e7)) {
    return false;
  }
  location.position_valid = location.lat_e7 != 0 || location.lon_e7 != 0;   // 0/0 means "unknown"

  uint16_t alt_baro = readU16(&message[13]);
  uint16_t alt_geo = readU16(&message[15]);
  uint16_t height = readU16(&message[17]);
  location.alt_baro_valid = alt_baro != ALTITUDE_UNKNOWN_ENCODED;
  location.alt_baro_m = decodeAltitude(alt_baro);
  location.alt_geo_valid = alt_geo != ALTITUDE_UNKNOWN_ENCODED;
  location.alt_geo_m = decodeAltitude(alt_geo);
  location.height_valid = height != ALTITUDE_UNKNOWN_ENCODED;
  location.height_m = decodeAltitude(height);

  uint16_t timestamp = readU16(&message[21]);
  if (timestamp != TIMESTAMP_UNKNOWN_ENCODED && timestamp <= TIMESTAMP_MAX_ENCODED) {
    location.timestamp_valid = true;
    location.timestamp_s = timestamp * 0.1f;
  }

  report.location = location;
  report.present |= HAS_LOCATION;
  return true;
}

static bool decodeSystem(const uint8_t* message, Report& report) {
  System system;
  memset(&system, 0, sizeof(system));

  system.operator_location_type = message[1] & 0x03;
  system.classification_type = (message[1] >> 2) & 0x07;

  system.operator_lat_e7 = readI32(&message[2]);
  system.operator_lon_e7 = readI32(&message[6]);
  if (!positionInRange(system.operator_lat_e7, system.operator_lon_e7)) {
    return false;
  }
  system.operator_position_valid = system.operator_lat_e7 != 0 || system.operator_lon_e7 != 0;

  system.area_count = readU16(&message[10]);
  system.area_radius_m = (uint16_t)message[12] * 10;
  system.class_eu = message[17] & 0x0F;
  system.category_eu = message[17] >> 4;

  uint16_t operator_alt = readU16(&message[18]);
  system.operator_alt_valid = operator_alt != ALTITUDE_UNKNOWN_ENCODED;
  system.operator_alt_geo_m = decodeAltitude(operator_alt);
  system.timestamp = readU32(&message[20]);

  report.system = system;
  report.present |= HAS_SYSTEM;
  return true;
}

static bool decodeOperatorId(const uint8_t* message, Report& report) {
  OperatorId operator_id;
  operator_id.type = message[1];
  if (!copyAsciiField(&message[2], ID_SIZE, operator_id.id)) {
    return false;
  }
  if (operator_id.id[0] == 0) {
    return true;   // empty: nothing to report
  }
  report.operator_id = operator_id;
  report.present |= HAS_OPERATOR_ID;
  return true;
}

static bool decodeSelfId(const uint8_t* message, Report& report) {
  SelfId self_id;
  self_id.type = message[1];
  size_t len = 0;
  while (len < TEXT_SIZE && message[2 + len] != 0) {
    uint8_t c = message[2 + len];
    self_id.text[len] = (c < 0x20 || c > 0x7E) ? '?' : (char)c;   // free text: keep it displayable
    len++;
  }
  self_id.text[len] = 0;
  if (len == 0) {
    return true;
  }
  report.self_id = self_id;
  report.present |= HAS_SELF_ID;
  return true;
}

// Decodes one message that is known not to be a pack.
static bool decodeSingle(const uint8_t* message, Report& report) {
  switch (message[0] >> 4) {
    case MESSAGE_BASIC_ID:
      return decodeBasicId(message, report);
    case MESSAGE_LOCATION:
      return decodeLocation(message, report);
    case MESSAGE_AUTH:
      report.present |= HAS_AUTH;
      return true;
    case MESSAGE_SELF_ID:
      return decodeSelfId(message, report);
    case MESSAGE_SYSTEM:
      return decodeSystem(message, report);
    case MESSAGE_OPERATOR_ID:
      return decodeOperatorId(message, report);
    default:
      return false;   // unknown type, or a pack inside a pack
  }
}

/* ----------------------------------- public API ----------------------------------- */

void clear(Report& report) {
  memset(&report, 0, sizeof(report));
}

const BasicId* Report::primaryId() const {
  for (int i = 0; i < basic_id_count; i++) {
    if (basic_ids[i].id_type == ID_TYPE_SERIAL_NUMBER) {
      return &basic_ids[i];
    }
  }
  return basic_id_count > 0 ? &basic_ids[0] : NULL;
}

Result decodeMessagePack(const uint8_t* data, size_t len, Report& report) {
  if (len < PACK_HEADER_SIZE || (data[0] >> 4) != MESSAGE_PACK) {
    return MALFORMED;
  }
  uint8_t message_size = data[1];
  uint8_t count = data[2];
  if (message_size != MESSAGE_SIZE || count == 0 || count > MAX_PACK_MESSAGES) {
    return MALFORMED;
  }
  if (len < PACK_HEADER_SIZE + (size_t)count * MESSAGE_SIZE) {
    return MALFORMED;   // cut short
  }

  report.protocol_version = data[0] & 0x0F;
  int unreadable = 0;
  for (int i = 0; i < count; i++) {
    if (!decodeSingle(&data[PACK_HEADER_SIZE + (size_t)i * MESSAGE_SIZE], report)) {
      unreadable++;
    }
  }
  report.skipped_messages = (uint8_t)unreadable;
  // A pack in which nothing at all could be read is not worth reporting.
  return unreadable < count ? DECODED : MALFORMED;
}

Result decodeMessage(const uint8_t* data, size_t len, Report& report) {
  if (len < 1) {
    return MALFORMED;
  }
  if ((data[0] >> 4) == MESSAGE_PACK) {
    return decodeMessagePack(data, len, report);
  }
  if (len < MESSAGE_SIZE) {
    return MALFORMED;
  }
  report.protocol_version = data[0] & 0x0F;
  return decodeSingle(data, report) ? DECODED : MALFORMED;
}

// Finds the Remote ID service data in a Bluetooth advertisement payload.
// Returns the bytes after the application code (counter, then message), or NULL.
static const uint8_t* findBlePayload(const uint8_t* payload, size_t len, size_t& out_len) {
  size_t pos = 0;
  while (pos + 1 < len) {
    uint8_t element_len = payload[pos];   // counts the type byte and the data
    if (element_len == 0) {
      break;                              // padding: end of the list
    }
    if (pos + 1 + element_len > len) {
      break;                              // overruns the payload
    }
    const uint8_t* element = &payload[pos + 1];
    if (element[0] == BLE_AD_SERVICE_DATA_16 && element_len >= 4 && element[1] == BLE_SERVICE_UUID[0] &&
        element[2] == BLE_SERVICE_UUID[1] && element[3] == ODID_APP_CODE) {
      out_len = element_len - 4;
      return &element[4];
    }
    pos += 1 + element_len;
  }
  return NULL;
}

bool isBleRemoteId(const uint8_t* payload, size_t len) {
  size_t found_len;
  return findBlePayload(payload, len, found_len) != NULL;
}

Result decodeBleAdvertisement(const uint8_t* payload, size_t len, Report& report) {
  clear(report);
  size_t data_len;
  const uint8_t* data = findBlePayload(payload, len, data_len);
  if (data == NULL) {
    return NOT_REMOTE_ID;
  }
  if (data_len < 1 + MESSAGE_SIZE) {
    return MALFORMED;
  }
  report.message_counter = data[0];
  return decodeMessage(&data[1], data_len - 1, report);
}

// Finds the Remote ID vendor element among the information elements of a beacon.
static const uint8_t* findBeaconPayload(const uint8_t* elements, size_t len, size_t& out_len) {
  size_t pos = 0;
  while (pos + 2 <= len) {
    uint8_t id = elements[pos];
    uint8_t element_len = elements[pos + 1];
    if (pos + 2 + element_len > len) {
      break;   // overruns the frame (or we ran into the checksum): stop quietly
    }
    const uint8_t* body = &elements[pos + 2];
    if (id == ELEMENT_VENDOR_SPECIFIC && element_len >= 4 && memcmp(body, ODID_WIFI_OUI, 3) == 0 &&
        body[3] == ODID_APP_CODE) {
      out_len = element_len - 4;
      return &body[4];
    }
    pos += 2 + (size_t)element_len;
  }
  return NULL;
}

// Finds the Remote ID service info in the attributes of a NAN service discovery frame.
static const uint8_t* findNanPayload(const uint8_t* attributes, size_t len, size_t& out_len, bool& damaged) {
  damaged = false;
  size_t pos = 0;
  while (pos + 3 <= len) {
    uint8_t id = attributes[pos];
    size_t attribute_len = readU16(&attributes[pos + 1]);
    if (pos + 3 + attribute_len > len) {
      break;
    }
    const uint8_t* body = &attributes[pos + 3];
    if (id == NAN_ATTRIBUTE_SERVICE_DESCRIPTOR && attribute_len >= 9 &&
        memcmp(body, ODID_NAN_SERVICE_ID, sizeof(ODID_NAN_SERVICE_ID)) == 0) {
      // service ID (6), instance, requestor instance, control, then optional fields
      uint8_t control = body[8];
      size_t offset = 9;
      if (control & NAN_CONTROL_BINDING_BITMAP) {
        offset += 2;
      }
      if (control & NAN_CONTROL_MATCHING_FILTER) {
        if (offset >= attribute_len) {
          damaged = true;
          return NULL;
        }
        offset += 1 + (size_t)body[offset];
      }
      if (control & NAN_CONTROL_RESPONSE_FILTER) {
        if (offset >= attribute_len) {
          damaged = true;
          return NULL;
        }
        offset += 1 + (size_t)body[offset];
      }
      if (!(control & NAN_CONTROL_SERVICE_INFO) || offset >= attribute_len) {
        damaged = true;   // our service, but nothing in it
        return NULL;
      }
      size_t info_len = body[offset];
      offset += 1;
      if (offset + info_len > attribute_len) {
        damaged = true;
        return NULL;
      }
      out_len = info_len;
      return &body[offset];
    }
    pos += 3 + attribute_len;
  }
  return NULL;
}

// Locates the Remote ID content of a WiFi management frame: counter byte, then a message pack.
static const uint8_t* findWifiPayload(const uint8_t* frame, size_t len, size_t& out_len, bool& damaged) {
  damaged = false;
  if (len < WIFI_HEADER_SIZE + 2) {
    return NULL;
  }
  if ((frame[0] & 0x0C) != 0) {   // not a management frame
    return NULL;
  }
  uint8_t subtype = frame[0] >> 4;

  if (subtype == WIFI_SUBTYPE_BEACON || subtype == WIFI_SUBTYPE_PROBE_RESPONSE) {
    size_t offset = WIFI_HEADER_SIZE + WIFI_BEACON_FIXED_SIZE;
    if (len <= offset) {
      return NULL;
    }
    return findBeaconPayload(&frame[offset], len - offset, out_len);
  }

  if (subtype == WIFI_SUBTYPE_ACTION) {
    const uint8_t* body = &frame[WIFI_HEADER_SIZE];
    size_t body_len = len - WIFI_HEADER_SIZE;
    if (body_len < 6 || body[0] != ACTION_CATEGORY_PUBLIC || body[1] != ACTION_VENDOR_SPECIFIC ||
        memcmp(&body[2], WFA_OUI, 3) != 0 || body[5] != WFA_OUI_TYPE_NAN) {
      return NULL;
    }
    return findNanPayload(&body[6], body_len - 6, out_len, damaged);
  }
  return NULL;
}

bool isWifiRemoteId(const uint8_t* frame, size_t len) {
  size_t found_len;
  bool damaged;
  return findWifiPayload(frame, len, found_len, damaged) != NULL || damaged;
}

Result decodeWifiFrame(const uint8_t* frame, size_t len, Report& report) {
  clear(report);
  size_t data_len;
  bool damaged;
  const uint8_t* data = findWifiPayload(frame, len, data_len, damaged);
  if (data == NULL) {
    return damaged ? MALFORMED : NOT_REMOTE_ID;
  }
  if (data_len < 1 + PACK_HEADER_SIZE) {
    return MALFORMED;
  }
  report.message_counter = data[0];
  return decodeMessagePack(&data[1], data_len - 1, report);
}

const uint8_t* wifiSourceAddress(const uint8_t* frame, size_t len) {
  return len >= WIFI_HEADER_SIZE ? &frame[10] : NULL;
}

const char* uaTypeName(uint8_t ua_type) {
  static const char* const NAMES[16] = {
    "undeclared", "aeroplane", "multirotor", "gyroplane", "VTOL", "ornithopter", "glider", "kite",
    "free balloon", "captive balloon", "airship", "parachute", "rocket", "tethered", "ground obstacle", "other",
  };
  return NAMES[ua_type & 0x0F];
}

const char* statusName(uint8_t status) {
  switch (status) {
    case STATUS_GROUND:
      return "ground";
    case STATUS_AIRBORNE:
      return "airborne";
    case STATUS_EMERGENCY:
      return "emergency";
    case STATUS_SYSTEM_FAILURE:
      return "system failure";
    default:
      return "undeclared";
  }
}

}  // namespace rid
