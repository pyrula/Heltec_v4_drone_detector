#include <gtest/gtest.h>

#include <cstring>
#include <random>
#include <vector>

#include "../../examples/companion_radio/detector/RemoteId.h"
#include "rid_test_vectors.h"   // frames built by the reference implementation

using namespace rid_vectors;

namespace {

template <size_t N>
std::vector<uint8_t> bytes(const uint8_t (&data)[N]) {
  return std::vector<uint8_t>(data, data + N);
}

rid::Report decodeOne(const std::vector<uint8_t>& message) {
  rid::Report report;
  rid::clear(report);
  EXPECT_EQ(rid::decodeMessage(message.data(), message.size(), report), rid::DECODED);
  return report;
}

void expectScenario1Location(const rid::Location& location) {
  EXPECT_EQ(location.status, S1_STATUS);
  EXPECT_EQ(location.status, rid::STATUS_AIRBORNE);
  ASSERT_TRUE(location.position_valid);
  EXPECT_EQ(location.lat_e7, S1_LAT_E7);
  EXPECT_EQ(location.lon_e7, S1_LON_E7);
  ASSERT_TRUE(location.direction_valid);
  EXPECT_FLOAT_EQ(location.direction_deg, S1_DIRECTION);
  ASSERT_TRUE(location.speed_valid);
  EXPECT_FLOAT_EQ(location.speed_mps, S1_SPEED);
  ASSERT_TRUE(location.vertical_speed_valid);
  EXPECT_FLOAT_EQ(location.vertical_speed_mps, S1_VSPEED);
  ASSERT_TRUE(location.alt_baro_valid);
  EXPECT_FLOAT_EQ(location.alt_baro_m, S1_ALT_BARO);
  ASSERT_TRUE(location.alt_geo_valid);
  EXPECT_FLOAT_EQ(location.alt_geo_m, S1_ALT_GEO);
  ASSERT_TRUE(location.height_valid);
  EXPECT_FLOAT_EQ(location.height_m, S1_HEIGHT);
  EXPECT_EQ(location.height_type, S1_HEIGHT_TYPE);
  ASSERT_TRUE(location.timestamp_valid);
  EXPECT_NEAR(location.timestamp_s, S1_TIMESTAMP, 0.01);
}

void expectScenario1System(const rid::System& system) {
  ASSERT_TRUE(system.operator_position_valid);
  EXPECT_EQ(system.operator_lat_e7, S1_OPERATOR_LAT_E7);
  EXPECT_EQ(system.operator_lon_e7, S1_OPERATOR_LON_E7);
  ASSERT_TRUE(system.operator_alt_valid);
  EXPECT_FLOAT_EQ(system.operator_alt_geo_m, S1_OPERATOR_ALT_GEO);
  EXPECT_EQ(system.operator_location_type, S1_OPERATOR_LOCATION_TYPE);
  EXPECT_EQ(system.classification_type, S1_CLASSIFICATION_TYPE);
  EXPECT_EQ(system.category_eu, S1_CATEGORY_EU);
  EXPECT_EQ(system.class_eu, S1_CLASS_EU);
  EXPECT_EQ(system.timestamp, S1_SYSTEM_TIMESTAMP);
  EXPECT_EQ(system.area_count, 1);
}

// Everything the scenario 1 pack carries, however it arrived.
void expectScenario1Pack(const rid::Report& report) {
  EXPECT_EQ(report.protocol_version, PROTOCOL_VERSION);
  EXPECT_EQ(report.skipped_messages, 0);
  EXPECT_EQ(report.present, rid::HAS_BASIC_ID | rid::HAS_LOCATION | rid::HAS_SYSTEM | rid::HAS_OPERATOR_ID |
                                rid::HAS_SELF_ID);

  ASSERT_EQ(report.basic_id_count, 2);
  ASSERT_NE(report.primaryId(), nullptr);
  EXPECT_STREQ(report.primaryId()->id, "TEST1234567890ABCDEF");
  EXPECT_EQ(report.primaryId()->id_type, rid::ID_TYPE_SERIAL_NUMBER);
  EXPECT_EQ(report.primaryId()->ua_type, S1_UA_TYPE);
  EXPECT_STREQ(report.basic_ids[1].id, "PL-TEST-REG-01");
  EXPECT_EQ(report.basic_ids[1].id_type, rid::ID_TYPE_CAA_REGISTRATION);

  expectScenario1Location(report.location);
  expectScenario1System(report.system);
  EXPECT_STREQ(report.operator_id.id, "POL1234567890ABC");
  EXPECT_STREQ(report.self_id.text, "Test flight");
}

}  // namespace

