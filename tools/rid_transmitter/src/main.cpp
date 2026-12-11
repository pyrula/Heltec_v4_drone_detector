// Remote ID test transmitter for a Heltec V4 (ESP32-S3).
//
// Broadcasts the Remote ID of a made-up drone so the detector can be tested without a
// real one: WiFi beacons, WiFi NAN frames and Bluetooth 4 advertisements, as described
// by ASTM F3411 / EN 4709-002. The drone "flies" a 150 m circle around a centre point.
//
// It transmits nothing until told to, and stops by itself after the requested time.
// The identifier must start with "TEST".
//
// Control over USB serial, 115200 baud, one command per line:
//   start [seconds]        transmit for that long (default 60, at most 600)
//   stop
//   status
//   set wifi on|off        WiFi beacons
//   set nan on|off         WiFi NAN frames
//   set ble on|off         Bluetooth 4 advertisements
//   set interval <ms>      time between WiFi transmissions (100..5000, default 500)
//   set channel <1..13>    WiFi channel for beacons (NAN always uses channel 6); the ESP32-C5 build
//                          also takes 36...165 (NAN then uses channel 149)
//   set lat <degrees> | set lon <degrees> | set alt <metres>   centre of the flight
//   set id <text>          drone identifier, must start with TEST
//
// It can also pretend to be the WiFi network of a drone that has no Remote ID: an
// ordinary access point beacon, ten a second, on the beacon channel.
//   set net on|off         network beacons (default off)
//   set ssid <name>        network name, up to 32 characters, spaces allowed
//   set hidden on|off      send the beacons with an empty name
//   set oui <XX:XX:XX>|own first three bytes of the network's address: a maker's prefix,
//                          or this board's own address (then the same as the Remote ID beacons)
//   set netsec open|wpa2   how the network says it is protected (default open); no device can
//                          connect either way, the beacons only say so
//
// For testing the watch of networks it can play an "evil twin": a second network under the same
// name ('set ssid'), announced next to the first or instead of it.
//   set twin on|off        beacons of the twin (default off)
//   set twinsec open|wpa2  how the twin says it is protected (default open)
//   set twinaddr made-up|<XX:XX:XX:XX:XX:XX>  the twin's address: 02:47:55:45:00:01 (default), or
//                          a given one - the copy of a real access point's address
//
// For testing the WiFi guard it can send the frames an attacker uses to throw devices off a
// network (deauthentication). They always name a made-up network, 02:47:55:41:xx:xx, that no
// device is connected to, so they cannot disconnect anything; they only have to be heard.
//   set deauth on|off      disconnect frames (default off)
//   set deauthrate <1..200>  frames per second (default 25)
//   set deauthall on|off   address them to all devices instead of one made-up device
//   set deauthspread on|off  name a different made-up network in every frame (64 in turn)
//   set deauthrepeats <0..7>  send every frame that many more times, marked as a repetition with
//                          the same running number: what a router does when a device does not answer
//   set deauthboth on|off  send in the name of the network and of the device in turn, as attack tools do
//   set deauthreason <1..65535>  the reason code given (default 7, as aireplay-ng gives)
//   set deauthseq run|marauder|zero  the running number of the frames: counted up (default), or
//                          always 4095 as ESP32 Marauder writes it, or always 0
//   set deauthpair on|off  follow every frame with a disassociation, as the ESP8266 Deauther does
//
// It can also announce networks that do not exist, as a "beacon flood" tool does: open networks
// named TEST-FLOOD-..., from made-up addresses 02:47:55:42:xx:xx, on the beacon channel.
//   set flood on|off       beacons of made-up networks (default off)
//   set floodcount <1..200>  how many networks the list has (default 60); they are announced in turn
//   set floodrate <1..400> beacons per second, all networks together (default 100)
//   set floodrandom on|off a new made-up address and name with every beacon instead of a list
//   set floodseq run|stop|marauder  the running number of the frames: counted up by the WiFi driver
//                          (default), or always zero, as tools that send a fixed template do, or
//                          always 1740, the number in ESP32 Marauder's template
//   set floodnames test|rickroll  the names of the list: TEST-FLOOD-... (default), or the eight
//                          names of ESP32 Marauder's "rick roll" list in turn
//
// And it can play the "karma" trick: one made-up address, 02:47:55:43:00:01, that announces itself
// under one network name after the other (TEST-KARMA-01 to -12), as an attacker does who answers
// "that is me" to whatever network a device asks for. The answers go to a made-up device.
//   set karma on|off       such answers (default off)
//   set karmarate <1..100> answers per second (default 10); each one carries the next name
//   set karmaloud on|off   send them as beacons to everybody instead of as answers to one device
//
// To test the recognition of known attack tools it can announce itself the way a Pwnagotchi does:
// a beacon from that tool's fixed address de:ad:be:ef:de:ad, with a description that names it
// "TEST-HELTEC". A real Pwnagotchi nearby would see a peer of that name, nothing more.
//   set pwn on|off         such announcements, two a second (default off)
// A tool's own network under its default name: set ssid pwned, set net on.
//
// (The clock value inside the beacons cannot be chosen: the ESP32 writes its own clock into every
// beacon it sends, whatever the frame handed to it says. Measured on 2026-12-04. So all the made-up
// networks carry one and the same running clock - as they would from any flood tool on this chip.)
//
// The Remote ID frames themselves are built by the reference implementation opendroneid-core-c.
//
// The same program builds for an ESP32-C5 board (second environment in platformio.ini), to
// test the detector unit in the 5 GHz band: 'set channel' then also takes 36...165, and the
// NAN frames go out on channel 149 when the beacon channel is a 5 GHz one. That build has no
// Bluetooth part and sends with 10 dBm.

#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <math.h>
#if __has_include(<esp_mac.h>)
  #include <esp_mac.h>   // esp_read_mac(), where the newer framework keeps it
#endif

#if CONFIG_IDF_TARGET_ESP32C5
  #define TX_HAS_5GHZ 1
  #define TX_POWER_QUARTER_DBM 40   // 10 dBm: within what the 5 GHz band allows everywhere in it
#else
  #define TX_HAS_BLE 1
  #define LED_PIN 35
  #include <BLEDevice.h>
  #include <esp_gap_ble_api.h>
#endif

extern "C" {
#include <opendroneid.h>
#include <odid_wifi.h>
}

