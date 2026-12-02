#if defined(ESP32) && defined(WITH_DETECTOR)

#include "Esp32Scanner.h"

#include <BLEDevice.h>
#include <WiFi.h>
#include <esp_event.h>
#include <esp_heap_caps.h>

#include "DronePatterns.h"
#include "RemoteId.h"

// Time spent on one WiFi channel: 90..149 ms, chosen at random for every hop.
// A fixed time would give the hopping a fixed rhythm, and a drone that transmits in
// a similar rhythm (once a second, say) could stay out of step with our visits to
// its channel for a long time. Measured before this change: always about 10 s.
#define WIFI_DWELL_MIN_MILLIS    90
#define WIFI_DWELL_SPREAD_MILLIS 60

// Channel 6 gets every third step. Remote ID over WiFi NAN is always there, and the
// standard lets a drone send its beacons there just once a second; on any other
// channel it has to send five a second, so a shorter share is enough to catch one.
static const uint8_t HOP_SEQUENCE[] = { 6, 1, 2, 6, 3, 4, 6, 5, 7, 6, 8, 9, 6, 10, 11, 6, 12, 13 };
#define HOP_SEQUENCE_LEN (sizeof(HOP_SEQUENCE) / sizeof(HOP_SEQUENCE[0]))

// Bluetooth scan timing, in units of 0.625 ms: listen 20 ms out of every 100 ms.
// One radio serves WiFi and Bluetooth in turns. Bluetooth Remote ID repeats several
// times a second on three channels and is caught quickly even with a small share;
// WiFi needs the time, because it has 13 channels to visit.
#define BLE_SCAN_INTERVAL 160
#define BLE_SCAN_WINDOW   32

// Receive buffers of the WiFi driver. The static ones (1.6 kB each, internal heap) take
// frames straight from the radio; the count is the one Arduino uses.
#define WIFI_STATIC_RX_BUFFERS  4
#define WIFI_DYNAMIC_RX_BUFFERS 32

#define WIFI_SUBTYPE_BEACON 8

// A network that looks like a drone's sends about ten beacons a second. One frame a
// second is enough to track it and leaves the queue to Remote ID.
#define NETWORK_FRAME_INTERVAL_MILLIS 1000
#define WIFI_FCS_LEN        4

// Frames waiting for the main loop. A drone sends a handful of Remote ID frames per
// second and the main loop empties the queue on every pass.
#define FRAME_QUEUE_SIZE 8

Esp32Scanner* Esp32Scanner::_instance = NULL;

Esp32Scanner::Esp32Scanner()
    : _wifi_running(false), _wifi_error(""), _hop_index(0), _last_hop(0), _dwell(WIFI_DWELL_MIN_MILLIS),
      _ble_wanted(false),
      _wifi_frames(0), _wifi_beacons(0), _ble_adverts(0), _dropped_frames(0), _queue(NULL), _queue_head(0),
      _queue_count(0) {
  portMUX_INITIALIZE(&_queue_lock);
  memset(_recent_networks, 0, sizeof(_recent_networks));
  _ble_error[0] = 0;
  for (int i = 0; i < det::WIFI_CHANNEL_COUNT; i++) {
    _wifi_per_channel[i] = 0;
  }
  _instance = this;
}

/* --------------------------------- frame queue --------------------------------- */

bool Esp32Scanner::allocateQueue() {
  if (_queue != NULL) {
    return true;
  }
  size_t size = FRAME_QUEUE_SIZE * sizeof(det::Frame);
  // external RAM when the board has it: the internal heap is the scarce one
  _queue = (det::Frame*)heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (_queue == NULL) {
    _queue = (det::Frame*)malloc(size);
  }
  return _queue != NULL;
}

// Called from the WiFi and Bluetooth tasks.
void Esp32Scanner::enqueue(uint8_t transport, int8_t rssi, uint8_t channel, const uint8_t* address,
                           const uint8_t* data, size_t len) {
  if (_queue == NULL || len > det::MAX_FRAME_LEN) {
    _dropped_frames++;
    return;
  }
  portENTER_CRITICAL(&_queue_lock);
  if (_queue_count >= FRAME_QUEUE_SIZE) {
    _dropped_frames++;
  } else {
    det::Frame& slot = _queue[(_queue_head + _queue_count) % FRAME_QUEUE_SIZE];
    slot.transport = transport;
    slot.rssi = rssi;
    slot.channel = channel;
    memcpy(slot.address, address, sizeof(slot.address));
    slot.len = (uint16_t)len;
    memcpy(slot.data, data, len);
    _queue_count++;
  }
  portEXIT_CRITICAL(&_queue_lock);
}