/* ------------------------------- single messages ------------------------------- */

TEST(RemoteIdMessage, BasicIdSerialUsesAllTwentyCharacters) {
  rid::Report report = decodeOne(bytes(S1_BASIC_SERIAL));
  EXPECT_EQ(report.present, rid::HAS_BASIC_ID);
  ASSERT_EQ(report.basic_id_count, 1);
  EXPECT_STREQ(report.basic_ids[0].id, "TEST1234567890ABCDEF");
  EXPECT_EQ(report.basic_ids[0].id_type, S1_ID_TYPE_SERIAL);
  EXPECT_EQ(report.basic_ids[0].ua_type, S1_UA_TYPE);
  EXPECT_STREQ(rid::uaTypeName(report.basic_ids[0].ua_type), "multirotor");
  EXPECT_EQ(report.protocol_version, PROTOCOL_VERSION);
}

TEST(RemoteIdMessage, BasicIdRegistration) {
  rid::Report report = decodeOne(bytes(S1_BASIC_REGISTRATION));
  ASSERT_EQ(report.basic_id_count, 1);
  EXPECT_STREQ(report.basic_ids[0].id, "PL-TEST-REG-01");
  EXPECT_EQ(report.basic_ids[0].id_type, S1_ID_TYPE_REGISTRATION);
}

TEST(RemoteIdMessage, LocationMatchesReferenceDecoder) {
  rid::Report report = decodeOne(bytes(S1_LOCATION));
  EXPECT_EQ(report.present, rid::HAS_LOCATION);
  expectScenario1Location(report.location);
  EXPECT_STREQ(rid::statusName(report.location.status), "airborne");
}

TEST(RemoteIdMessage, LocationOtherHemisphereAndCoarseSpeed) {
  rid::Report report = decodeOne(bytes(S2_LOCATION));
  const rid::Location& location = report.location;
  EXPECT_EQ(location.status, S2_STATUS);
  ASSERT_TRUE(location.position_valid);
  EXPECT_EQ(location.lat_e7, S2_LAT_E7);
  EXPECT_EQ(location.lon_e7, S2_LON_E7);
  EXPECT_LT(location.lat_e7, 0);
  EXPECT_LT(location.lon_e7, 0);
  ASSERT_TRUE(location.direction_valid);
  EXPECT_FLOAT_EQ(location.direction_deg, S2_DIRECTION);
  ASSERT_TRUE(location.speed_valid);
  EXPECT_FLOAT_EQ(location.speed_mps, S2_SPEED);
  ASSERT_TRUE(location.vertical_speed_valid);
  EXPECT_FLOAT_EQ(location.vertical_speed_mps, S2_VSPEED);
  EXPECT_EQ(location.height_type, S2_HEIGHT_TYPE);

  // the reference decoder reports -1000 m and 65535 s for "unknown"; we flag them
  EXPECT_FLOAT_EQ(S2_ALT_BARO, -1000.0f);
  EXPECT_FALSE(location.alt_baro_valid);
  ASSERT_TRUE(location.alt_geo_valid);
  EXPECT_FLOAT_EQ(location.alt_geo_m, S2_ALT_GEO);
  EXPECT_FALSE(location.height_valid);
  EXPECT_FLOAT_EQ(S2_TIMESTAMP, 65535.0f);
  EXPECT_FALSE(location.timestamp_valid);
}

TEST(RemoteIdMessage, LocationWithEverythingUnknown) {
  rid::Report report = decodeOne(bytes(S3_LOCATION_ALL_UNKNOWN));
  const rid::Location& location = report.location;
  EXPECT_EQ(report.present, rid::HAS_LOCATION);
  EXPECT_FALSE(location.position_valid);
  EXPECT_FALSE(location.direction_valid);
  EXPECT_FALSE(location.speed_valid);
  EXPECT_FALSE(location.vertical_speed_valid);
  EXPECT_FALSE(location.alt_baro_valid);
  EXPECT_FALSE(location.alt_geo_valid);
  EXPECT_FALSE(location.height_valid);
}