#define NAN_CHANNEL        6
#define NAN_CHANNEL_5      149      // ... and in the 5 GHz band
#define FLIGHT_RADIUS_M    150.0
#define FLIGHT_SPEED_MPS   8.0f
#define FLIGHT_HEIGHT_M    60.0f
#define BLE_ROTATE_MILLIS  250      // each Bluetooth message stays on air this long
#define NET_BEACON_MILLIS  102      // 100 time units: what access points use
#define MAX_SSID_LEN       32
#define DEFAULT_SECONDS    60
#define MAX_SECONDS        600
#define SECONDS_2019       1546300800UL   // Remote ID time starts on 2019-01-01

// The running number of the frames we send ourselves.
enum SequenceMode : uint8_t {
  SEQUENCE_RUNS,       // counted up, as a real transmitter does
  SEQUENCE_ZERO,       // always 0
  SEQUENCE_MARAUDER,   // what ESP32 Marauder's templates hold: 1740 in beacons, 4095 in disconnects
};

#define PWNAGOTCHI_MILLIS  500      // time between the announcements of the made-up Pwnagotchi

struct Config {
  bool wifi_beacon = true;
  bool wifi_nan = true;
#ifdef TX_HAS_BLE
  bool ble = true;
#else
  bool ble = false;
#endif
  uint32_t interval_ms = 500;
  uint8_t channel = 6;
  double lat = 52.2297;
  double lon = 21.0122;
  float ground_alt = 110.0f;
  char id[ODID_ID_SIZE + 1] = "TEST-HELTEC-0001";

  bool net = false;                              // beacons of a made-up drone network
  char ssid[MAX_SSID_LEN + 1] = "TELLO-TEST01";
  bool ssid_hidden = false;
  bool own_address = true;                       // false: 'oui' replaces the first three bytes
  uint8_t oui[3] = { 0, 0, 0 };
  bool net_wpa2 = false;                         // its beacons say "protected with WPA2"

  bool twin = false;                             // a second network under the same name
  bool twin_wpa2 = false;
  uint8_t twin_address[6] = { 0x02, 0x47, 0x55, 0x45, 0x00, 0x01 };   // locally administered: 02 'G' 'U' 'E'

  bool deauth = false;                           // disconnect frames about a made-up network
  uint32_t deauth_rate = 25;                     // per second
  bool deauth_all = false;                       // addressed to all devices
  bool deauth_spread = false;                    // a different made-up network in every frame
  uint32_t deauth_repeats = 0;                   // repetitions of every frame
  bool deauth_both = false;                      // in the name of the network and of the device in turn
  uint16_t deauth_reason = 7;
  uint8_t deauth_sequence = SEQUENCE_RUNS;       // SequenceMode
  bool deauth_pair = false;                      // every frame followed by a disassociation

  bool flood = false;                            // beacons of made-up networks
  uint32_t flood_count = 60;                     // networks in the list
  uint32_t flood_rate = 100;                     // beacons per second, all networks together
  bool flood_random = false;                     // a new address with every beacon
  uint8_t flood_sequence = SEQUENCE_RUNS;        // SequenceMode
  bool flood_rick_roll = false;                  // names of Marauder's list instead of TEST-FLOOD-...

  bool karma = false;                            // one address under many network names
  uint32_t karma_rate = 10;                      // frames per second
  bool karma_loud = false;                       // as beacons instead of answers to a search

  bool pwnagotchi = false;                       // announcements the way a Pwnagotchi sends them
};

static Config config;
static ODID_UAS_Data uas;

static bool transmitting = false;
static uint32_t started_at = 0;
static uint32_t stop_at = 0;
static uint32_t next_wifi_at = 0;
static uint32_t next_ble_at = 0;
static uint32_t next_net_at = 0;
static uint32_t next_deauth_at = 0;
static uint32_t next_karma_at = 0;
static uint32_t next_pwnagotchi_at = 0;
static uint32_t next_twin_at = 0;
static uint32_t flood_started_at = 0;
static uint32_t flood_due = 0;   // beacons that should have gone out since the start

static uint8_t wifi_mac[6];
static uint8_t frame_buffer[1024];
static uint8_t beacon_counter = 0;
static uint8_t nan_counter = 0;
static uint8_t ble_counter = 0;
static int ble_message_index = 0;
static volatile bool ble_advertising = false;

static uint32_t beacons_sent = 0;
static uint32_t nan_sent = 0;
static uint32_t ble_updates = 0;
static uint32_t net_sent = 0;
static uint32_t deauth_sent = 0;
static uint32_t flood_sent = 0;
static uint32_t karma_sent = 0;
static uint32_t pwnagotchi_sent = 0;
static uint32_t twin_sent = 0;
static uint32_t tx_errors = 0;

static char line[96];
static size_t line_len = 0;

/* ---------------------------------- simulated flight ---------------------------------- */

static void fillStaticData() {
  odid_initUasData(&uas);

  uas.BasicID[0].UAType = ODID_UATYPE_HELICOPTER_OR_MULTIROTOR;
  uas.BasicID[0].IDType = ODID_IDTYPE_SERIAL_NUMBER;
  strncpy(uas.BasicID[0].UASID, config.id, ODID_ID_SIZE);
  uas.BasicIDValid[0] = 1;

  uas.SelfID.DescType = ODID_DESC_TYPE_TEXT;
  strcpy(uas.SelfID.Desc, "RID test transmitter");
  uas.SelfIDValid = 1;

  uas.System.OperatorLocationType = ODID_OPERATOR_LOCATION_TYPE_TAKEOFF;
  uas.System.ClassificationType = ODID_CLASSIFICATION_TYPE_EU;
  uas.System.OperatorLatitude = config.lat;
  uas.System.OperatorLongitude = config.lon;
  uas.System.AreaCount = 1;
  uas.System.AreaRadius = 0;
  uas.System.AreaCeiling = INV_ALT;
  uas.System.AreaFloor = INV_ALT;
  uas.System.CategoryEU = ODID_CATEGORY_EU_OPEN;
  uas.System.ClassEU = ODID_CLASS_EU_CLASS_1;
  uas.System.OperatorAltitudeGeo = config.ground_alt;
  uas.SystemValid = 1;

  uas.OperatorID.OperatorIdType = ODID_OPERATOR_ID;
  strcpy(uas.OperatorID.OperatorId, "TEST-OPERATOR");
  uas.OperatorIDValid = 1;
}

