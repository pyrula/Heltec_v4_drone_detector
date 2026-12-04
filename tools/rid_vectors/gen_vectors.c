/*
 * Generates Remote ID test vectors with the reference implementation (opendroneid-core-c):
 * encoded messages, a message pack, a WiFi beacon frame, a WiFi NAN action frame and
 * Bluetooth 4 advertisement payloads, together with the values the reference decoder
 * reads back from them.
 *
 * The output is a C++ header for the unit tests of our own decoder, which shares no
 * code with the reference implementation.
 *
 * Build and run (inside WSL), see make_vectors.sh.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "opendroneid.h"
#include "odid_wifi.h"

static void print_array(const char* name, const uint8_t* data, size_t len) {
    printf("static const uint8_t %s[] = {", name);
    for (size_t i = 0; i < len; i++) {
        printf("%s0x%02X,", i % 16 == 0 ? "\n  " : " ", data[i]);
    }
    printf("\n};\n\n");
}

/* Bluetooth 4 advertisement payload: a flags element, then the Remote ID service data. */
static void print_ble_advert(const char* name, const uint8_t* message, uint8_t counter) {
    uint8_t adv[31];
    size_t n = 0;
    adv[n++] = 0x1E;        /* element length: type + 29 bytes */
    adv[n++] = 0x16;        /* service data, 16-bit UUID */
    adv[n++] = 0xFA;        /* UUID 0xFFFA, little endian */
    adv[n++] = 0xFF;
    adv[n++] = 0x0D;        /* application code: Open Drone ID */
    adv[n++] = counter;
    memcpy(&adv[n], message, ODID_MESSAGE_SIZE);
    n += ODID_MESSAGE_SIZE;
    print_array(name, adv, n);
}

static void print_location_expectations(const char* prefix, const ODID_Location_encoded* encoded) {
    ODID_Location_data decoded;
    decodeLocationMessage(&decoded, encoded);
    printf("// reference decoder: %s\n", prefix);
    printf("const int %s_STATUS = %d;\n", prefix, (int)decoded.Status);
    printf("const int32_t %s_LAT_E7 = %d;\n", prefix, (int)encoded->Latitude);
    printf("const int32_t %s_LON_E7 = %d;\n", prefix, (int)encoded->Longitude);
    printf("const float %s_DIRECTION = %.1ff;\n", prefix, decoded.Direction);
    printf("const float %s_SPEED = %.2ff;\n", prefix, decoded.SpeedHorizontal);
    printf("const float %s_VSPEED = %.2ff;\n", prefix, decoded.SpeedVertical);
    printf("const float %s_ALT_BARO = %.1ff;\n", prefix, decoded.AltitudeBaro);
    printf("const float %s_ALT_GEO = %.1ff;\n", prefix, decoded.AltitudeGeo);
    printf("const float %s_HEIGHT = %.1ff;\n", prefix, decoded.Height);
    printf("const int %s_HEIGHT_TYPE = %d;\n", prefix, (int)decoded.HeightType);
    printf("const float %s_TIMESTAMP = %.1ff;\n\n", prefix, decoded.TimeStamp);
}