TEST(RemoteIdMessage, SystemMatchesReferenceDecoder) {
  rid::Report report = decodeOne(bytes(S1_SYSTEM));
  EXPECT_EQ(report.present, rid::HAS_SYSTEM);
  expectScenario1System(report.system);
}

TEST(RemoteIdMessage, OperatorIdAndSelfId) {
  rid::Report report = decodeOne(bytes(S1_OPERATOR_ID));
  EXPECT_EQ(report.present, rid::HAS_OPERATOR_ID);
  EXPECT_STREQ(report.operator_id.id, "POL1234567890ABC");

  report = decodeOne(bytes(S1_SELF_ID));
  EXPECT_EQ(report.present, rid::HAS_SELF_ID);
  EXPECT_STREQ(report.self_id.text, "Test flight");
}

TEST(RemoteIdMessage, BinaryIdentifiersAreShownAsHex) {
  std::vector<uint8_t> message = bytes(S1_BASIC_SERIAL);
  message[1] = (rid::ID_TYPE_UTM_UUID << 4) | 2;
  for (int i = 0; i < 16; i++) {
    message[2 + i] = (uint8_t)(0xA0 + i);
  }
  std::fill(message.begin() + 18, message.begin() + 22, 0);

  rid::Report report = decodeOne(message);
  ASSERT_EQ(report.basic_id_count, 1);
  EXPECT_STREQ(report.basic_ids[0].id, "A0A1A2A3A4A5A6A7A8A9AAABACADAEAF");
}

/* --------------------------------- damaged messages --------------------------------- */

TEST(RemoteIdMessage, RejectsTruncatedAndUnknownMessages) {
  rid::Report report;
  rid::clear(report);
  std::vector<uint8_t> message = bytes(S1_LOCATION);

  EXPECT_EQ(rid::decodeMessage(message.data(), 24, report), rid::MALFORMED);
  EXPECT_EQ(rid::decodeMessage(message.data(), 0, report), rid::MALFORMED);

  message[0] = 0x92;   // message type 9 does not exist
  EXPECT_EQ(rid::decodeMessage(message.data(), message.size(), report), rid::MALFORMED);
  EXPECT_EQ(report.present, 0);
}

TEST(RemoteIdMessage, RejectsImpossiblePositions) {
  rid::Report report;
  rid::clear(report);
  std::vector<uint8_t> message = bytes(S1_LOCATION);
  int32_t too_far_north = 910000000;   // 91 degrees
  memcpy(&message[5], &too_far_north, 4);
  EXPECT_EQ(rid::decodeMessage(message.data(), message.size(), report), rid::MALFORMED);

  message = bytes(S1_SYSTEM);
  int32_t too_far_east = 1810000000;   // 181 degrees
  memcpy(&message[6], &too_far_east, 4);
  EXPECT_EQ(rid::decodeMessage(message.data(), message.size(), report), rid::MALFORMED);
  EXPECT_EQ(report.present, 0);
}

TEST(RemoteIdMessage, RejectsNonTextIdentifiers) {
  rid::Report report;
  rid::clear(report);
  std::vector<uint8_t> message = bytes(S1_BASIC_SERIAL);
  message[5] = 0x07;   // control character inside a serial number
  EXPECT_EQ(rid::decodeMessage(message.data(), message.size(), report), rid::MALFORMED);

  message = bytes(S1_BASIC_REGISTRATION);
  message[21] = 'X';   // text after the terminator
  EXPECT_EQ(rid::decodeMessage(message.data(), message.size(), report), rid::MALFORMED);

  message = bytes(S1_OPERATOR_ID);
  message[3] = 0xC5;   // not ASCII
  EXPECT_EQ(rid::decodeMessage(message.data(), message.size(), report), rid::MALFORMED);
  EXPECT_EQ(report.present, 0);
}

TEST(RemoteIdMessage, OddDirectionKeepsThePosition) {
  std::vector<uint8_t> message = bytes(S1_LOCATION);
  message[1] |= 0x02;   // east flag ...
  message[2] = 250;     // ... with 250: 430 degrees, nonsense
  rid::Report report = decodeOne(message);
  EXPECT_FALSE(report.location.direction_valid);
  EXPECT_TRUE(report.location.position_valid);
  EXPECT_EQ(report.location.lat_e7, S1_LAT_E7);
}

/* ------------------------------------ packs ------------------------------------ */