// Moves the drone along its circle; called before every transmission.
static void updateFlight(uint32_t now) {
  double seconds = (now - started_at) / 1000.0;
  double angle = seconds * FLIGHT_SPEED_MPS / FLIGHT_RADIUS_M;   // radians, clockwise from north
  double north = FLIGHT_RADIUS_M * cos(angle);
  double east = FLIGHT_RADIUS_M * sin(angle);

  uas.Location.Status = ODID_STATUS_AIRBORNE;
  uas.Location.Latitude = config.lat + north / 111320.0;
  uas.Location.Longitude = config.lon + east / (111320.0 * cos(config.lat * M_PI / 180.0));
  uas.Location.Direction = fmodf((float)(angle * 180.0 / M_PI) + 90.0f, 360.0f);   // tangent to the circle
  uas.Location.SpeedHorizontal = FLIGHT_SPEED_MPS;
  uas.Location.SpeedVertical = 0.0f;
  uas.Location.AltitudeBaro = INV_ALT;
  uas.Location.AltitudeGeo = config.ground_alt + FLIGHT_HEIGHT_M;
  uas.Location.HeightType = ODID_HEIGHT_REF_OVER_GROUND;
  uas.Location.Height = FLIGHT_HEIGHT_M;
  uas.Location.HorizAccuracy = ODID_HOR_ACC_10_METER;
  uas.Location.VertAccuracy = ODID_VER_ACC_10_METER;
  uas.Location.BaroAccuracy = ODID_VER_ACC_UNKNOWN;
  uas.Location.SpeedAccuracy = ODID_SPEED_ACC_1_METERS_PER_SECOND;
  uas.Location.TSAccuracy = ODID_TIME_ACC_1_0_SECOND;
  uas.Location.TimeStamp = fmodf(seconds, 3600.0f);
  uas.LocationValid = 1;

  // no real clock on this board: a plausible, steadily increasing time
  uas.System.Timestamp = 1764633600UL - SECONDS_2019 + (uint32_t)seconds;   // from 2025-12-02
}

/* -------------------------------------- WiFi -------------------------------------- */

static bool startWifi() {
  if (!WiFi.mode(WIFI_STA)) {
    return false;
  }
  esp_wifi_get_mac(WIFI_IF_STA, wifi_mac);
#ifdef TX_HAS_5GHZ
  // Both bands, and every 20 MHz channel from 36 to 165 (one bit each, channel 36 is bit 1):
  // left alone the driver tunes to the few channels of its world-safe domain only.
  esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO);
  wifi_country_t country;
  memset(&country, 0, sizeof(country));
  memcpy(country.cc, "01", 2);
  country.schan = 1;
  country.nchan = 13;
  country.policy = WIFI_COUNTRY_POLICY_MANUAL;
  country.wifi_5g_channel_mask = 0x03FFFFFE;
  esp_wifi_set_country(&country);
  esp_wifi_set_max_tx_power(TX_POWER_QUARTER_DBM);
#endif
  esp_wifi_set_promiscuous(true);   // lets us choose the channel without being connected
  return true;
}

static void stopWifi() {
  esp_wifi_set_promiscuous(false);
  WiFi.mode(WIFI_OFF);
}

static void sendRaw(uint8_t channel, int len, uint32_t& counter) {
  if (len <= 0) {
    tx_errors++;
    return;
  }
  esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
  if (esp_wifi_80211_tx(WIFI_IF_STA, frame_buffer, len, true) == ESP_OK) {
    counter++;
  } else {
    tx_errors++;
  }
}

static void sendWifi() {
  uint16_t interval_tu = (uint16_t)(config.interval_ms * 1000UL / 1024UL);

  if (config.wifi_beacon) {
    int len = odid_wifi_build_message_pack_beacon_frame(&uas, (char*)wifi_mac, "RID-TEST", 8, interval_tu,
                                                        ++beacon_counter, frame_buffer, sizeof(frame_buffer));
    sendRaw(config.channel, len, beacons_sent);
  }
  if (config.wifi_nan) {
    int len = odid_wifi_build_message_pack_nan_action_frame(&uas, (char*)wifi_mac, ++nan_counter, frame_buffer,
                                                            sizeof(frame_buffer));
    sendRaw(config.channel > 14 ? NAN_CHANNEL_5 : NAN_CHANNEL, len, nan_sent);
  }
}

// The address the made-up network transmits from.
static void networkAddress(uint8_t dest[6]) {
  esp_read_mac(dest, ESP_MAC_WIFI_STA);
  if (!config.own_address) {
    memcpy(dest, config.oui, 3);
  }
}

// Puts the beacon of an open access point into frame_buffer and returns its length.
// With 'answer_to' it is the answer to a device that searched for networks instead: the
// same frame, addressed to that device.
static size_t buildBeacon(const uint8_t address[6], const char* name, size_t name_len,
                          const uint8_t* answer_to = NULL, bool wpa2 = false) {
  size_t n = 0;
  frame_buffer[n++] = answer_to != NULL ? 0x50 : 0x80;   // answer to a search ("probe response") : beacon
  frame_buffer[n++] = 0x00;
  frame_buffer[n++] = 0x00;   // duration
  frame_buffer[n++] = 0x00;
  if (answer_to != NULL) {
    memcpy(&frame_buffer[n], answer_to, 6);
  } else {
    memset(&frame_buffer[n], 0xFF, 6);   // to everybody
  }
  n += 6;
  memcpy(&frame_buffer[n], address, 6);   // from
  n += 6;
  memcpy(&frame_buffer[n], address, 6);   // network address
  n += 6;
  frame_buffer[n++] = 0x00;   // sequence number: filled in by the driver
  frame_buffer[n++] = 0x00;
  uint64_t timestamp = (uint64_t)micros();   // replaced by the chip's own clock when the frame goes out
  memcpy(&frame_buffer[n], &timestamp, 8);
  n += 8;
  frame_buffer[n++] = 0x64;   // interval: 100 time units
  frame_buffer[n++] = 0x00;
  frame_buffer[n++] = wpa2 ? 0x11 : 0x01;   // capabilities: access point (and "encrypted"), short slot time
  frame_buffer[n++] = 0x04;
  frame_buffer[n++] = 0x00;   // element: network name
  frame_buffer[n++] = (uint8_t)name_len;
  memcpy(&frame_buffer[n], name, name_len);
  n += name_len;
  static const uint8_t RATES_AND_CHANNEL[] = { 0x01, 0x08, 0x82, 0x84, 0x8B, 0x96, 0x24, 0x30, 0x48, 0x6C, 0x03, 0x01 };
  memcpy(&frame_buffer[n], RATES_AND_CHANNEL, sizeof(RATES_AND_CHANNEL));
  n += sizeof(RATES_AND_CHANNEL);
  frame_buffer[n++] = config.channel;
  if (wpa2) {
    // how a WPA2 network with a password says what it accepts (RSN element: CCMP, PSK)
    static const uint8_t RSN[] = { 0x30, 0x14, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04, 0x01, 0x00, 0x00,
                                   0x0F, 0xAC, 0x04, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02, 0x00, 0x00 };
    memcpy(&frame_buffer[n], RSN, sizeof(RSN));
    n += sizeof(RSN);
  }
  return n;
}

