#if defined(ESP32) && defined(WITH_DETECTOR)

#include "Esp32Scanner.h"

#include <BLEDevice.h>
#include <WiFi.h>

// Time spent on one WiFi channel. A little over the usual 102.4 ms beacon interval,
// so every access point (and every Remote ID beacon) on the channel is heard once.
#define WIFI_DWELL_MILLIS 110

// Channel 6 comes round every fourth step: Remote ID over WiFi NAN is always there,
// and most Remote ID beacons are too.
static const uint8_t HOP_SEQUENCE[] = { 6, 1, 2, 3, 6, 4, 5, 7, 6, 8, 9, 10, 6, 11, 12, 13 };
#define HOP_SEQUENCE_LEN (sizeof(HOP_SEQUENCE) / sizeof(HOP_SEQUENCE[0]))

// Bluetooth scan timing, in units of 0.625 ms: listen 50 ms out of every 100 ms.
// The rest is left for the connection to the phone and for WiFi.
#define BLE_SCAN_INTERVAL 160
#define BLE_SCAN_WINDOW   80

#define WIFI_SUBTYPE_BEACON 8

Esp32Scanner* Esp32Scanner::_instance = NULL;

Esp32Scanner::Esp32Scanner()
    : _wifi_running(false), _wifi_error(""), _hop_index(0), _last_hop(0), _ble_wanted(false),
      _wifi_frames(0), _wifi_beacons(0), _ble_adverts(0) {
  _ble_error[0] = 0;
  for (int i = 0; i < det::WIFI_CHANNEL_COUNT; i++) {
    _wifi_per_channel[i] = 0;
  }
  _instance = this;
}

/* ------------------------------------ WiFi ------------------------------------ */

void Esp32Scanner::onWifiFrame(void* buffer, wifi_promiscuous_pkt_type_t type) {
  Esp32Scanner* self = _instance;
  if (self == NULL || type != WIFI_PKT_MGMT) {
    return;
  }
  const wifi_promiscuous_pkt_t* packet = (const wifi_promiscuous_pkt_t*)buffer;

  self->_wifi_frames++;
  uint8_t subtype = (packet->payload[0] >> 4) & 0x0F;
  if (subtype == WIFI_SUBTYPE_BEACON) {
    self->_wifi_beacons++;
  }
  uint8_t channel = packet->rx_ctrl.channel;
  if (channel >= 1 && channel <= det::WIFI_CHANNEL_COUNT) {
    self->_wifi_per_channel[channel - 1]++;
  }
}

bool Esp32Scanner::startWifi() {
  if (_wifi_running) {
    return true;
  }
  if (WiFi.getMode() != WIFI_MODE_NULL) {
    // the companion's own WiFi link to the app owns the radio and its channel
    _wifi_error = "WiFi is used for the app connection";
    return false;
  }
  if (!WiFi.mode(WIFI_STA)) {   // starts the radio; without begin() it never connects or probes
    _wifi_error = "WiFi radio did not start";
    return false;
  }

  wifi_country_t country;
  memset(&country, 0, sizeof(country));
  memcpy(country.cc, "01", 2);   // world-safe domain, only to make channels 12 and 13 receivable
  country.schan = 1;
  country.nchan = det::WIFI_CHANNEL_COUNT;
  country.policy = WIFI_COUNTRY_POLICY_MANUAL;
  esp_wifi_set_country(&country);

  wifi_promiscuous_filter_t filter;
  filter.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT;
  esp_wifi_set_promiscuous_filter(&filter);
  esp_wifi_set_promiscuous_rx_cb(&Esp32Scanner::onWifiFrame);

  if (esp_wifi_set_promiscuous(true) != ESP_OK) {
    WiFi.mode(WIFI_OFF);
    _wifi_error = "WiFi listen mode refused";
    return false;
  }

  _hop_index = 0;
  _last_hop = millis();
  esp_wifi_set_channel(HOP_SEQUENCE[_hop_index], WIFI_SECOND_CHAN_NONE);

  _wifi_error = "";
  _wifi_running = true;
  return true;
}