TEST(RemoteIdPack, DecodesAllMessagesOfTheReferencePack) {
  rid::Report report;
  rid::clear(report);
  std::vector<uint8_t> pack = bytes(S1_PACK);
  ASSERT_EQ(rid::decodeMessagePack(pack.data(), pack.size(), report), rid::DECODED);
  expectScenario1Pack(report);
}

TEST(RemoteIdPack, RejectsBadStructure) {
  rid::Report report;
  std::vector<uint8_t> pack = bytes(S1_PACK);

  rid::clear(report);
  EXPECT_EQ(rid::decodeMessagePack(pack.data(), pack.size() - 1, report), rid::MALFORMED);   // cut short
  EXPECT_EQ(rid::decodeMessagePack(pack.data(), 2, report), rid::MALFORMED);

  std::vector<uint8_t> wrong_size = pack;
  wrong_size[1] = 24;
  EXPECT_EQ(rid::decodeMessagePack(wrong_size.data(), wrong_size.size(), report), rid::MALFORMED);

  std::vector<uint8_t> no_messages = pack;
  no_messages[2] = 0;
  EXPECT_EQ(rid::decodeMessagePack(no_messages.data(), no_messages.size(), report), rid::MALFORMED);

  std::vector<uint8_t> too_many = pack;
  too_many[2] = 10;
  EXPECT_EQ(rid::decodeMessagePack(too_many.data(), too_many.size(), report), rid::MALFORMED);

  std::vector<uint8_t> not_a_pack = pack;
  not_a_pack[0] = 0x12;
  EXPECT_EQ(rid::decodeMessagePack(not_a_pack.data(), not_a_pack.size(), report), rid::MALFORMED);
}

TEST(RemoteIdPack, OneDamagedMessageDoesNotLoseTheRest) {
  std::vector<uint8_t> pack = bytes(S1_PACK);
  pack[3 + 2 * 25] = 0x92;   // third message (location) gets an unknown type

  rid::Report report;
  rid::clear(report);
  ASSERT_EQ(rid::decodeMessagePack(pack.data(), pack.size(), report), rid::DECODED);
  EXPECT_EQ(report.skipped_messages, 1);
  EXPECT_FALSE(report.present & rid::HAS_LOCATION);
  EXPECT_TRUE(report.present & rid::HAS_BASIC_ID);
  EXPECT_TRUE(report.present & rid::HAS_SYSTEM);
  EXPECT_STREQ(report.primaryId()->id, "TEST1234567890ABCDEF");
}

TEST(RemoteIdPack, PackWithNothingReadableIsMalformed) {
  std::vector<uint8_t> pack = { 0xF2, 25, 2 };
  pack.resize(3 + 2 * 25, 0);
  pack[3] = 0x92;
  pack[3 + 25] = 0xF2;   // a pack inside a pack

  rid::Report report;
  rid::clear(report);
  EXPECT_EQ(rid::decodeMessagePack(pack.data(), pack.size(), report), rid::MALFORMED);
}

/* ---------------------------------- Bluetooth 4 ---------------------------------- */

TEST(RemoteIdBle, DecodesEachAdvertisementOfTheCycle) {
  rid::Report report;

  std::vector<uint8_t> advert = bytes(S1_BLE_BASIC_SERIAL);
  ASSERT_TRUE(rid::isBleRemoteId(advert.data(), advert.size()));
  ASSERT_EQ(rid::decodeBleAdvertisement(advert.data(), advert.size(), report), rid::DECODED);
  EXPECT_EQ(report.message_counter, 21);
  EXPECT_EQ(report.present, rid::HAS_BASIC_ID);
  EXPECT_STREQ(report.primaryId()->id, "TEST1234567890ABCDEF");

  advert = bytes(S1_BLE_LOCATION);
  ASSERT_EQ(rid::decodeBleAdvertisement(advert.data(), advert.size(), report), rid::DECODED);
  EXPECT_EQ(report.message_counter, 22);
  EXPECT_EQ(report.present, rid::HAS_LOCATION);   // the report starts empty for every frame
  expectScenario1Location(report.location);

  advert = bytes(S1_BLE_SYSTEM);
  ASSERT_EQ(rid::decodeBleAdvertisement(advert.data(), advert.size(), report), rid::DECODED);
  expectScenario1System(report.system);

  advert = bytes(S1_BLE_OPERATOR_ID);
  ASSERT_EQ(rid::decodeBleAdvertisement(advert.data(), advert.size(), report), rid::DECODED);
  EXPECT_STREQ(report.operator_id.id, "POL1234567890ABC");
}

