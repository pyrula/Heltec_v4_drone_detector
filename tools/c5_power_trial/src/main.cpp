// Power trial for the ESP32-C5: listening modes switched by commands on the serial port.
//
//   wifi off|24|5|both   WiFi listening (management frames), hopping over the band(s)
//   ble off|<ms>         Bluetooth passive scan, listening <ms> out of every 100 ms (1..100)
//   cpu 80|160|240       processor clock
//   stat                 one line with the counters now
//   park <ch> [s]        stay on one channel (default 30 s) and count every access point's
//                        beacons against the number it must have sent: how well it is heard
//   scan                 the chip's own search for networks on both bands, with signal levels
//   quiet on|off         the line every 10 s off or on
//
// After a reset nothing is switched on: that is the base line of the board.

#include <Arduino.h>
#include <BLEDevice.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <host/ble_gap.h>
#include <host/ble_hs.h>

namespace {

const uint32_t DWELL_MIN_MILLIS = 90;      // as in the Heltec's scanner: 90..149 ms a channel
const uint32_t DWELL_SPREAD_MILLIS = 60;
const uint32_t REPORT_MILLIS = 10000;

// 2.4 GHz as the Heltec hops (channel 6 every third step); 5 GHz: every 20 MHz channel of
// the three sub-bands.
const uint8_t HOPS_24[] = { 6, 1, 2, 6, 3, 4, 6, 5, 7, 6, 8, 9, 6, 10, 11, 6, 12, 13 };
const uint8_t HOPS_5[] = { 36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124, 128,
                           132, 136, 140, 149, 153, 157, 161, 165 };
const size_t COUNT_24 = sizeof(HOPS_24);
const size_t COUNT_5 = sizeof(HOPS_5);

enum WifiMode : uint8_t { WIFI_LISTEN_OFF, WIFI_LISTEN_24, WIFI_LISTEN_5, WIFI_LISTEN_BOTH, WIFI_LISTEN_PARKED };

// One access point heard while parked on a channel.
struct Station {
  uint8_t address[6];
  uint16_t interval;      // of its beacons, in units of 1.024 ms
  uint32_t beacons;
  int32_t rssi_sum;
  int8_t rssi_min;
  int8_t rssi_max;
};
const size_t MAX_STATIONS = 32;
Station stations[MAX_STATIONS];
volatile size_t station_count = 0;
volatile uint32_t stations_missed = 0;   // beacons of access points the table had no room for
volatile uint32_t parked_other_frames = 0;
uint32_t park_started_at = 0;
uint32_t park_ends_at = 0;
uint8_t park_channel = 0;

WifiMode wifi_mode = WIFI_LISTEN_OFF;
size_t hop_index = 0;
uint8_t channel_now = 0;
uint32_t next_hop_at = 0;
uint32_t refused_hops = 0;
uint8_t last_refused_channel = 0;

volatile uint32_t frames_24 = 0;
volatile uint32_t frames_5 = 0;
volatile uint32_t adverts = 0;

uint32_t ble_window_millis = 0;   // 0: off
bool ble_started_once = false;
bool quiet = false;
uint32_t next_report_at = 0;
uint32_t reported_frames = 0;
uint32_t reported_adverts = 0;
uint32_t reported_at = 0;

char line[48];
size_t line_len = 0;

void noteBeacon(const wifi_promiscuous_pkt_t* packet) {
  const uint8_t* frame = packet->payload;
  const uint8_t* address = frame + 16;   // the access point's own address
  int8_t rssi = (int8_t)packet->rx_ctrl.rssi;
  size_t count = station_count;
  for (size_t i = 0; i < count; i++) {
    Station& station = stations[i];
    if (memcmp(station.address, address, 6) == 0) {
      station.beacons++;
      station.rssi_sum += rssi;
      if (rssi < station.rssi_min) station.rssi_min = rssi;
      if (rssi > station.rssi_max) station.rssi_max = rssi;
      return;
    }
  }
  if (count >= MAX_STATIONS) {
    stations_missed = stations_missed + 1;
    return;
  }
  Station& station = stations[count];
  memcpy(station.address, address, 6);
  station.interval = (uint16_t)(frame[32] | (frame[33] << 8));
  station.beacons = 1;
  station.rssi_sum = rssi;
  station.rssi_min = rssi;
  station.rssi_max = rssi;
  station_count = count + 1;
}

void onWifiFrame(void* buffer, wifi_promiscuous_pkt_type_t) {
  const wifi_promiscuous_pkt_t* packet = (const wifi_promiscuous_pkt_t*)buffer;
  if (wifi_mode == WIFI_LISTEN_PARKED) {
    if (packet->rx_ctrl.sig_len >= 38 && packet->payload[0] == 0x80) {
      noteBeacon(packet);
    } else {
      parked_other_frames = parked_other_frames + 1;
    }
    return;
  }
  if (packet->rx_ctrl.channel > 14) {
    frames_5 = frames_5 + 1;
  } else {
    frames_24 = frames_24 + 1;
  }
}

// The scan is asked of the Bluetooth stack itself and its reports are only counted. Arduino's
// BLEScan keeps every advertiser and adds each repeat to its stored payload: on this chip the
// heap was gone after seven minutes (seen in the first run of this trial).
int onBleEvent(struct ble_gap_event* event, void*) {
  if (event->type == BLE_GAP_EVENT_DISC) {
    adverts = adverts + 1;
  }
  return 0;
}

uint8_t channelAt(size_t index) {
  switch (wifi_mode) {
    case WIFI_LISTEN_24:
      return HOPS_24[index % COUNT_24];
    case WIFI_LISTEN_5:
      return HOPS_5[index % COUNT_5];
    default:   // both bands in turns
      return (index % 2 == 0) ? HOPS_24[(index / 2) % COUNT_24] : HOPS_5[(index / 2) % COUNT_5];
  }
}

void hop() {
  uint8_t channel = channelAt(hop_index++);
  if (esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE) == ESP_OK) {
    channel_now = channel;
  } else {
    refused_hops++;
    last_refused_channel = channel;
  }
  next_hop_at = millis() + DWELL_MIN_MILLIS + esp_random() % DWELL_SPREAD_MILLIS;
}