int main(void) {
    const char mac[6] = { (char)0x02, (char)0x45, (char)0x6D, (char)0xFF, (char)0xDD, (char)0xDC };

    /* ------------------- scenario 1: a complete EU-style drone ------------------- */
    ODID_UAS_Data uas;
    odid_initUasData(&uas);

    uas.BasicID[0].UAType = ODID_UATYPE_HELICOPTER_OR_MULTIROTOR;
    uas.BasicID[0].IDType = ODID_IDTYPE_SERIAL_NUMBER;
    memcpy(uas.BasicID[0].UASID, "TEST1234567890ABCDEF", 20);   /* all 20 characters used */
    uas.BasicIDValid[0] = 1;

    uas.BasicID[1].UAType = ODID_UATYPE_HELICOPTER_OR_MULTIROTOR;
    uas.BasicID[1].IDType = ODID_IDTYPE_CAA_REGISTRATION_ID;
    strcpy(uas.BasicID[1].UASID, "PL-TEST-REG-01");
    uas.BasicIDValid[1] = 1;

    uas.Location.Status = ODID_STATUS_AIRBORNE;
    uas.Location.Direction = 215.0f;
    uas.Location.SpeedHorizontal = 12.5f;
    uas.Location.SpeedVertical = -1.5f;
    uas.Location.Latitude = 52.2296756;
    uas.Location.Longitude = 21.0122287;
    uas.Location.AltitudeBaro = 185.5f;
    uas.Location.AltitudeGeo = 210.0f;
    uas.Location.HeightType = ODID_HEIGHT_REF_OVER_GROUND;
    uas.Location.Height = 84.5f;
    uas.Location.HorizAccuracy = ODID_HOR_ACC_10_METER;
    uas.Location.VertAccuracy = ODID_VER_ACC_10_METER;
    uas.Location.BaroAccuracy = ODID_VER_ACC_10_METER;
    uas.Location.SpeedAccuracy = ODID_SPEED_ACC_1_METERS_PER_SECOND;
    uas.Location.TSAccuracy = ODID_TIME_ACC_0_1_SECOND;
    uas.Location.TimeStamp = 1234.5f;
    uas.LocationValid = 1;

    uas.SelfID.DescType = ODID_DESC_TYPE_TEXT;
    strcpy(uas.SelfID.Desc, "Test flight");
    uas.SelfIDValid = 1;

    uas.System.OperatorLocationType = ODID_OPERATOR_LOCATION_TYPE_TAKEOFF;
    uas.System.ClassificationType = ODID_CLASSIFICATION_TYPE_EU;
    uas.System.OperatorLatitude = 52.2310000;
    uas.System.OperatorLongitude = 21.0050000;
    uas.System.AreaCount = 1;
    uas.System.AreaRadius = 0;
    uas.System.AreaCeiling = -1000.0f;
    uas.System.AreaFloor = -1000.0f;
    uas.System.CategoryEU = ODID_CATEGORY_EU_OPEN;
    uas.System.ClassEU = ODID_CLASS_EU_CLASS_1;
    uas.System.OperatorAltitudeGeo = 120.0f;
    uas.System.Timestamp = 250000000;
    uas.SystemValid = 1;

    uas.OperatorID.OperatorIdType = ODID_OPERATOR_ID;
    strcpy(uas.OperatorID.OperatorId, "POL1234567890ABC");
    uas.OperatorIDValid = 1;

    ODID_BasicID_encoded basic_serial, basic_registration;
    ODID_Location_encoded location;
    ODID_SelfID_encoded self_id;
    ODID_System_encoded system_message;
    ODID_OperatorID_encoded operator_id;
    if (encodeBasicIDMessage(&basic_serial, &uas.BasicID[0]) != ODID_SUCCESS ||
        encodeBasicIDMessage(&basic_registration, &uas.BasicID[1]) != ODID_SUCCESS ||
        encodeLocationMessage(&location, &uas.Location) != ODID_SUCCESS ||
        encodeSelfIDMessage(&self_id, &uas.SelfID) != ODID_SUCCESS ||
        encodeSystemMessage(&system_message, &uas.System) != ODID_SUCCESS ||
        encodeOperatorIDMessage(&operator_id, &uas.OperatorID) != ODID_SUCCESS) {
        fprintf(stderr, "scenario 1: encoding failed\n");
        return 1;
    }

    printf("// Generated by tools/rid_vectors/gen_vectors.c with the reference\n");
    printf("// implementation opendroneid-core-c (protocol version %d). Do not edit by hand.\n\n", ODID_PROTOCOL_VERSION);
    printf("#pragma once\n\n#include <stdint.h>\n\nnamespace rid_vectors {\n\n");

    printf("const int PROTOCOL_VERSION = %d;\n\n", ODID_PROTOCOL_VERSION);

    print_array("S1_BASIC_SERIAL", (const uint8_t*)&basic_serial, ODID_MESSAGE_SIZE);
    print_array("S1_BASIC_REGISTRATION", (const uint8_t*)&basic_registration, ODID_MESSAGE_SIZE);
    print_array("S1_LOCATION", (const uint8_t*)&location, ODID_MESSAGE_SIZE);
    print_array("S1_SELF_ID", (const uint8_t*)&self_id, ODID_MESSAGE_SIZE);
    print_array("S1_SYSTEM", (const uint8_t*)&system_message, ODID_MESSAGE_SIZE);
    print_array("S1_OPERATOR_ID", (const uint8_t*)&operator_id, ODID_MESSAGE_SIZE);

    print_location_expectations("S1", &location);

    ODID_System_data system_decoded;
    decodeSystemMessage(&system_decoded, &system_message);
    printf("const int32_t S1_OPERATOR_LAT_E7 = %d;\n", (int)system_message.OperatorLatitude);
    printf("const int32_t S1_OPERATOR_LON_E7 = %d;\n", (int)system_message.OperatorLongitude);
    printf("const float S1_OPERATOR_ALT_GEO = %.1ff;\n", system_decoded.OperatorAltitudeGeo);
    printf("const int S1_OPERATOR_LOCATION_TYPE = %d;\n", (int)system_decoded.OperatorLocationType);
    printf("const int S1_CLASSIFICATION_TYPE = %d;\n", (int)system_decoded.ClassificationType);
    printf("const int S1_CATEGORY_EU = %d;\n", (int)system_decoded.CategoryEU);
    printf("const int S1_CLASS_EU = %d;\n", (int)system_decoded.ClassEU);
    printf("const uint32_t S1_SYSTEM_TIMESTAMP = %uu;\n", (unsigned)system_decoded.Timestamp);
    printf("const int S1_UA_TYPE = %d;\n", (int)uas.BasicID[0].UAType);
    printf("const int S1_ID_TYPE_SERIAL = %d;\n", (int)uas.BasicID[0].IDType);
    printf("const int S1_ID_TYPE_REGISTRATION = %d;\n\n", (int)uas.BasicID[1].IDType);

    uint8_t buffer[1024];
    int len = odid_message_build_pack(&uas, buffer, sizeof(buffer));
    if (len <= 0) {
        fprintf(stderr, "scenario 1: pack failed (%d)\n", len);
        return 1;
    }
    print_array("S1_PACK", buffer, (size_t)len);

    len = odid_wifi_build_message_pack_beacon_frame(&uas, mac, "RID-TEST", 8, 100, 7, buffer, sizeof(buffer));
    if (len <= 0) {
        fprintf(stderr, "scenario 1: beacon frame failed (%d)\n", len);
        return 1;
    }
    print_array("S1_WIFI_BEACON", buffer, (size_t)len);
    printf("const uint8_t S1_WIFI_BEACON_COUNTER = 7;\n\n");

    len = odid_wifi_build_message_pack_nan_action_frame(&uas, mac, 9, buffer, sizeof(buffer));
    if (len <= 0) {
        fprintf(stderr, "scenario 1: NAN frame failed (%d)\n", len);
        return 1;
    }
    print_array("S1_WIFI_NAN", buffer, (size_t)len);
    printf("const uint8_t S1_WIFI_NAN_COUNTER = 9;\n\n");

    len = odid_wifi_build_nan_sync_beacon_frame(mac, buffer, sizeof(buffer));
    if (len <= 0) {
        fprintf(stderr, "NAN sync beacon failed (%d)\n", len);
        return 1;
    }
    print_array("NAN_SYNC_BEACON", buffer, (size_t)len);   /* carries no Remote ID */

    print_array("TRANSMITTER_MAC", (const uint8_t*)mac, 6);

    print_ble_advert("S1_BLE_BASIC_SERIAL", (const uint8_t*)&basic_serial, 21);
    print_ble_advert("S1_BLE_LOCATION", (const uint8_t*)&location, 22);
    print_ble_advert("S1_BLE_SYSTEM", (const uint8_t*)&system_message, 23);
    print_ble_advert("S1_BLE_OPERATOR_ID", (const uint8_t*)&operator_id, 24);

    /* ------------- scenario 2: other hemisphere, limits and "unknown" values ------------- */
    ODID_Location_data edge;
    odid_initLocationData(&edge);
    edge.Status = ODID_STATUS_GROUND;
    edge.Direction = 45.0f;
    edge.SpeedHorizontal = 100.0f;       /* above 63.75 m/s: uses the coarse multiplier */
    edge.SpeedVertical = 5.0f;
    edge.Latitude = -33.9248685;
    edge.Longitude = -70.6482700;
    edge.AltitudeBaro = INV_ALT;         /* unknown */
    edge.AltitudeGeo = 2850.5f;
    edge.HeightType = ODID_HEIGHT_REF_OVER_TAKEOFF;
    edge.Height = INV_ALT;               /* unknown */
    edge.TimeStamp = INV_TIMESTAMP;      /* unknown */
    ODID_Location_encoded edge_encoded;
    if (encodeLocationMessage(&edge_encoded, &edge) != ODID_SUCCESS) {
        fprintf(stderr, "scenario 2: encoding failed\n");
        return 1;
    }
    print_array("S2_LOCATION", (const uint8_t*)&edge_encoded, ODID_MESSAGE_SIZE);
    print_location_expectations("S2", &edge_encoded);

    ODID_Location_data unknown;
    odid_initLocationData(&unknown);     /* everything "unknown", position 0/0 */
    ODID_Location_encoded unknown_encoded;
    if (encodeLocationMessage(&unknown_encoded, &unknown) != ODID_SUCCESS) {
        fprintf(stderr, "scenario 3: encoding failed\n");
        return 1;
    }
    print_array("S3_LOCATION_ALL_UNKNOWN", (const uint8_t*)&unknown_encoded, ODID_MESSAGE_SIZE);

    printf("}  // namespace rid_vectors\n");
    return 0;
}