TEST(RemoteIdBle, FindsTheServiceDataAfterOtherElements) {
  std::vector<uint8_t> advert = { 0x02, 0x01, 0x06 };   // flags element, as real devices send
  std::vector<uint8_t> service_data = bytes(S1_BLE_LOCATION);
  advert.insert(advert.end(), service_data.begin(), service_data.end());

  rid::Report report;
  ASSERT_EQ(rid::decodeBleAdvertisement(advert.data(), advert.size(), report), rid::DECODED);
  expectScenario1Location(report.location);
}

TEST(RemoteIdBle, IgnoresOtherAdvertisements) {
  rid::Report report;
  // flags, then the 128-bit service UUID list of a MeshCore companion
  std::vector<uint8_t> companion = { 0x02, 0x01, 0x06, 0x11, 0x07, 0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9,
                                     0xE0, 0x93, 0xF3, 0xA3, 0xB5, 0x01, 0x00, 0x40, 0x6E };
  EXPECT_FALSE(rid::isBleRemoteId(companion.data(), companion.size()));
  EXPECT_EQ(rid::decodeBleAdvertisement(companion.data(), companion.size(), report), rid::NOT_REMOTE_ID);

  // service data for another 16-bit UUID
  std::vector<uint8_t> other = { 0x05, 0x16, 0xAA, 0xFE, 0x0D, 0x01 };
  EXPECT_EQ(rid::decodeBleAdvertisement(other.data(), other.size(), report), rid::NOT_REMOTE_ID);

  // the right UUID with another application code
  std::vector<uint8_t> other_app = bytes(S1_BLE_LOCATION);
  other_app[4] = 0x0E;
  EXPECT_EQ(rid::decodeBleAdvertisement(other_app.data(), other_app.size(), report), rid::NOT_REMOTE_ID);

  EXPECT_EQ(rid::decodeBleAdvertisement(NULL, 0, report), rid::NOT_REMOTE_ID);
}

TEST(RemoteIdBle, ReportsDamagedRemoteIdAdvertisements) {
  rid::Report report;
  std::vector<uint8_t> advert = bytes(S1_BLE_LOCATION);

  std::vector<uint8_t> cut = advert;
  cut[0] = 0x10;   // element claims 16 bytes: service data without a whole message
  cut.resize(17);
  EXPECT_TRUE(rid::isBleRemoteId(cut.data(), cut.size()));
  EXPECT_EQ(rid::decodeBleAdvertisement(cut.data(), cut.size(), report), rid::MALFORMED);

  std::vector<uint8_t> overrun = advert;
  overrun.resize(20);   // element length points past the end of the payload
  EXPECT_EQ(rid::decodeBleAdvertisement(overrun.data(), overrun.size(), report), rid::NOT_REMOTE_ID);
}

/* ------------------------------------- WiFi ------------------------------------- */

TEST(RemoteIdWifi, DecodesTheReferenceBeacon) {
  std::vector<uint8_t> frame = bytes(S1_WIFI_BEACON);
  ASSERT_TRUE(rid::isWifiRemoteId(frame.data(), frame.size()));

  rid::Report report;
  ASSERT_EQ(rid::decodeWifiFrame(frame.data(), frame.size(), report), rid::DECODED);
  EXPECT_EQ(report.message_counter, S1_WIFI_BEACON_COUNTER);
  expectScenario1Pack(report);

  const uint8_t* source = rid::wifiSourceAddress(frame.data(), frame.size());
  ASSERT_NE(source, nullptr);
  EXPECT_EQ(memcmp(source, TRANSMITTER_MAC, 6), 0);
}

TEST(RemoteIdWifi, BeaconWithTheRadioChecksumStillAttachedDecodes) {
  std::vector<uint8_t> frame = bytes(S1_WIFI_BEACON);
  const uint8_t checksum[4] = { 0xDD, 0x10, 0xFA, 0x0B };   // looks like the start of an element
  frame.insert(frame.end(), checksum, checksum + 4);

  rid::Report report;
  ASSERT_EQ(rid::decodeWifiFrame(frame.data(), frame.size(), report), rid::DECODED);
  expectScenario1Pack(report);
}