const char* wifiName() {
  switch (wifi_mode) {
    case WIFI_LISTEN_24: return "24";
    case WIFI_LISTEN_5: return "5";
    case WIFI_LISTEN_BOTH: return "both";
    case WIFI_LISTEN_PARKED: return "parked";
    default: return "off";
  }
}

bool setWifi(WifiMode wanted) {
  if (wifi_mode != WIFI_LISTEN_OFF) {
    esp_wifi_set_promiscuous(false);
    esp_wifi_set_promiscuous_rx_cb(NULL);
  }
  wifi_mode = WIFI_LISTEN_OFF;
  if (wanted == WIFI_LISTEN_OFF) {
    WiFi.mode(WIFI_OFF);   // the driver stops: the radio is no longer kept awake for WiFi
    return true;
  }
  if (!WiFi.mode(WIFI_STA)) {
    Serial.println("ERR: WiFi driver did not start");
    return false;
  }
  WiFi.disconnect();
  esp_err_t band = esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO);
  esp_err_t country = esp_wifi_set_country_code("PL", true);
  wifi_promiscuous_filter_t filter;
  filter.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT;
  esp_wifi_set_promiscuous_filter(&filter);
  esp_wifi_set_promiscuous_rx_cb(&onWifiFrame);
  esp_err_t listen = esp_wifi_set_promiscuous(true);
  if (listen != ESP_OK) {
    Serial.printf("ERR: listen mode refused (%d)\n", (int)listen);
    WiFi.mode(WIFI_OFF);
    return false;
  }
  if (band != ESP_OK || country != ESP_OK) {
    Serial.printf("note: band mode %d, country %d\n", (int)band, (int)country);
  }
  if (wanted == WIFI_LISTEN_PARKED) {
    esp_err_t tuned = esp_wifi_set_channel(park_channel, WIFI_SECOND_CHAN_NONE);
    if (tuned != ESP_OK) {
      Serial.printf("ERR: channel %u refused (%d)\n", (unsigned)park_channel, (int)tuned);
      esp_wifi_set_promiscuous(false);
      WiFi.mode(WIFI_OFF);
      return false;
    }
    channel_now = park_channel;
    station_count = 0;
    stations_missed = 0;
    parked_other_frames = 0;
    wifi_mode = wanted;
    return true;
  }
  wifi_mode = wanted;
  hop_index = 0;
  refused_hops = 0;
  hop();
  return true;
}