// An access point beacon as a drone's own WiFi would send it: no Remote ID inside.
static void sendNetworkBeacon() {
  uint8_t address[6];
  networkAddress(address);
  size_t name_len = config.ssid_hidden ? 0 : strlen(config.ssid);
  sendRaw(config.channel, (int)buildBeacon(address, config.ssid, name_len, NULL, config.net_wpa2), net_sent);
}

// The same name from another address: somebody pretending to be that network.
static void sendTwinBeacon() {
  size_t len = buildBeacon(config.twin_address, config.ssid, strlen(config.ssid), NULL, config.twin_wpa2);
  sendRaw(config.channel, (int)len, twin_sent);
}

// The beacon of the next made-up network: one of the list in turn, or one never used before.
static void sendFloodBeacon() {
  static uint32_t list_index = 0;
  static uint32_t random_counter = 0;
  uint8_t address[6] = { 0x02, 0x47, 0x55, 0x42, 0x00, 0x00 };   // locally administered: 02 'G' 'U' 'B'
  char name[MAX_SSID_LEN + 1];
  if (config.flood_random) {
    if (random_counter == 0) {
      random_counter = esp_random();   // a different series after every restart of this board
    }
    random_counter++;
    address[3] = (uint8_t)(0x80 | (random_counter >> 16));   // 02:47:55:80..FF: apart from the list's addresses
    address[4] = (uint8_t)(random_counter >> 8);
    address[5] = (uint8_t)random_counter;
    snprintf(name, sizeof(name), "TEST-FLOOD-%06X", (unsigned)(random_counter & 0xFFFFFF));
  } else {
    list_index = (list_index + 1) % config.flood_count;
    address[5] = (uint8_t)list_index;
    if (config.flood_rick_roll) {
      // the list in ESP32 Marauder's WiFiScan.h; with floodcount 8 exactly what that tool announces
      static const char* const RICK_ROLL[8] = {
        "01 Never gonna give you up", "02 Never gonna let you down", "03 Never gonna run around",
        "04 and desert you",          "05 Never gonna make you cry", "06 Never gonna say goodbye",
        "07 Never gonna tell a lie",  "08 and hurt you",
      };
      snprintf(name, sizeof(name), "%s", RICK_ROLL[list_index % 8]);
    } else {
      snprintf(name, sizeof(name), "TEST-FLOOD-%03u", (unsigned)(list_index + 1));
    }
  }
  int len = (int)buildBeacon(address, name, strlen(name));
  if (config.flood_sequence == SEQUENCE_RUNS) {
    sendRaw(config.channel, len, flood_sent);   // the driver numbers the frames
    return;
  }
  if (config.flood_sequence == SEQUENCE_MARAUDER) {
    frame_buffer[22] = 0xC0;   // as in that tool's beacon template
    frame_buffer[23] = 0x6C;
  }
  esp_wifi_set_channel(config.channel, WIFI_SECOND_CHAN_NONE);
  if (esp_wifi_80211_tx(WIFI_IF_STA, frame_buffer, len, false) == ESP_OK) {   // false: the number in the frame stays
    flood_sent++;
  } else {
    tx_errors++;
  }
}

// One address, the next of twelve names: as an answer to a made-up device, or as a beacon.
static void sendKarma() {
  static uint32_t name_index = 0;
  static const uint8_t ADDRESS[6] = { 0x02, 0x47, 0x55, 0x43, 0x00, 0x01 };   // locally administered: 02 'G' 'U' 'C'
  static const uint8_t ASKING_DEVICE[6] = { 0x02, 0x47, 0x55, 0x41, 0x00, 0x01 };
  char name[MAX_SSID_LEN + 1];
  name_index = (name_index + 1) % 12;
  snprintf(name, sizeof(name), "TEST-KARMA-%02u", (unsigned)(name_index + 1));
  size_t len = buildBeacon(ADDRESS, name, strlen(name), config.karma_loud ? NULL : ASKING_DEVICE);
  sendRaw(config.channel, (int)len, karma_sent);
}

// A beacon the way a Pwnagotchi announces itself to others of its kind (pwngrid, wifi/pack.go):
// from the fixed address de:ad:be:ef:de:ad, this board's address as the third one, no network
// name, an identity and a description of itself as JSON text.
static void sendPwnagotchi() {
  static const uint8_t SIGNATURE_ADDRESS[6] = { 0xDE, 0xAD, 0xBE, 0xEF, 0xDE, 0xAD };
  static const char IDENTITY[] = "TEST: not a real unit, a test transmitter";
  static const char DESCRIPTION[] =
    "{\"name\":\"TEST-HELTEC\",\"version\":\"test\",\"identity\":\"TEST\",\"pwnd_run\":0,\"pwnd_tot\":0,"
    "\"uptime\":1,\"epoch\":1,\"policy\":{}}";
  uint8_t own_address[6];
  esp_read_mac(own_address, ESP_MAC_WIFI_STA);

  size_t n = 0;
  frame_buffer[n++] = 0x80;   // beacon
  frame_buffer[n++] = 0x00;
  frame_buffer[n++] = 0x00;   // duration
  frame_buffer[n++] = 0x00;
  memset(&frame_buffer[n], 0xFF, 6);   // to everybody
  n += 6;
  memcpy(&frame_buffer[n], SIGNATURE_ADDRESS, 6);
  n += 6;
  memcpy(&frame_buffer[n], own_address, 6);
  n += 6;
  frame_buffer[n++] = 0x00;   // running number: that tool leaves it at zero
  frame_buffer[n++] = 0x00;
  memset(&frame_buffer[n], 0, 8);   // clock (the chip writes its own)
  n += 8;
  frame_buffer[n++] = 0x64;   // interval 100
  frame_buffer[n++] = 0x00;
  frame_buffer[n++] = 0x11;   // capabilities 1041, as in pwngrid
  frame_buffer[n++] = 0x04;
  frame_buffer[n++] = 224;    // identity
  frame_buffer[n++] = (uint8_t)(sizeof(IDENTITY) - 1);
  memcpy(&frame_buffer[n], IDENTITY, sizeof(IDENTITY) - 1);
  n += sizeof(IDENTITY) - 1;
  frame_buffer[n++] = 222;    // description
  frame_buffer[n++] = (uint8_t)(sizeof(DESCRIPTION) - 1);
  memcpy(&frame_buffer[n], DESCRIPTION, sizeof(DESCRIPTION) - 1);
  n += sizeof(DESCRIPTION) - 1;

  esp_wifi_set_channel(config.channel, WIFI_SECOND_CHAN_NONE);
  if (esp_wifi_80211_tx(WIFI_IF_STA, frame_buffer, (int)n, false) == ESP_OK) {
    pwnagotchi_sent++;
  } else {
    tx_errors++;
  }
}