TEST(RemoteIdWifi, ProbeResponseIsReadLikeABeacon) {
  std::vector<uint8_t> frame = bytes(S1_WIFI_BEACON);
  frame[0] = 0x50;   // subtype 5
  rid::Report report;
  ASSERT_EQ(rid::decodeWifiFrame(frame.data(), frame.size(), report), rid::DECODED);
  expectScenario1Pack(report);
}

TEST(RemoteIdWifi, DecodesTheReferenceNanFrame) {
  std::vector<uint8_t> frame = bytes(S1_WIFI_NAN);
  ASSERT_TRUE(rid::isWifiRemoteId(frame.data(), frame.size()));

  rid::Report report;
  ASSERT_EQ(rid::decodeWifiFrame(frame.data(), frame.size(), report), rid::DECODED);
  EXPECT_EQ(report.message_counter, S1_WIFI_NAN_COUNTER);
  expectScenario1Pack(report);
  EXPECT_EQ(memcmp(rid::wifiSourceAddress(frame.data(), frame.size()), TRANSMITTER_MAC, 6), 0);
}

TEST(RemoteIdWifi, NanFrameWithOptionalFieldsBeforeTheServiceInfo) {
  // Rebuild the service descriptor with a binding bitmap and a matching filter in front
  // of the service info, as the NAN specification allows.
  std::vector<uint8_t> frame = bytes(S1_WIFI_NAN);
  const size_t attribute_start = 24 + 6;
  const size_t control_offset = attribute_start + 3 + 8;
  ASSERT_EQ(frame[attribute_start], 0x03);
  ASSERT_EQ(frame[control_offset], 0x10);

  const std::vector<uint8_t> extra = { 0x01, 0x00, 0x03, 'a', 'b', 'c' };   // bitmap, filter length 3, filter
  frame[control_offset] = 0x10 | 0x40 | 0x04;
  frame.insert(frame.begin() + control_offset + 1, extra.begin(), extra.end());
  uint16_t attribute_len = (uint16_t)(frame[attribute_start + 1] | (frame[attribute_start + 2] << 8));
  attribute_len += extra.size();
  frame[attribute_start + 1] = attribute_len & 0xFF;
  frame[attribute_start + 2] = attribute_len >> 8;

  rid::Report report;
  ASSERT_EQ(rid::decodeWifiFrame(frame.data(), frame.size(), report), rid::DECODED);
  expectScenario1Pack(report);
}

TEST(RemoteIdWifi, IgnoresFramesWithoutRemoteId) {
  rid::Report report;

  std::vector<uint8_t> sync_beacon = bytes(NAN_SYNC_BEACON);   // NAN housekeeping, no drone data
  EXPECT_FALSE(rid::isWifiRemoteId(sync_beacon.data(), sync_beacon.size()));
  EXPECT_EQ(rid::decodeWifiFrame(sync_beacon.data(), sync_beacon.size(), report), rid::NOT_REMOTE_ID);

  // an ordinary access point beacon: SSID, rates, and another vendor's element
  std::vector<uint8_t> home_router = bytes(S1_WIFI_BEACON);
  home_router.resize(36);
  const std::vector<uint8_t> elements = { 0x00, 0x04, 'h', 'o', 'm', 'e', 0x01, 0x01, 0x8C,
                                          0xDD, 0x07, 0x00, 0x50, 0xF2, 0x02, 0x01, 0x01, 0x00 };
  home_router.insert(home_router.end(), elements.begin(), elements.end());
  EXPECT_FALSE(rid::isWifiRemoteId(home_router.data(), home_router.size()));
  EXPECT_EQ(rid::decodeWifiFrame(home_router.data(), home_router.size(), report), rid::NOT_REMOTE_ID);

  std::vector<uint8_t> data_frame = bytes(S1_WIFI_BEACON);
  data_frame[0] = 0x08;   // type "data"
  EXPECT_EQ(rid::decodeWifiFrame(data_frame.data(), data_frame.size(), report), rid::NOT_REMOTE_ID);

  std::vector<uint8_t> other_service = bytes(S1_WIFI_NAN);
  other_service[24 + 6 + 3] ^= 0xFF;   // NAN frame for a different service
  EXPECT_EQ(rid::decodeWifiFrame(other_service.data(), other_service.size(), report), rid::NOT_REMOTE_ID);

  EXPECT_EQ(rid::decodeWifiFrame(sync_beacon.data(), 10, report), rid::NOT_REMOTE_ID);
  EXPECT_EQ(rid::wifiSourceAddress(sync_beacon.data(), 10), nullptr);
}

