#if defined(ESP32) && defined(WITH_DETECTOR)

#include "Esp32Scanner.h"

#ifdef SCANNER_BLE_BLUEDROID
  #include <BLEDevice.h>

  #include "../cmd_channel/BluetoothSleepSetup.h"
#endif
#ifdef SCANNER_BLE_NIMBLE
  #include <host/ble_hs.h>
  #include <host/util/util.h>
  #include <nimble/nimble_port.h>
  #include <nimble/nimble_port_freertos.h>
  #if __has_include(<esp32-hal-bt-mem.h>)
    #include <esp32-hal-bt-mem.h>   // tells the Arduino core to keep the memory of the Bluetooth controller
  #endif
#endif
#include <WiFi.h>
#include <esp_event.h>
#include <esp_heap_caps.h>
#include <new>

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

#ifdef SCANNER_WIFI_5GHZ
// One radio for both bands has 37 channels to visit. Channel 6 keeps its share (every third
// step); channel 149, where Remote ID is sent in the 5 GHz band, gets every sixth; the other
// 35 channels of both bands share the rest, one band after the other in turns. A round of
// all of them takes 70 steps, about 8.4 s.
static const uint8_t OTHER_CHANNELS[] = { 1,  36,  2,   40,  3,   44,  4,   48,  5,   52,  7,   56,
                                          8,  60,  9,   64,  10,  100, 11,  104, 12,  108, 13,  112,
                                          116, 120, 124, 128, 132, 136, 140, 153, 157, 161, 165 };
#define OTHER_CHANNEL_COUNT (sizeof(OTHER_CHANNELS) / sizeof(OTHER_CHANNELS[0]))
#define REMOTE_ID_CHANNEL_24 6
#define REMOTE_ID_CHANNEL_5  149
#define HOP_ROUND_STEPS (2 * OTHER_CHANNEL_COUNT)   // every other step is one of the two above

// While another radio listens in the 2.4 GHz band (the Heltec's, see unit_link/LinkRadio.h)
// this one has the 24 channels of the 5 GHz band to itself. Channel 149 gets every third
// step; the other 23 share the rest: a round of them takes 35 steps, about 4.1 s, half of
// what it takes with both bands.
static const uint8_t OTHER_CHANNELS_5GHZ[] = { 36,  40,  44,  48,  52,  56,  60,  64,  100, 104, 108, 112,
                                               116, 120, 124, 128, 132, 136, 140, 153, 157, 161, 165 };
#define OTHER_CHANNEL_5GHZ_COUNT (sizeof(OTHER_CHANNELS_5GHZ) / sizeof(OTHER_CHANNELS_5GHZ[0]))
#define HOP_ROUND_STEPS_5GHZ (3 * OTHER_CHANNEL_5GHZ_COUNT)   // two of three steps are one of the 23
#endif

// Bluetooth scan timing, in units of 0.625 ms: listen 20 ms out of every 101.875 ms.
// One radio serves WiFi and Bluetooth in turns. Bluetooth Remote ID repeats several
// times a second on three channels and is caught quickly even with a small share;
// WiFi needs the time, because it has 13 channels to visit.
//
// Not 100 ms: while Bluetooth listens WiFi is deaf, and a WiFi transmitter with a period that
// is a multiple of the scan's (500 ms, 1 s - what a timer in a drone gives) would hit those
// 20 ms every time, or never. One in five such transmitters was not heard at all (measured:
// 4 of 24 starts without an alert within 25 s, none of 12 with Bluetooth off). With 163 units
// its frames walk through the scan's rhythm by several milliseconds each.
#define BLE_SCAN_INTERVAL 163
#define BLE_SCAN_WINDOW   32

// NimBLE only: a Bluetooth scan that is wanted and has not been running for this long is
// reported and asked for again.
#define BLE_SILENT_MILLIS 5000

// Receive buffers of the WiFi driver. The static ones (1.6 kB each, internal heap) take
// frames straight from the radio; the count is the one Arduino uses.
#define WIFI_STATIC_RX_BUFFERS  4
#define WIFI_DYNAMIC_RX_BUFFERS 32