// The WiFi library refuses to send deauthentication frames: it asks this function first.
// Ours lets every frame pass (the linker is told to prefer it, see platformio.ini). The
// only such frames this program builds are the ones below, about a network that does not exist.
extern "C" int ieee80211_raw_frame_sanity_check(int32_t, int32_t, int32_t) {
  return 0;
}

// A deauthentication frame "from" a made-up access point. No device is connected to it,
// so no device acts on the frame.
static void sendDisconnect() {
  static uint16_t spread_counter = 0;
  static uint16_t running_number = 0;
  static bool from_device = false;
  uint8_t network[6] = { 0x02, 0x47, 0x55, 0x41, 0x52, 0x44 };   // locally administered: 02 'G' 'U' 'A' 'R' 'D'
  static const uint8_t DEVICE[6] = { 0x02, 0x47, 0x55, 0x41, 0x00, 0x01 };
  if (config.deauth_spread) {
    network[4] = 0x53;
    network[5] = (uint8_t)(spread_counter++ % 64);
  }

  size_t n = 0;
  frame_buffer[n++] = 0xC0;   // deauthentication
  frame_buffer[n++] = 0x00;
  frame_buffer[n++] = 0x3A;   // duration
  frame_buffer[n++] = 0x01;
  from_device = config.deauth_both && !config.deauth_all && !from_device;
  if (config.deauth_all) {
    memset(&frame_buffer[n], 0xFF, 6);
  } else {
    memcpy(&frame_buffer[n], from_device ? network : DEVICE, 6);   // to
  }
  n += 6;
  memcpy(&frame_buffer[n], from_device ? DEVICE : network, 6);     // from
  n += 6;
  memcpy(&frame_buffer[n], network, 6);   // network address
  n += 6;
  running_number = (uint16_t)((running_number + 1) & 0x0FFF);
  uint16_t number = config.deauth_sequence == SEQUENCE_MARAUDER ? 0x0FFF   // bytes f0 ff, as in that tool's template
                    : config.deauth_sequence == SEQUENCE_ZERO   ? 0
                                                                : running_number;
  frame_buffer[n++] = (uint8_t)(number << 4);   // our own running number, so repetitions can repeat it
  frame_buffer[n++] = (uint8_t)(number >> 4);
  frame_buffer[n++] = (uint8_t)(config.deauth_reason & 0xFF);
  frame_buffer[n++] = (uint8_t)(config.deauth_reason >> 8);

  esp_wifi_set_channel(config.channel, WIFI_SECOND_CHAN_NONE);
  for (uint32_t copy = 0; copy <= config.deauth_repeats; copy++) {
    if (copy == 1) {
      frame_buffer[1] |= 0x08;   // "this is a repetition"
    }
    // false: the driver must not replace our running number with its own
    if (esp_wifi_80211_tx(WIFI_IF_STA, frame_buffer, (int)n, false) == ESP_OK) {
      deauth_sent++;
    } else {
      tx_errors++;
    }
  }
  if (config.deauth_pair) {
    frame_buffer[0] = 0xA0;   // the same frame as a disassociation
    frame_buffer[1] = 0x00;
    if (esp_wifi_80211_tx(WIFI_IF_STA, frame_buffer, (int)n, false) == ESP_OK) {
      deauth_sent++;
    } else {
      tx_errors++;
    }
  }
}

/* ------------------------------------ Bluetooth ------------------------------------ */

#ifdef TX_HAS_BLE

static esp_ble_adv_params_t adv_params;

static void onGapEvent(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t* param) {
  if (event == ESP_GAP_BLE_ADV_DATA_RAW_SET_COMPLETE_EVT && transmitting && config.ble && !ble_advertising) {
    esp_ble_gap_start_advertising(&adv_params);
  } else if (event == ESP_GAP_BLE_ADV_START_COMPLETE_EVT) {
    ble_advertising = param->adv_start_cmpl.status == ESP_BT_STATUS_SUCCESS;
  } else if (event == ESP_GAP_BLE_ADV_STOP_COMPLETE_EVT) {
    ble_advertising = false;
  }
}

static void startBle() {
  memset(&adv_params, 0, sizeof(adv_params));
  adv_params.adv_int_min = 0xA0;   // 100 ms
  adv_params.adv_int_max = 0xA0;
  adv_params.adv_type = ADV_TYPE_NONCONN_IND;
  adv_params.own_addr_type = BLE_ADDR_TYPE_PUBLIC;   // the same address for every message
  adv_params.channel_map = ADV_CHNL_ALL;
  adv_params.adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY;
}

// One Remote ID message per advertisement: service data for UUID 0xFFFA.
static void sendBleMessage() {
  ODID_Message_encoded message;
  memset(&message, 0, sizeof(message));
  int result = ODID_FAIL;
  switch (ble_message_index) {
    case 0:
      result = encodeBasicIDMessage(&message.basicId, &uas.BasicID[0]);
      break;
    case 1:
      result = encodeLocationMessage(&message.location, &uas.Location);
      break;
    case 2:
      result = encodeSystemMessage(&message.system, &uas.System);
      break;
    default:
      result = encodeOperatorIDMessage(&message.operatorId, &uas.OperatorID);
      break;
  }
  ble_message_index = (ble_message_index + 1) % 4;
  if (result != ODID_SUCCESS) {
    tx_errors++;
    return;
  }

  uint8_t advertisement[31];
  size_t n = 0;
  advertisement[n++] = 0x1E;   // element length
  advertisement[n++] = 0x16;   // service data, 16-bit UUID
  advertisement[n++] = 0xFA;   // UUID 0xFFFA
  advertisement[n++] = 0xFF;
  advertisement[n++] = 0x0D;   // application code: Open Drone ID
  advertisement[n++] = ++ble_counter;
  memcpy(&advertisement[n], &message, ODID_MESSAGE_SIZE);
  n += ODID_MESSAGE_SIZE;

  if (esp_ble_gap_config_adv_data_raw(advertisement, n) == ESP_OK) {   // advertising starts in onGapEvent()
    ble_updates++;
  } else {
    tx_errors++;
  }
}

#endif   // TX_HAS_BLE

/* -------------------------------------- control -------------------------------------- */