TEST(RemoteIdWifi, ReportsDamagedRemoteIdFrames) {
  rid::Report report;

  // beacon: the vendor element is there but its pack announces more than it holds
  std::vector<uint8_t> beacon = bytes(S1_WIFI_BEACON);
  size_t pack_count_offset = 0;
  for (size_t i = 36; i + 6 < beacon.size(); i++) {
    if (beacon[i] == 0xDD && beacon[i + 2] == 0xFA && beacon[i + 3] == 0x0B && beacon[i + 4] == 0xBC) {
      pack_count_offset = i + 2 + 4 + 1 + 2;   // element header, OUI + type, counter, pack header
      break;
    }
  }
  ASSERT_NE(pack_count_offset, 0u);
  ASSERT_EQ(beacon[pack_count_offset], 6);
  beacon[pack_count_offset] = 9;
  EXPECT_TRUE(rid::isWifiRemoteId(beacon.data(), beacon.size()));
  EXPECT_EQ(rid::decodeWifiFrame(beacon.data(), beacon.size(), report), rid::MALFORMED);
  EXPECT_EQ(report.present, 0);

  // NAN: our service, but the service info length runs past the attribute
  std::vector<uint8_t> nan = bytes(S1_WIFI_NAN);
  nan[24 + 6 + 3 + 9] = 0xFF;
  EXPECT_TRUE(rid::isWifiRemoteId(nan.data(), nan.size()));
  EXPECT_EQ(rid::decodeWifiFrame(nan.data(), nan.size(), report), rid::MALFORMED);
}

/* ---------------------------------- robustness ---------------------------------- */

// Random and mutated input must never crash or read out of bounds (the test build
// runs with the address and undefined-behaviour sanitizers), and must never produce
// a report from pure noise.
TEST(RemoteIdRobustness, RandomBytesNeverDecode) {
  std::mt19937 random(12345);
  rid::Report report;
  for (int round = 0; round < 20000; round++) {
    std::vector<uint8_t> noise(random() % 260);
    for (uint8_t& value : noise) {
      value = (uint8_t)random();
    }
    EXPECT_NE(rid::decodeWifiFrame(noise.data(), noise.size(), report), rid::DECODED);
    EXPECT_NE(rid::decodeBleAdvertisement(noise.data(), noise.size() % 32, report), rid::DECODED);
    rid::isWifiRemoteId(noise.data(), noise.size());
    rid::isBleRemoteId(noise.data(), noise.size() % 32);
  }
}

TEST(RemoteIdRobustness, MutatedAndTruncatedFramesAreSafe) {
  std::mt19937 random(6789);
  const std::vector<std::vector<uint8_t>> originals = { bytes(S1_WIFI_BEACON), bytes(S1_WIFI_NAN),
                                                        bytes(S1_BLE_LOCATION), bytes(S1_PACK) };
  rid::Report report;
  for (int round = 0; round < 40000; round++) {
    std::vector<uint8_t> frame = originals[random() % originals.size()];
    int mutations = 1 + random() % 4;
    for (int i = 0; i < mutations; i++) {
      frame[random() % frame.size()] = (uint8_t)random();
    }
    frame.resize(random() % (frame.size() + 1));   // exact-size buffer: an overrun is caught

    rid::decodeWifiFrame(frame.data(), frame.size(), report);
    rid::decodeBleAdvertisement(frame.data(), frame.size(), report);
    rid::clear(report);
    rid::decodeMessage(frame.data(), frame.size(), report);

    // whatever was decoded must be displayable
    for (int i = 0; i < report.basic_id_count; i++) {
      EXPECT_LE(strlen(report.basic_ids[i].id), 2 * rid::ID_SIZE);
    }
    EXPECT_LE(strlen(report.operator_id.id), rid::ID_SIZE);
    EXPECT_LE(strlen(report.self_id.text), rid::TEXT_SIZE);
    if (report.present & rid::HAS_LOCATION) {
      EXPECT_LE(report.location.lat_e7, 900000000);
      EXPECT_GE(report.location.lat_e7, -900000000);
    }
  }
}