// What was heard while parked: for each access point the beacons received against the
// beacons it sent in that time. Addresses are shown by their last two bytes only.
void reportPark() {
  float seconds = (millis() - park_started_at) / 1000.0f;
  uint8_t channel = park_channel;
  size_t count = station_count;
  uint32_t others = parked_other_frames;
  setWifi(WIFI_LISTEN_OFF);
  Serial.printf("PARK ch %u, %.1f s: %u access points, %lu other management frames, %lu beacons beyond the table\n",
                (unsigned)channel, seconds, (unsigned)count, (unsigned long)others, (unsigned long)stations_missed);
  for (size_t i = 0; i < count; i++) {
    const Station& station = stations[i];
    float sent = station.interval > 0 ? seconds * 1000.0f / (station.interval * 1.024f) : 0;
    Serial.printf("PARK   ..%02x:%02x interval %u, beacons %lu of about %.0f (%.0f %%), rssi %ld dBm (%d..%d)\n",
                  station.address[4], station.address[5], (unsigned)station.interval, (unsigned long)station.beacons,
                  sent, sent > 0 ? station.beacons * 100.0f / sent : 0.0f, (long)(station.rssi_sum / (int32_t)station.beacons),
                  (int)station.rssi_min, (int)station.rssi_max);
  }
  Serial.println("PARK end");
}

// The chip's own passive search: every channel of both bands, 300 ms each.
void scanNetworks() {
  setWifi(WIFI_LISTEN_OFF);
  if (!WiFi.mode(WIFI_STA)) {
    Serial.println("ERR: WiFi driver did not start");
    return;
  }
  esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO);
  esp_wifi_set_country_code("PL", true);
  int16_t found = WiFi.scanNetworks(false, true, true, 300);
  Serial.printf("SCAN %d networks\n", (int)found);
  for (int16_t i = 0; i < found; i++) {
    const uint8_t* address = WiFi.BSSID(i);
    Serial.printf("SCAN   ..%02x:%02x ch %ld rssi %ld dBm\n", address[4], address[5], (long)WiFi.channel(i),
                  (long)WiFi.RSSI(i));
  }
  Serial.println("SCAN end");
  WiFi.scanDelete();
  WiFi.mode(WIFI_OFF);
}

bool setBle(uint32_t window_millis) {
  if (ble_started_once && ble_gap_disc_active()) {
    ble_gap_disc_cancel();
  }
  ble_window_millis = 0;
  if (window_millis == 0) {
    return true;
  }
  if (!ble_started_once) {
    BLEDevice::init("");
    ble_started_once = true;
    for (int i = 0; i < 100 && !ble_hs_synced(); i++) {
      delay(20);
    }
  }
  uint8_t own_address_type = 0;
  ble_hs_id_infer_auto(0, &own_address_type);
  struct ble_gap_disc_params params;
  memset(&params, 0, sizeof(params));
  params.itvl = 160;                                             // 100 ms, in units of 0.625 ms
  params.window = (uint16_t)(window_millis * 1000 / 625);
  params.passive = 1;                                            // no scan requests are sent
  params.filter_duplicates = 0;                                  // Remote ID repeats from one address
  int result = ble_gap_disc(own_address_type, BLE_HS_FOREVER, &params, &onBleEvent, NULL);
  if (result != 0) {
    Serial.printf("ERR: Bluetooth scan did not start (%d)\n", result);
    return false;
  }
  ble_window_millis = window_millis;
  return true;
}

void report() {
  uint32_t now = millis();
  uint32_t frames = frames_24 + frames_5;
  uint32_t seen_adverts = adverts;
  float seconds = (now - reported_at) / 1000.0f;
  if (seconds < 0.001f) {
    seconds = 0.001f;
  }
  Serial.printf("t=%lu s | wifi %s ch %u, frames 2.4: %lu, 5: %lu (%.0f/s), refused hops %lu (last ch %u) | "
                "ble %lu ms, adverts %lu (%.0f/s) | cpu %lu MHz, heap %lu k\n",
                (unsigned long)(now / 1000), wifiName(), (unsigned)channel_now, (unsigned long)frames_24,
                (unsigned long)frames_5, (frames - reported_frames) / seconds, (unsigned long)refused_hops,
                (unsigned)last_refused_channel, (unsigned long)ble_window_millis, (unsigned long)seen_adverts,
                (seen_adverts - reported_adverts) / seconds, (unsigned long)getCpuFrequencyMhz(),
                (unsigned long)(ESP.getFreeHeap() / 1024));
  reported_frames = frames;
  reported_adverts = seen_adverts;
  reported_at = now;
}