static void stopTransmitting(const char* why) {
  if (!transmitting) {
    return;
  }
  transmitting = false;
#ifdef TX_HAS_BLE
  esp_ble_gap_stop_advertising();
#endif
  stopWifi();
#ifdef LED_PIN
  digitalWrite(LED_PIN, LOW);
#endif
  Serial.printf("STOPPED (%s): %u beacons, %u nan, %u ble updates, %u network beacons, %u disconnects, "
                "%u flood beacons, %u karma, %u pwnagotchi, %u errors\n",
                why, (unsigned)beacons_sent, (unsigned)nan_sent, (unsigned)ble_updates, (unsigned)net_sent,
                (unsigned)deauth_sent, (unsigned)flood_sent, (unsigned)karma_sent, (unsigned)pwnagotchi_sent,
                (unsigned)tx_errors);
}

static void startTransmitting(uint32_t seconds) {
  if (transmitting) {
    stopTransmitting("restart");
  }
  if ((config.wifi_beacon || config.wifi_nan || config.net || config.deauth || config.flood || config.karma ||
       config.pwnagotchi || config.twin) &&
      !startWifi()) {
    Serial.println("ERROR: WiFi did not start");
    return;
  }
  beacons_sent = nan_sent = ble_updates = net_sent = deauth_sent = flood_sent = karma_sent = tx_errors = 0;
  pwnagotchi_sent = 0;
  twin_sent = 0;
  fillStaticData();
  started_at = millis();
  stop_at = started_at + seconds * 1000UL;
  next_wifi_at = started_at;
  next_ble_at = started_at;
  next_net_at = started_at;
  next_deauth_at = started_at;
  next_karma_at = started_at;
  next_pwnagotchi_at = started_at;
  next_twin_at = started_at + NET_BEACON_MILLIS / 2;   // between the first network's beacons
  flood_started_at = started_at;
  flood_due = 0;
  ble_message_index = 0;
  transmitting = true;
  Serial.printf("STARTED for %u s: id %s, wifi %d nan %d ble %d net %d deauth %d flood %d karma %d pwn %d, "
                "interval %u ms, channel %u\n",
                (unsigned)seconds, config.id, config.wifi_beacon, config.wifi_nan, config.ble, config.net,
                config.deauth, config.flood, config.karma, config.pwnagotchi, (unsigned)config.interval_ms,
                (unsigned)config.channel);
}

static bool parseOnOff(const char* text, bool& value) {
  if (strcmp(text, "on") == 0) {
    value = true;
    return true;
  }
  if (strcmp(text, "off") == 0) {
    value = false;
    return true;
  }
  return false;
}

// "runs", "stands still at 0", or "stands still at <the number of Marauder's template>"
static const char* sequenceText(uint8_t mode, const char* marauder_number) {
  static char text[32];
  if (mode == SEQUENCE_RUNS) {
    return "runs";
  }
  snprintf(text, sizeof(text), "stands still at %s", mode == SEQUENCE_MARAUDER ? marauder_number : "0");
  return text;
}

static void printStatus() {
  uint8_t ble_mac[6];
  esp_read_mac(ble_mac, ESP_MAC_BT);
  esp_read_mac(wifi_mac, ESP_MAC_WIFI_STA);
  Serial.printf("STATUS %s, id %s, wifi %d nan %d ble %d, interval %u ms, channel %u, centre %.5f,%.5f alt %.0f\n",
                transmitting ? "transmitting" : "idle", config.id, config.wifi_beacon, config.wifi_nan, config.ble,
                (unsigned)config.interval_ms, (unsigned)config.channel, config.lat, config.lon, config.ground_alt);
  Serial.printf("ADDRESSES wifi %02X:%02X:%02X:%02X:%02X:%02X ble %02X:%02X:%02X:%02X:%02X:%02X\n", wifi_mac[0],
                wifi_mac[1], wifi_mac[2], wifi_mac[3], wifi_mac[4], wifi_mac[5], ble_mac[0], ble_mac[1], ble_mac[2],
                ble_mac[3], ble_mac[4], ble_mac[5]);
  uint8_t net_mac[6];
  networkAddress(net_mac);
  Serial.printf("NETWORK %s, name \"%s\"%s, address %02X:%02X:%02X:%02X:%02X:%02X, %s\n", config.net ? "on" : "off",
                config.ssid, config.ssid_hidden ? " (hidden)" : "", net_mac[0], net_mac[1], net_mac[2], net_mac[3],
                net_mac[4], net_mac[5], config.net_wpa2 ? "WPA2" : "open");
  Serial.printf("TWIN %s, the same name from %02X:%02X:%02X:%02X:%02X:%02X, %s\n", config.twin ? "on" : "off",
                config.twin_address[0], config.twin_address[1], config.twin_address[2], config.twin_address[3],
                config.twin_address[4], config.twin_address[5], config.twin_wpa2 ? "WPA2" : "open");
  Serial.printf("DISCONNECTS %s, %u per second, to %s, about %s, %u repetitions each, %s\n",
                config.deauth ? "on" : "off", (unsigned)config.deauth_rate,
                config.deauth_all ? "all devices" : "one made-up device",
                config.deauth_spread ? "64 made-up networks in turn" : "the made-up network 02:47:55:41:52:44",
                (unsigned)config.deauth_repeats, config.deauth_both ? "both ways" : "from the network");
  Serial.printf("DISCONNECT FRAMES reason %u, running number %s%s\n", (unsigned)config.deauth_reason,
                sequenceText(config.deauth_sequence, "4095"),
                config.deauth_pair ? ", each followed by a disassociation" : "");
  if (config.flood_random) {
    Serial.printf("FLOOD %s, %u beacons per second, a new made-up network with every beacon\n",
                  config.flood ? "on" : "off", (unsigned)config.flood_rate);
  } else {
    Serial.printf("FLOOD %s, %u beacons per second, %u made-up networks in turn\n", config.flood ? "on" : "off",
                  (unsigned)config.flood_rate, (unsigned)config.flood_count);
  }
  Serial.printf("FLOOD BEACONS running number %s, names %s\n", sequenceText(config.flood_sequence, "1740"),
                config.flood_rick_roll ? "of the \"rick roll\" list" : "TEST-FLOOD-...");
  Serial.printf("KARMA %s, %u per second, 12 names in turn from 02:47:55:43:00:01, as %s\n", config.karma ? "on" : "off",
                (unsigned)config.karma_rate, config.karma_loud ? "beacons" : "answers to a made-up device");
  Serial.printf("PWNAGOTCHI %s, 2 per second, named TEST-HELTEC, from DE:AD:BE:EF:DE:AD\n",
                config.pwnagotchi ? "on" : "off");
  Serial.printf("SENT %u beacons, %u nan, %u ble updates, %u network beacons, %u disconnects, %u flood beacons, "
                "%u karma, %u pwnagotchi, %u errors\n",
                (unsigned)beacons_sent, (unsigned)nan_sent, (unsigned)ble_updates, (unsigned)net_sent,
                (unsigned)deauth_sent, (unsigned)flood_sent, (unsigned)karma_sent, (unsigned)pwnagotchi_sent,
                (unsigned)tx_errors);
}