void Esp32Scanner::stopWifi() {
  if (!_wifi_running) {
    return;
  }
  _wifi_running = false;
  esp_wifi_set_promiscuous(false);
  esp_wifi_set_promiscuous_rx_cb(NULL);
  WiFi.mode(WIFI_OFF);   // radio off, memory released
}

void Esp32Scanner::loop(uint32_t now_millis) {
  if (_wifi_running && now_millis - _last_hop >= WIFI_DWELL_MILLIS) {
    _last_hop = now_millis;
    _hop_index = (_hop_index + 1) % HOP_SEQUENCE_LEN;
    esp_wifi_set_channel(HOP_SEQUENCE[_hop_index], WIFI_SECOND_CHAN_NONE);
  }
}

/* ---------------------------------- Bluetooth ---------------------------------- */

void Esp32Scanner::setBleError(const char* what, int code) {
  snprintf(_ble_error, sizeof(_ble_error), "%s, code %d", what, code);
}

void Esp32Scanner::onGapEvent(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t* param) {
  Esp32Scanner* self = _instance;
  if (self == NULL) {
    return;
  }

  switch (event) {
    case ESP_GAP_BLE_SCAN_RESULT_EVT:
      if (param->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_RES_EVT) {
        self->_ble_adverts++;
      } else if (param->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_CMPL_EVT && self->_ble_wanted) {
        esp_ble_gap_start_scanning(0);   // the scan ended by itself: keep listening
      }
      break;

    case ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT:
      if (!self->_ble_wanted) {
        break;
      }
      if (param->scan_param_cmpl.status == ESP_BT_STATUS_SUCCESS) {
        esp_ble_gap_start_scanning(0);   // 0 = until stopped
      } else {
        self->setBleError("scan setup failed", param->scan_param_cmpl.status);
      }
      break;

    case ESP_GAP_BLE_SCAN_START_COMPLETE_EVT:
      if (param->scan_start_cmpl.status != ESP_BT_STATUS_SUCCESS) {
        self->setBleError("scan start failed", param->scan_start_cmpl.status);
      }
      break;

    default:
      break;   // everything else belongs to the companion's own Bluetooth link
  }
}

bool Esp32Scanner::startBle() {
  if (_ble_wanted) {
    return true;
  }
  if (!BLEDevice::getInitialized()) {
    BLEDevice::init("");   // builds without the Bluetooth app link: bring the stack up for listening
  }
  BLEDevice::setCustomGapHandler(&Esp32Scanner::onGapEvent);

  esp_ble_scan_params_t params;
  memset(&params, 0, sizeof(params));
  params.scan_type = BLE_SCAN_TYPE_PASSIVE;   // passive: no scan requests are sent
  params.own_addr_type = BLE_ADDR_TYPE_PUBLIC;
  params.scan_filter_policy = BLE_SCAN_FILTER_ALLOW_ALL;
  params.scan_interval = BLE_SCAN_INTERVAL;
  params.scan_window = BLE_SCAN_WINDOW;
  params.scan_duplicate = BLE_SCAN_DUPLICATE_DISABLE;   // Remote ID repeats from one address

  _ble_error[0] = 0;
  _ble_wanted = true;
  esp_err_t result = esp_ble_gap_set_scan_params(&params);   // scanning starts in onGapEvent()
  if (result != ESP_OK) {
    _ble_wanted = false;
    setBleError("scan setup refused", result);
    return false;
  }
  return true;
}

void Esp32Scanner::stopBle() {
  if (!_ble_wanted) {
    return;
  }
  _ble_wanted = false;
  esp_ble_gap_stop_scanning();
}

/* ----------------------------------- counters ----------------------------------- */

void Esp32Scanner::readCounters(det::ScanCounters& dest) const {
  dest.wifi_frames = _wifi_frames;
  dest.wifi_beacons = _wifi_beacons;
  dest.ble_adverts = _ble_adverts;
  for (int i = 0; i < det::WIFI_CHANNEL_COUNT; i++) {
    dest.wifi_per_channel[i] = _wifi_per_channel[i];
  }
}

#endif   // ESP32 && WITH_DETECTOR