void execute(char* text) {
  char* argument = strchr(text, ' ');
  if (argument) {
    *argument++ = 0;
  } else {
    argument = text + strlen(text);
  }

  if (strcmp(text, "wifi") == 0) {
    WifiMode wanted;
    if (strcmp(argument, "off") == 0) {
      wanted = WIFI_LISTEN_OFF;
    } else if (strcmp(argument, "24") == 0) {
      wanted = WIFI_LISTEN_24;
    } else if (strcmp(argument, "5") == 0) {
      wanted = WIFI_LISTEN_5;
    } else if (strcmp(argument, "both") == 0) {
      wanted = WIFI_LISTEN_BOTH;
    } else {
      Serial.println("ERR: wifi off|24|5|both");
      return;
    }
    if (setWifi(wanted)) {
      Serial.printf("OK wifi %s\n", wifiName());
    }
  } else if (strcmp(text, "ble") == 0) {
    long window = strcmp(argument, "off") == 0 ? 0 : atol(argument);
    if (window < 0 || window > 100 || (window == 0 && strcmp(argument, "off") != 0)) {
      Serial.println("ERR: ble off|1..100");
      return;
    }
    if (setBle((uint32_t)window)) {
      Serial.printf("OK ble %ld\n", window);
    }
  } else if (strcmp(text, "cpu") == 0) {
    long wanted = atol(argument);
    if (wanted != 80 && wanted != 160 && wanted != 240) {
      Serial.println("ERR: cpu 80|160|240");
      return;
    }
    bool done = setCpuFrequencyMhz((uint32_t)wanted);
    Serial.printf("%s cpu %lu\n", done ? "OK" : "ERR:", (unsigned long)getCpuFrequencyMhz());
  } else if (strcmp(text, "quiet") == 0) {
    quiet = strcmp(argument, "on") == 0;
    Serial.printf("OK quiet %s\n", quiet ? "on" : "off");
  } else if (strcmp(text, "stat") == 0) {
    report();
  } else if (strcmp(text, "park") == 0) {
    long channel = atol(argument);
    const char* rest = strchr(argument, ' ');
    long seconds = rest ? atol(rest + 1) : 30;
    if (channel < 1 || channel > 177 || seconds < 1 || seconds > 600) {
      Serial.println("ERR: park <channel> [1..600 s]");
      return;
    }
    park_channel = (uint8_t)channel;
    if (setWifi(WIFI_LISTEN_PARKED)) {
      park_started_at = millis();
      park_ends_at = park_started_at + (uint32_t)seconds * 1000;
      Serial.printf("OK park %ld for %ld s\n", channel, seconds);
    }
  } else if (strcmp(text, "scan") == 0) {
    scanNetworks();
  } else {
    Serial.println("ERR: wifi off|24|5|both, ble off|<ms>, cpu 80|160|240, stat, park <ch> [s], scan, quiet on|off");
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.printf("\nC5 power trial, cpu %lu MHz, heap %lu k, psram %lu k. Nothing is switched on.\n",
                (unsigned long)getCpuFrequencyMhz(), (unsigned long)(ESP.getFreeHeap() / 1024),
                (unsigned long)(ESP.getPsramSize() / 1024));
  next_report_at = millis() + REPORT_MILLIS;
}

void loop() {
  while (Serial.available()) {
    int c = Serial.read();
    if (c == '\r' || c == '\n') {
      if (line_len > 0) {
        line[line_len] = 0;
        line_len = 0;
        execute(line);
      }
    } else if (line_len < sizeof(line) - 1) {
      line[line_len++] = (char)c;
    }
  }

  uint32_t now = millis();
  if (wifi_mode == WIFI_LISTEN_PARKED) {
    if ((int32_t)(now - park_ends_at) >= 0) {
      reportPark();
    }
  } else if (wifi_mode != WIFI_LISTEN_OFF && (int32_t)(now - next_hop_at) >= 0) {
    hop();
  }
  if (!quiet && (int32_t)(now - next_report_at) >= 0) {
    next_report_at = now + REPORT_MILLIS;
    report();
  }
  delay(2);
}