static void handleSet(char* name, char* value) {
  bool ok = false;
  if (strcmp(name, "wifi") == 0) {
    ok = parseOnOff(value, config.wifi_beacon);
  } else if (strcmp(name, "nan") == 0) {
    ok = parseOnOff(value, config.wifi_nan);
  } else if (strcmp(name, "ble") == 0) {
#ifdef TX_HAS_BLE
    ok = parseOnOff(value, config.ble);
#else
    Serial.println("ERROR: this build (ESP32-C5) has no Bluetooth part");
    return;
#endif
  } else if (strcmp(name, "interval") == 0) {
    long ms = atol(value);
    ok = ms >= 100 && ms <= 5000;
    if (ok) {
      config.interval_ms = (uint32_t)ms;
    }
  } else if (strcmp(name, "channel") == 0) {
    long channel = atol(value);
    ok = channel >= 1 && channel <= 13;
#ifdef TX_HAS_5GHZ
    bool low_5 = channel >= 36 && channel <= 144 && channel % 4 == 0 && !(channel > 64 && channel < 100);
    bool high_5 = channel >= 149 && channel <= 165 && channel % 4 == 1;
    ok = ok || low_5 || high_5;
#endif
    if (ok) {
      config.channel = (uint8_t)channel;
    }
  } else if (strcmp(name, "lat") == 0) {
    double lat = atof(value);
    ok = lat >= -90.0 && lat <= 90.0 && *value != 0;
    if (ok) {
      config.lat = lat;
    }
  } else if (strcmp(name, "lon") == 0) {
    double lon = atof(value);
    ok = lon >= -180.0 && lon <= 180.0 && *value != 0;
    if (ok) {
      config.lon = lon;
    }
  } else if (strcmp(name, "alt") == 0) {
    config.ground_alt = (float)atof(value);
    ok = *value != 0;
  } else if (strcmp(name, "id") == 0) {
    ok = strncmp(value, "TEST", 4) == 0 && strlen(value) <= ODID_ID_SIZE;
    if (ok) {
      strcpy(config.id, value);
    }
  } else if (strcmp(name, "net") == 0) {
    ok = parseOnOff(value, config.net);
  } else if (strcmp(name, "hidden") == 0) {
    ok = parseOnOff(value, config.ssid_hidden);
  } else if (strcmp(name, "ssid") == 0) {
    ok = strlen(value) >= 1 && strlen(value) <= MAX_SSID_LEN;
    if (ok) {
      strcpy(config.ssid, value);
    }
  } else if (strcmp(name, "deauth") == 0) {
    ok = parseOnOff(value, config.deauth);
  } else if (strcmp(name, "deauthall") == 0) {
    ok = parseOnOff(value, config.deauth_all);
  } else if (strcmp(name, "deauthspread") == 0) {
    ok = parseOnOff(value, config.deauth_spread);
  } else if (strcmp(name, "deauthboth") == 0) {
    ok = parseOnOff(value, config.deauth_both);
  } else if (strcmp(name, "deauthrepeats") == 0) {
    long repeats = atol(value);
    ok = repeats >= 0 && repeats <= 7 && *value != 0;
    if (ok) {
      config.deauth_repeats = (uint32_t)repeats;
    }
  } else if (strcmp(name, "deauthrate") == 0) {
    long rate = atol(value);
    ok = rate >= 1 && rate <= 200;
    if (ok) {
      config.deauth_rate = (uint32_t)rate;
    }
  } else if (strcmp(name, "flood") == 0) {
    ok = parseOnOff(value, config.flood);
  } else if (strcmp(name, "floodrandom") == 0) {
    ok = parseOnOff(value, config.flood_random);
  } else if (strcmp(name, "karma") == 0) {
    ok = parseOnOff(value, config.karma);
  } else if (strcmp(name, "karmaloud") == 0) {
    ok = parseOnOff(value, config.karma_loud);
  } else if (strcmp(name, "karmarate") == 0) {
    long rate = atol(value);
    ok = rate >= 1 && rate <= 100;
    if (ok) {
      config.karma_rate = (uint32_t)rate;
    }
  } else if (strcmp(name, "floodseq") == 0) {
    ok = true;
    if (strcmp(value, "run") == 0) {
      config.flood_sequence = SEQUENCE_RUNS;
    } else if (strcmp(value, "stop") == 0) {
      config.flood_sequence = SEQUENCE_ZERO;
    } else if (strcmp(value, "marauder") == 0) {
      config.flood_sequence = SEQUENCE_MARAUDER;
    } else {
      ok = false;
    }
  } else if (strcmp(name, "floodnames") == 0) {
    ok = strcmp(value, "test") == 0 || strcmp(value, "rickroll") == 0;
    if (ok) {
      config.flood_rick_roll = strcmp(value, "rickroll") == 0;
    }
  } else if (strcmp(name, "deauthseq") == 0) {
    ok = true;
    if (strcmp(value, "run") == 0) {
      config.deauth_sequence = SEQUENCE_RUNS;
    } else if (strcmp(value, "zero") == 0) {
      config.deauth_sequence = SEQUENCE_ZERO;
    } else if (strcmp(value, "marauder") == 0) {
      config.deauth_sequence = SEQUENCE_MARAUDER;
    } else {
      ok = false;
    }
  } else if (strcmp(name, "deauthreason") == 0) {
    long reason = atol(value);
    ok = reason >= 1 && reason <= 65535;
    if (ok) {
      config.deauth_reason = (uint16_t)reason;
    }
  } else if (strcmp(name, "deauthpair") == 0) {
    ok = parseOnOff(value, config.deauth_pair);
  } else if (strcmp(name, "pwn") == 0) {
    ok = parseOnOff(value, config.pwnagotchi);
  } else if (strcmp(name, "netsec") == 0 || strcmp(name, "twinsec") == 0) {
    ok = strcmp(value, "open") == 0 || strcmp(value, "wpa2") == 0;
    if (ok) {
      (name[0] == 'n' ? config.net_wpa2 : config.twin_wpa2) = strcmp(value, "wpa2") == 0;
    }
  } else if (strcmp(name, "twin") == 0) {
    ok = parseOnOff(value, config.twin);
  } else if (strcmp(name, "twinaddr") == 0) {
    unsigned b[6];
    if (strcmp(value, "made-up") == 0) {
      static const uint8_t MADE_UP[6] = { 0x02, 0x47, 0x55, 0x45, 0x00, 0x01 };
      memcpy(config.twin_address, MADE_UP, 6);
      ok = true;
    } else if (strlen(value) == 17 &&
               sscanf(value, "%2x:%2x:%2x:%2x:%2x:%2x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6) {
      for (int i = 0; i < 6; i++) {
        config.twin_address[i] = (uint8_t)b[i];
      }
      ok = true;
    }
  } else if (strcmp(name, "floodcount") == 0) {
    long count = atol(value);
    ok = count >= 1 && count <= 200;
    if (ok) {
      config.flood_count = (uint32_t)count;
    }
  } else if (strcmp(name, "floodrate") == 0) {
    long rate = atol(value);
    ok = rate >= 1 && rate <= 400;
    if (ok) {
      config.flood_rate = (uint32_t)rate;
    }
  } else if (strcmp(name, "oui") == 0) {
    unsigned a, b, c;
    if (strcmp(value, "own") == 0) {
      config.own_address = true;
      ok = true;
    } else if (strlen(value) == 8 && sscanf(value, "%2x:%2x:%2x", &a, &b, &c) == 3) {
      config.oui[0] = (uint8_t)a;
      config.oui[1] = (uint8_t)b;
      config.oui[2] = (uint8_t)c;
      config.own_address = false;
      ok = true;
    }
  }

  if (!ok) {
    Serial.println("ERROR: bad setting or value");
    return;
  }
  if (transmitting) {
    fillStaticData();   // identifier and centre take effect at once
  }
  Serial.println("OK");
}

static void handleLine(char* text) {
  char* command = strtok(text, " ");
  if (command == NULL) {
    return;
  }
  if (strcmp(command, "start") == 0) {
    char* argument = strtok(NULL, " ");
    long seconds = argument ? atol(argument) : DEFAULT_SECONDS;
    if (seconds < 1 || seconds > MAX_SECONDS) {
      Serial.printf("ERROR: 1..%d seconds\n", MAX_SECONDS);
      return;
    }
    startTransmitting((uint32_t)seconds);
  } else if (strcmp(command, "stop") == 0) {
    if (transmitting) {
      stopTransmitting("stop command");
    } else {
      Serial.println("OK already idle");
    }
  } else if (strcmp(command, "status") == 0) {
    printStatus();
  } else if (strcmp(command, "set") == 0) {
    char* name = strtok(NULL, " ");
    // a network name may contain spaces: it is the rest of the line
    char* value = name != NULL && strcmp(name, "ssid") == 0 ? strtok(NULL, "") : strtok(NULL, " ");
    if (name == NULL || value == NULL) {
      Serial.println("ERROR: set <name> <value>");
      return;
    }
    handleSet(name, value);
  } else {
    Serial.println("ERROR: unknown command (start, stop, status, set)");
  }
}

void setup() {
  Serial.begin(115200);
#ifdef ESP32_CPU_FREQ
  setCpuFrequencyMhz(ESP32_CPU_FREQ);
#endif
#ifdef LED_PIN
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, LOW);
#endif

#ifdef TX_HAS_BLE
  BLEDevice::init("RID-TEST");
  BLEDevice::setCustomGapHandler(onGapEvent);
  startBle();
#endif

  Serial.println("READY Remote ID test transmitter (idle; send 'start')");
}