#define WIFI_SUBTYPE_BEACON 8
#define WIFI_SUBTYPE_ANSWER 5   // "probe response": a network answering a device that searches

// A network that looks like a drone's sends about ten beacons a second. One frame a
// second is enough to track it and leaves the queue to Remote ID.
#define NETWORK_FRAME_INTERVAL_MILLIS 1000
#define WIFI_FCS_LEN        4

// Frames waiting for the main loop. Normally it empties the queue many times a second,
// but the firmware pauses it for up to about 5 s at a time while it rewrites its contact
// file (measured on 2026-12-02 with 186 contacts; more contacts take longer). One drone
// sends 10 to 15 frames a second over WiFi and Bluetooth together, so 256 frames cover
// two drones for more than 8 s. That is 105 kB: affordable in external RAM only. Without
// it the queue stays small and a pause loses frames, which the counters then show.
#define FRAME_QUEUE_SIZE_EXTERNAL 256
#define FRAME_QUEUE_SIZE_INTERNAL 8

// Networks the guard remembers having heard (16 bytes each). A block of flats has one to
// two hundred in reach; the rest is room for what a flood of fake ones brings.
#define NETWORK_TABLE_SIZE_EXTERNAL 1024
#define NETWORK_TABLE_SIZE_INTERNAL 128

// Transmitters a scan ("guard scan") can hold, 44 bytes each.
#define SCAN_TABLE_SIZE 48

Esp32Scanner* Esp32Scanner::_instance = NULL;