bool Esp32Scanner::pollFrame(det::Frame& dest) {
  if (_queue == NULL || _queue_count == 0) {
    return false;
  }
  portENTER_CRITICAL(&_queue_lock);
  bool available = _queue_count > 0;
  if (available) {
    const det::Frame& slot = _queue[_queue_head];
    memcpy(&dest, &slot, offsetof(det::Frame, data) + slot.len);   // only the used part
    _queue_head = (_queue_head + 1) % FRAME_QUEUE_SIZE;
    _queue_count--;
  }
  portEXIT_CRITICAL(&_queue_lock);
  return available;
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

  size_t len = packet->rx_ctrl.sig_len;   // includes the 4-byte checksum
  if (len <= WIFI_FCS_LEN) {
    return;
  }
  len -= WIFI_FCS_LEN;
  if (rid::isWifiRemoteId(packet->payload, len)) {
    self->enqueue(det::TRANSPORT_WIFI, (int8_t)packet->rx_ctrl.rssi, channel,
                  rid::wifiSourceAddress(packet->payload, len), packet->payload, len);
  } else if (det::isPossibleDroneFrame(packet->payload, len, channel)) {
    const uint8_t* source = rid::wifiSourceAddress(packet->payload, len);
    if (self->networkFrameDue(source, millis())) {
      // the network name is at the start of the frame: a long frame may be cut
      size_t kept = len <= det::MAX_FRAME_LEN ? len : det::MAX_FRAME_LEN;
      self->enqueue(det::TRANSPORT_WIFI, (int8_t)packet->rx_ctrl.rssi, channel, source, packet->payload, kept);
    }
  }
}

// Lets one frame per network through per interval. Called from the WiFi task only.
bool Esp32Scanner::networkFrameDue(const uint8_t* address, uint32_t now_millis) {
  RecentNetwork* slot = &_recent_networks[0];
  for (int i = 0; i < RECENT_NETWORKS; i++) {
    RecentNetwork& entry = _recent_networks[i];
    if (entry.used && memcmp(entry.address, address, 6) == 0) {
      if (now_millis - entry.passed_at < NETWORK_FRAME_INTERVAL_MILLIS) {
        return false;
      }
      entry.passed_at = now_millis;
      return true;
    }
    // remember where a new network can go: a free entry, else the one unused the longest
    if (slot->used && (!entry.used || now_millis - entry.passed_at > now_millis - slot->passed_at)) {
      slot = &entry;
    }
  }
  slot->used = true;
  memcpy(slot->address, address, 6);
  slot->passed_at = now_millis;
  return true;
}

// Starts the WiFi driver for listening only. Arduino's WiFi.mode() would also start the
// IP stack, two network interfaces and its own event task: several kB of the internal
// heap for things a receiver never uses. With no interface at all (WIFI_MODE_NULL) the
// driver cannot connect, answer or probe; it can only be put into listen mode.
bool Esp32Scanner::openWifiDriver() {
  esp_err_t loop = esp_event_loop_create_default();   // the driver reports its state there
  if (loop != ESP_OK && loop != ESP_ERR_INVALID_STATE) {   // INVALID_STATE: already exists
    return false;
  }

  wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
  config.static_rx_buf_num = WIFI_STATIC_RX_BUFFERS;
  config.dynamic_rx_buf_num = WIFI_DYNAMIC_RX_BUFFERS;
  config.static_tx_buf_num = 0;    // nothing is ever sent: transmit buffers on demand only
  config.dynamic_tx_buf_num = 32;
  config.tx_buf_type = 1;
  config.cache_tx_buf_num = 4;
  config.ampdu_rx_enable = 0;      // aggregation is for data links
  config.ampdu_tx_enable = 0;
  config.nvs_enable = 0;           // nothing to remember between starts
  if (esp_wifi_init(&config) != ESP_OK) {
    return false;
  }
  if (esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK || esp_wifi_set_mode(WIFI_MODE_NULL) != ESP_OK ||
      esp_wifi_start() != ESP_OK) {
    esp_wifi_deinit();
    return false;
  }
  return true;
}

void Esp32Scanner::closeWifiDriver() {
  esp_wifi_stop();
  esp_wifi_deinit();
}

bool Esp32Scanner::startWifi() {
  if (_wifi_running) {
    return true;
  }
  if (!allocateQueue()) {
    _wifi_error = "out of memory";
    return false;
  }
  if (WiFi.getMode() != WIFI_MODE_NULL) {
    // the companion's own WiFi link to the app owns the radio and its channel
    _wifi_error = "WiFi is used for the app connection";
    return false;
  }
  if (!openWifiDriver()) {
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
    closeWifiDriver();
    _wifi_error = "WiFi listen mode refused";
    return false;
  }

  _hop_index = esp_random() % HOP_SEQUENCE_LEN;   // no fixed starting point either
  _last_hop = millis();
  _dwell = WIFI_DWELL_MIN_MILLIS;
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
  closeWifiDriver();   // radio off, memory released
}

void Esp32Scanner::loop(uint32_t now_millis) {
  if (_wifi_running && now_millis - _last_hop >= _dwell) {
    _last_hop = now_millis;
    _dwell = WIFI_DWELL_MIN_MILLIS + esp_random() % WIFI_DWELL_SPREAD_MILLIS;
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
        size_t len = param->scan_rst.adv_data_len;
        if (rid::isBleRemoteId(param->scan_rst.ble_adv, len)) {
          self->enqueue(det::TRANSPORT_BLE, (int8_t)param->scan_rst.rssi, 0, param->scan_rst.bda,
                        param->scan_rst.ble_adv, len);
        }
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
  if (!allocateQueue()) {
    setBleError("out of memory", 0);
    return false;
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
  dest.dropped_frames = _dropped_frames;
  for (int i = 0; i < det::WIFI_CHANNEL_COUNT; i++) {
    dest.wifi_per_channel[i] = _wifi_per_channel[i];
  }
}

#endif   // ESP32 && WITH_DETECTOR