void loop() {
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      if (line_len > 0) {
        line[line_len] = 0;
        handleLine(line);
        line_len = 0;
      }
    } else if (line_len < sizeof(line) - 1) {
      line[line_len++] = c;
    }
  }

  if (!transmitting) {
    delay(5);
    return;
  }

  uint32_t now = millis();
  if ((int32_t)(now - stop_at) >= 0) {
    stopTransmitting("time is up");
    return;
  }

  if ((config.wifi_beacon || config.wifi_nan) && (int32_t)(now - next_wifi_at) >= 0) {
    // Counted from the time it was due, not from now: the frames keep their rhythm, as those
    // of a transmitter driven by a timer do, instead of falling behind by a millisecond or
    // two each time.
    next_wifi_at += config.interval_ms;
    if ((int32_t)(now - next_wifi_at) >= 0) {
      next_wifi_at = now + config.interval_ms;   // far behind (a long pause): start the rhythm anew
    }
    updateFlight(now);
#ifdef LED_PIN
    digitalWrite(LED_PIN, HIGH);
#endif
    sendWifi();
#ifdef LED_PIN
    digitalWrite(LED_PIN, LOW);
#endif
  }

  if (config.net && (int32_t)(now - next_net_at) >= 0) {
    next_net_at = now + NET_BEACON_MILLIS;
    sendNetworkBeacon();
  }

  if (config.deauth && (int32_t)(now - next_deauth_at) >= 0) {
    next_deauth_at = now + 1000 / config.deauth_rate;
    sendDisconnect();
  }

  if (config.karma && (int32_t)(now - next_karma_at) >= 0) {
    next_karma_at = now + 1000 / config.karma_rate;
    sendKarma();
  }

  if (config.twin && (int32_t)(now - next_twin_at) >= 0) {
    next_twin_at = now + NET_BEACON_MILLIS;
    sendTwinBeacon();
  }

  if (config.pwnagotchi && (int32_t)(now - next_pwnagotchi_at) >= 0) {
    next_pwnagotchi_at = now + PWNAGOTCHI_MILLIS;
    sendPwnagotchi();
  }

  if (config.flood) {
    // as many as are due by now, a few at a time: a pass of this loop takes several milliseconds
    uint32_t due_by_now = (uint32_t)((uint64_t)(now - flood_started_at) * config.flood_rate / 1000);
    for (int i = 0; i < 8 && flood_due < due_by_now; i++) {
      sendFloodBeacon();
      flood_due++;
    }
    if (due_by_now - flood_due > config.flood_rate) {
      flood_due = due_by_now - config.flood_rate;   // more than a second behind: do not try to catch up
    }
  }

#ifdef TX_HAS_BLE
  if (config.ble && (int32_t)(now - next_ble_at) >= 0) {
    next_ble_at = now + BLE_ROTATE_MILLIS;
    updateFlight(now);
    sendBleMessage();
  }
#endif
  delay(config.flood ? 1 : 2);
}