Esp32Scanner::Esp32Scanner()
    : _wifi_running(false), _wifi_error(""), _hop_index(0), _hops_refused(0), _hop_timer(NULL), _ble_wanted(false),
      _wifi_frames(0), _wifi_beacons(0), _wifi_frames_5ghz(0), _ble_adverts(0), _dropped_frames(0), _queue(NULL),
      _queue_capacity(0),
      _queue_enabled(false), _queue_head(0), _queue_count(0), _queue_peak(0), _guard(NULL), _guard_listening(false),
      _network_table(NULL), _network_capacity(0), _scan_table(NULL) {
#ifdef SCANNER_WIFI_5GHZ
  _only_5ghz = false;
  _hop_index_5ghz = 0;
#endif
#ifdef SCANNER_BLE_NIMBLE
  _ble_stack_started = false;
  _ble_silent_since = 0;
#endif
  portMUX_INITIALIZE(&_queue_lock);
  void* guard_memory = heap_caps_malloc(sizeof(GuardCounting), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (guard_memory == NULL) {
    guard_memory = malloc(sizeof(GuardCounting));
  }
  if (guard_memory != NULL) {
    _guard = new (guard_memory) GuardCounting();   // lives as long as the firmware runs
  }
  memset(_recent_networks, 0, sizeof(_recent_networks));
  memset(_ble_error, 0, sizeof(_ble_error));
  memset(_ble_error_shown, 0, sizeof(_ble_error_shown));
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
  // external RAM when the board has it: the internal heap is the scarce one
  _queue_capacity = FRAME_QUEUE_SIZE_EXTERNAL;
  _queue = (det::Frame*)heap_caps_malloc(_queue_capacity * sizeof(det::Frame), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (_queue == NULL) {
    _queue_capacity = FRAME_QUEUE_SIZE_INTERNAL;
    _queue = (det::Frame*)malloc(_queue_capacity * sizeof(det::Frame));
  }
  if (_queue == NULL) {
    _queue_capacity = 0;
  }
  return _queue != NULL;
}

// Called from the WiFi and Bluetooth tasks.
void Esp32Scanner::enqueue(uint8_t transport, int8_t rssi, uint8_t channel, const uint8_t* address,
                           const uint8_t* data, size_t len) {
  portENTER_CRITICAL(&_queue_lock);
  if (!_queue_enabled) {
    // nobody fetches frames now (the radio listens for the WiFi guard only): not a loss
  } else if (_queue == NULL || len > det::MAX_FRAME_LEN || _queue_count >= _queue_capacity) {
    _dropped_frames++;   // counted under the lock: the WiFi and the Bluetooth task both come here
  } else {
    det::Frame& slot = _queue[(_queue_head + _queue_count) % _queue_capacity];
    slot.transport = transport;
    slot.rssi = rssi;
    slot.channel = channel;
    memcpy(slot.address, address, sizeof(slot.address));
    slot.len = (uint16_t)len;
    memcpy(slot.data, data, len);
    _queue_count++;
    if (_queue_count > _queue_peak) {
      _queue_peak = _queue_count;
    }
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
    _queue_head = (uint16_t)((_queue_head + 1) % _queue_capacity);
    _queue_count--;
  }
  portEXIT_CRITICAL(&_queue_lock);
  return available;
}

void Esp32Scanner::setFrameQueue(bool on) {
  portENTER_CRITICAL(&_queue_lock);
  _queue_enabled = on;
  if (on) {   // start empty: whatever is still in there is from an earlier time
    _queue_head = 0;
    _queue_count = 0;
  }
  portEXIT_CRITICAL(&_queue_lock);
}

void Esp32Scanner::setGuardListening(bool on) {
  if (_guard == NULL) {
    return;
  }
  if (on && !_guard_listening) {
    if (_network_table == NULL) {
      _network_capacity = NETWORK_TABLE_SIZE_EXTERNAL;
      _network_table = (guard::KnownNetwork*)heap_caps_malloc(_network_capacity * sizeof(guard::KnownNetwork),
                                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (_network_table == NULL) {
        _network_capacity = NETWORK_TABLE_SIZE_INTERNAL;
        _network_table = (guard::KnownNetwork*)malloc(_network_capacity * sizeof(guard::KnownNetwork));
      }
      if (_network_table == NULL) {
        _network_capacity = 0;
      }
    }
    // An empty table: what was around when the guard last listened says nothing about now.
    // Done outside the lock (it takes a moment in external RAM): the WiFi task does not
    // touch the table while the guard is not listening.
    if (_network_table != NULL) {
      memset(_network_table, 0, _network_capacity * sizeof(guard::KnownNetwork));
    }
    if (_scan_table == NULL) {
      _scan_table = (guard::ScanEntry*)heap_caps_malloc(SCAN_TABLE_SIZE * sizeof(guard::ScanEntry),
                                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (_scan_table == NULL) {
        _scan_table = (guard::ScanEntry*)malloc(SCAN_TABLE_SIZE * sizeof(guard::ScanEntry));
      }
    }
    portENTER_CRITICAL(&_queue_lock);
    _guard->networks.setTable(_network_table, _network_capacity);
    _guard->tools.clear();
    _guard->watch.setScanTable(_scan_table, _scan_table != NULL ? SCAN_TABLE_SIZE : 0);
    _guard->watch.clear();   // (the list of watched networks stays)
    portEXIT_CRITICAL(&_queue_lock);
  }
  _guard_listening = on;
}

bool Esp32Scanner::takeNetworks(guard::NetworkReport& dest, uint32_t now_millis) {
  if (_guard == NULL) {
    return false;
  }
  portENTER_CRITICAL(&_queue_lock);
  _guard->networks.take(dest, now_millis);
  portEXIT_CRITICAL(&_queue_lock);
  return _network_table != NULL;
}

bool Esp32Scanner::takeTools(guard::ToolReport& dest, uint32_t now_millis) {
  if (_guard == NULL) {
    return false;
  }
  portENTER_CRITICAL(&_queue_lock);
  _guard->tools.take(dest, now_millis);
  portEXIT_CRITICAL(&_queue_lock);
  return true;
}

void Esp32Scanner::setWatchList(const guard::WatchList& list) {
  if (_guard == NULL) {
    return;
  }
  portENTER_CRITICAL(&_queue_lock);
  _guard->watch.setWatchList(list);
  portEXIT_CRITICAL(&_queue_lock);
}

bool Esp32Scanner::startNetworkScan() {
  if (_guard == NULL) {
    return false;
  }
  portENTER_CRITICAL(&_queue_lock);
  _guard->watch.startScan();
  portEXIT_CRITICAL(&_queue_lock);
  return _scan_table != NULL;
}

void Esp32Scanner::finishNetworkScan(guard::ScanList& dest) {
  if (_guard == NULL) {
    dest.count = 0;
    return;
  }
  portENTER_CRITICAL(&_queue_lock);
  _guard->watch.finishScan(dest);
  portEXIT_CRITICAL(&_queue_lock);
}

bool Esp32Scanner::takeWatch(guard::WatchReport& dest) {
  if (_guard == NULL) {
    return false;
  }
  portENTER_CRITICAL(&_queue_lock);
  _guard->watch.take(dest);
  portEXIT_CRITICAL(&_queue_lock);
  return true;
}

void Esp32Scanner::newNetworkCrowd(bool was_a_flood) {
  if (_guard == NULL) {
    return;
  }
  portENTER_CRITICAL(&_queue_lock);
  _guard->networks.newCrowd(was_a_flood);
  portEXIT_CRITICAL(&_queue_lock);
}

bool Esp32Scanner::takeDisconnects(guard::DisconnectReport& dest) {
  if (_guard == NULL) {
    return false;
  }
  portENTER_CRITICAL(&_queue_lock);
  _guard->disconnects.take(dest);
  portEXIT_CRITICAL(&_queue_lock);
  return true;
}

bool Esp32Scanner::findNetworkName(const uint8_t* address, guard::NetworkName& dest) {
  if (_guard == NULL) {
    return false;
  }
  portENTER_CRITICAL(&_queue_lock);
  bool found = _guard->names.find(address, dest);
  portEXIT_CRITICAL(&_queue_lock);
  return found;
}

/* ------------------------------------ WiFi ------------------------------------ */

void Esp32Scanner::onWifiFrame(void* buffer, wifi_promiscuous_pkt_type_t type) {
  Esp32Scanner* self = _instance;
  if (self == NULL || type != WIFI_PKT_MGMT) {
    return;
  }
  const wifi_promiscuous_pkt_t* packet = (const wifi_promiscuous_pkt_t*)buffer;

  size_t len = packet->rx_ctrl.sig_len;   // includes the 4-byte checksum
  if (len <= WIFI_FCS_LEN) {
    return;   // nothing in it: do not even look at its first byte
  }
  len -= WIFI_FCS_LEN;

  self->_wifi_frames++;
  uint8_t subtype = (packet->payload[0] >> 4) & 0x0F;
  if (subtype == WIFI_SUBTYPE_BEACON) {
    self->_wifi_beacons++;
  }
  uint8_t channel = packet->rx_ctrl.channel;
  if (channel >= 1 && channel <= det::WIFI_CHANNEL_COUNT) {
    self->_wifi_per_channel[channel - 1]++;
  } else if (channel > 14) {
    self->_wifi_frames_5ghz++;
  }

  if (self->_guard_listening) {
    guard::Disconnect disconnect;
    if (guard::readDisconnect(packet->payload, len, disconnect)) {
      portENTER_CRITICAL(&self->_queue_lock);
      self->_guard->disconnects.add(disconnect, (int8_t)packet->rx_ctrl.rssi, channel);
      portEXIT_CRITICAL(&self->_queue_lock);
      self->_hold.suspect(millis());   // a flood, if it is one, shows itself when the radio stays here
      return;   // counted; such a frame carries nothing else of interest
    }
    guard::Beacon beacon;
    if ((subtype == WIFI_SUBTYPE_BEACON || subtype == WIFI_SUBTYPE_ANSWER) &&
        guard::readBeacon(packet->payload, len, beacon)) {
      guard::Announcement announcement;   // the same frame, for the traces of attack tools
      guard::readAnnouncement(packet->payload, len, beacon, announcement);
      guard::Sighting sighting;           // ... and for the watched networks
      memcpy(sighting.network, beacon.network, 6);
      memcpy(sighting.name, beacon.name, sizeof(sighting.name));
      sighting.security = guard::readSecurity(packet->payload, len);
      sighting.clock = beacon.clock;
      sighting.received_micros = (uint32_t)packet->rx_ctrl.timestamp;
      uint32_t now = millis();
      portENTER_CRITICAL(&self->_queue_lock);
      // rx_ctrl.timestamp: the radio's own microsecond count at the arrival of the frame
      self->_guard->networks.add(beacon, (int8_t)packet->rx_ctrl.rssi, channel, now,
                                 (uint32_t)packet->rx_ctrl.timestamp);
      self->_guard->tools.add(announcement, (int8_t)packet->rx_ctrl.rssi, channel, now);
      self->_guard->watch.add(sighting, (int8_t)packet->rx_ctrl.rssi, channel, now);
      self->_guard->names.note(beacon, channel);
      portEXIT_CRITICAL(&self->_queue_lock);
      // no return: such a frame can also carry Remote ID or be a drone's own network
    }
  }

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

// Every channel this radio can receive on is allowed. For a driver that was just opened.
void Esp32Scanner::allowAllChannels() {
#ifdef SCANNER_WIFI_5GHZ
  esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO);   // both bands: the channel alone says which
#endif
  wifi_country_t country;
  memset(&country, 0, sizeof(country));
  memcpy(country.cc, "01", 2);   // world-safe domain, only to make channels 12 and 13 receivable
  country.schan = 1;
  country.nchan = det::WIFI_CHANNEL_COUNT;
  country.policy = WIFI_COUNTRY_POLICY_MANUAL;
#ifdef SCANNER_WIFI_5GHZ
  // ... and every 20 MHz channel from 36 to 165 (one bit each, channel 36 is bit 1). Left at
  // zero the driver allows the few channels of its world-safe domain only and refuses to tune
  // to the others: four hops out of ten, seen on 2026-12-10.
  country.wifi_5g_channel_mask = 0x03FFFFFE;
#endif
  esp_wifi_set_country(&country);
}

// The self-test of a board at its start: does each radio come up? Nothing is listened to;
// whether anything can be heard depends on the surroundings and is not a fault of the board.
void Esp32Scanner::checkRadios(RadioCheck& found, uint32_t ble_wait_millis) {
  uint32_t started = millis();
  found.wifi_24 = false;
  found.wifi_5 = false;
  found.ble = false;

  if (_wifi_running) {
    found.wifi_24 = true;   // it listens: nothing to try
    found.wifi_5 = true;
  } else if (openWifiDriver()) {
    allowAllChannels();
    if (esp_wifi_set_promiscuous(true) == ESP_OK) {
      found.wifi_24 = esp_wifi_set_channel(6, WIFI_SECOND_CHAN_NONE) == ESP_OK;
#ifdef SCANNER_WIFI_5GHZ
      found.wifi_5 = esp_wifi_set_channel(REMOTE_ID_CHANNEL_5, WIFI_SECOND_CHAN_NONE) == ESP_OK &&
                     esp_wifi_set_channel(36, WIFI_SECOND_CHAN_NONE) == ESP_OK;
#else
      found.wifi_5 = true;   // this chip has no such band
#endif
      esp_wifi_set_promiscuous(false);
    }
    closeWifiDriver();
  }

#ifdef SCANNER_BLE_NIMBLE
  if (bringBleStackUp()) {
    uint32_t waiting_since = millis();
    while (!ble_hs_synced() && millis() - waiting_since < ble_wait_millis) {
      delay(5);
    }
    found.ble = ble_hs_synced() && ble_hs_util_ensure_addr(0) == 0;
  }
#else
  (void)ble_wait_millis;
  found.ble = true;   // not tried with this stack: it is the companion's own link to the phone
#endif
  found.millis = (uint16_t)(millis() - started);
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

  allowAllChannels();

  wifi_promiscuous_filter_t filter;
  filter.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT;
  esp_wifi_set_promiscuous_filter(&filter);
  esp_wifi_set_promiscuous_rx_cb(&Esp32Scanner::onWifiFrame);

  if (esp_wifi_set_promiscuous(true) != ESP_OK) {
    closeWifiDriver();
    _wifi_error = "WiFi listen mode refused";
    return false;
  }

  if (_hop_timer == NULL) {
    esp_timer_create_args_t timer_args;
    memset(&timer_args, 0, sizeof(timer_args));
    timer_args.callback = &Esp32Scanner::onHopTimer;
    timer_args.arg = this;
    timer_args.dispatch_method = ESP_TIMER_TASK;
    timer_args.name = "det_hop";
    if (esp_timer_create(&timer_args, &_hop_timer) != ESP_OK) {
      _hop_timer = NULL;
      esp_wifi_set_promiscuous(false);
      esp_wifi_set_promiscuous_rx_cb(NULL);
      closeWifiDriver();
      _wifi_error = "no timer for channel hopping";
      return false;
    }
  }

#ifdef SCANNER_WIFI_5GHZ
  _hop_index = (uint16_t)(esp_random() % HOP_ROUND_STEPS);   // no fixed starting point either
#else
  _hop_index = (uint16_t)(esp_random() % HOP_SEQUENCE_LEN);   // no fixed starting point either
#endif
  tune(nextChannel());
  _hold.clear();

  _wifi_error = "";
  _wifi_running = true;
  armHopTimer();
  return true;
}

// The channel of the next step.
uint8_t Esp32Scanner::nextChannel() {
#ifdef SCANNER_WIFI_5GHZ
  if (_only_5ghz) {
    // 149, two of the others, 149, two of the others ...
    _hop_index_5ghz = (uint16_t)((_hop_index_5ghz + 1) % HOP_ROUND_STEPS_5GHZ);
    uint16_t in_three = _hop_index_5ghz % 3;
    if (in_three == 0) {
      return REMOTE_ID_CHANNEL_5;
    }
    return OTHER_CHANNELS_5GHZ[(_hop_index_5ghz / 3 * 2 + in_three - 1) % OTHER_CHANNEL_5GHZ_COUNT];
  }
  _hop_index = (uint16_t)((_hop_index + 1) % HOP_ROUND_STEPS);
  if (_hop_index % 2 == 1) {
    return OTHER_CHANNELS[_hop_index / 2];
  }
  // the even steps: 6, 149, 6, 6, 149, 6 ... - two out of three for channel 6
  return (_hop_index / 2) % 3 == 1 ? REMOTE_ID_CHANNEL_5 : REMOTE_ID_CHANNEL_24;
#else
  _hop_index = (uint16_t)((_hop_index + 1) % HOP_SEQUENCE_LEN);
  return HOP_SEQUENCE[_hop_index];
#endif
}

void Esp32Scanner::tune(uint8_t channel) {
  if (esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE) != ESP_OK) {
    _hops_refused = _hops_refused + 1;   // the radio stays where it was until the next step
  }
}

// The next channel change, after a stay of random length on the current one.
void Esp32Scanner::armHopTimer() {
  uint32_t dwell_millis = WIFI_DWELL_MIN_MILLIS + esp_random() % WIFI_DWELL_SPREAD_MILLIS;
  esp_timer_start_once(_hop_timer, (uint64_t)dwell_millis * 1000);
}

// Runs in the timer task, so the hopping goes on while the main loop is paused.
void Esp32Scanner::onHopTimer(void* self_pointer) {
  Esp32Scanner* self = (Esp32Scanner*)self_pointer;
  if (!self->_wifi_running) {
    return;   // stopped in the meantime
  }
  uint32_t stay_millis = self->_hold.left(millis());
  if (stay_millis > 0) {
    esp_timer_start_once(self->_hop_timer, (uint64_t)stay_millis * 1000);   // a disconnect frame: stay
    return;
  }
  self->tune(self->nextChannel());
  self->armHopTimer();
}

void Esp32Scanner::stopWifi() {
  if (!_wifi_running) {
    return;
  }
  _wifi_running = false;   // the hop timer sees this and does nothing more
  esp_timer_stop(_hop_timer);
  esp_wifi_set_promiscuous(false);
  esp_wifi_set_promiscuous_rx_cb(NULL);
  closeWifiDriver();   // radio off, memory released
}

void Esp32Scanner::loop(uint32_t now_millis) {
#ifdef SCANNER_BLE_NIMBLE
  // Receiving does not depend on this. It is a look from outside: a scan that is wanted but
  // has not been running for a while is said so and asked for again.
  if (!_ble_wanted || !_ble_stack_started || ble_gap_disc_active()) {
    _ble_silent_since = 0;
  } else if (_ble_silent_since == 0) {
    _ble_silent_since = now_millis | 1;
  } else if (now_millis - _ble_silent_since >= BLE_SILENT_MILLIS) {
    _ble_silent_since = now_millis | 1;
    if (ble_hs_synced()) {
      beginBleScan();
    } else {
      setBleError("stack not ready", 0);
    }
  }
#else
  (void)now_millis;   // nothing here needs the main loop: see the note in the header
#endif
}

/* ---------------------------------- Bluetooth ---------------------------------- */

// The text is put together first and swapped in under the lock, so the main loop never
// reads a half-written one. An empty 'what' clears it.
void Esp32Scanner::setBleError(const char* what, int code) {
  char text[BLE_ERROR_SIZE];
  if (what[0] == 0) {
    text[0] = 0;
  } else {
    snprintf(text, sizeof(text), "%s, code %d", what, code);
  }
  portENTER_CRITICAL(&_queue_lock);
  memcpy(_ble_error, text, sizeof(_ble_error));
  portEXIT_CRITICAL(&_queue_lock);
}

const char* Esp32Scanner::bleError() const {
  portENTER_CRITICAL(&_queue_lock);
  memcpy(_ble_error_shown, _ble_error, sizeof(_ble_error_shown));
  portEXIT_CRITICAL(&_queue_lock);
  _ble_error_shown[sizeof(_ble_error_shown) - 1] = 0;
  return _ble_error_shown;
}

#ifdef SCANNER_BLE_BLUEDROID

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
        if (len > sizeof(param->scan_rst.ble_adv)) {
          len = sizeof(param->scan_rst.ble_adv);   // a length beyond the driver's own buffer
        }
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
    bluetoothStackStarts();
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

  setBleError("", 0);
  _ble_wanted = true;
  bluetoothScanning(true);   // the radio stays awake for the listening, as it always did
  esp_err_t result = esp_ble_gap_set_scan_params(&params);   // scanning starts in onGapEvent()
  if (result != ESP_OK) {
    _ble_wanted = false;
    bluetoothScanning(false);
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
  bluetoothScanning(false);
}

#elif defined(SCANNER_BLE_NIMBLE)

// The scan is asked of the stack itself (ble_gap_disc) and every report is looked at right
// in the stack's task. Arduino's BLEScan is not used: it keeps every advertiser it hears and
// adds each repeat to a stored copy, which uses up the heap within minutes.
//
// The stack is brought up at the first start and then stays up; it tells in a task of its
// own when it is ready, and the scan begins there. Nothing here waits for it.

void Esp32Scanner::bleHostTask(void* unused) {
  (void)unused;
  nimble_port_run();   // returns only when the stack is stopped, which this program never does
  nimble_port_freertos_deinit();
}

// Called from the stack's task: the stack is ready (again).
void Esp32Scanner::onBleReady() {
  Esp32Scanner* self = _instance;
  if (self != NULL && self->_ble_wanted) {
    self->beginBleScan();
  }
}

// Called from the stack's task: the controller was restarted. onBleReady() follows when it is back.
void Esp32Scanner::onBleRestart(int reason) {
  Esp32Scanner* self = _instance;
  if (self != NULL) {
    self->setBleError("stack restarted", reason);
  }
}

// Called from the stack's task and from the main loop; the stack takes its own lock.
void Esp32Scanner::beginBleScan() {
  uint8_t own_address_type = BLE_OWN_ADDR_PUBLIC;   // asked for by the call, never sent: the scan is passive
  int result = ble_hs_util_ensure_addr(0);
  if (result == 0) {
    result = ble_hs_id_infer_auto(0, &own_address_type);
  }
  if (result != 0) {
    setBleError("no address", result);
    return;
  }

  struct ble_gap_disc_params params;
  memset(&params, 0, sizeof(params));
  params.itvl = BLE_SCAN_INTERVAL;
  params.window = BLE_SCAN_WINDOW;
  params.passive = 1;             // passive: no scan requests are sent
  params.filter_duplicates = 0;   // Remote ID repeats from one address

  result = ble_gap_disc(own_address_type, BLE_HS_FOREVER, &params, &Esp32Scanner::onBleEvent, NULL);
  if (result == 0 || result == BLE_HS_EALREADY) {
    setBleError("", 0);
  } else {
    setBleError("scan start failed", result);
  }
}

int Esp32Scanner::onBleEvent(struct ble_gap_event* event, void* unused) {
  (void)unused;
  Esp32Scanner* self = _instance;
  if (self == NULL) {
    return 0;
  }

  switch (event->type) {
    case BLE_GAP_EVENT_DISC: {
      self->_ble_adverts++;
      const struct ble_gap_disc_desc& heard = event->disc;
      if (rid::isBleRemoteId(heard.data, heard.length_data)) {
        uint8_t address[6];
        for (int i = 0; i < 6; i++) {
          address[i] = heard.addr.val[5 - i];   // this stack keeps addresses last byte first
        }
        self->enqueue(det::TRANSPORT_BLE, heard.rssi, 0, address, heard.data, heard.length_data);
      }
      break;
    }

    case BLE_GAP_EVENT_DISC_COMPLETE:
      if (self->_ble_wanted) {
        self->beginBleScan();   // the scan ended by itself: keep listening
      }
      break;

    default:
      break;
  }
  return 0;
}

bool Esp32Scanner::startBle() {
  if (_ble_wanted) {
    return true;
  }
  if (!allocateQueue()) {
    setBleError("out of memory", 0);
    return false;
  }
  setBleError("", 0);

  _ble_wanted = true;   // before the stack's task runs: it starts the scan when the stack is ready
  if (!bringBleStackUp()) {
    _ble_wanted = false;
    return false;
  }
  if (ble_hs_synced()) {
    beginBleScan();   // otherwise onBleReady() does it
  }
  return true;
}

// The controller and the stack's host, started once. False: they did not start (the error
// text says so).
bool Esp32Scanner::bringBleStackUp() {
  if (_ble_stack_started) {
    return true;
  }
  esp_err_t result = nimble_port_init();
  if (result != ESP_OK) {
    setBleError("stack start failed", result);
    return false;
  }
  ble_hs_cfg.sync_cb = &Esp32Scanner::onBleReady;
  ble_hs_cfg.reset_cb = &Esp32Scanner::onBleRestart;
  _ble_stack_started = true;
  nimble_port_freertos_init(&Esp32Scanner::bleHostTask);
  return true;
}

void Esp32Scanner::stopBle() {
  if (!_ble_wanted) {
    return;
  }
  _ble_wanted = false;
  if (ble_gap_disc_active()) {
    ble_gap_disc_cancel();
  }
}

#else   // a build without a Bluetooth stack

bool Esp32Scanner::startBle() {
  setBleError("no Bluetooth in this build", 0);
  return false;
}

void Esp32Scanner::stopBle() {
}

#endif

/* ----------------------------------- counters ----------------------------------- */

void Esp32Scanner::readCounters(det::ScanCounters& dest) const {
  dest.wifi_frames = _wifi_frames;
  dest.wifi_beacons = _wifi_beacons;
  dest.ble_adverts = _ble_adverts;
  dest.dropped_frames = _dropped_frames;
#ifdef SCANNER_WIFI_5GHZ
  dest.wifi_5ghz = true;
#endif
  dest.wifi_frames_5ghz = _wifi_frames_5ghz;
  dest.queue_capacity = _queue_capacity;
  dest.queue_peak = _queue_peak;
  dest.channel_holds = _hold.holds();
  for (int i = 0; i < det::WIFI_CHANNEL_COUNT; i++) {
    dest.wifi_per_channel[i] = _wifi_per_channel[i];
  }
}

#endif   // ESP32 && WITH_DETECTOR
