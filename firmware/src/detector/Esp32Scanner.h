#pragma once

#if defined(ESP32) && defined(WITH_DETECTOR)

#include <Arduino.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <sdkconfig.h>
#include <soc/soc_caps.h>

// The Bluetooth stack differs between the chips: Bluedroid on the ESP32-S3 (Heltec), NimBLE on
// the ESP32-C5 (detector unit).
#if defined(CONFIG_BT_BLUEDROID_ENABLED) && CONFIG_BT_BLUEDROID_ENABLED
  #define SCANNER_BLE_BLUEDROID 1
  #include <esp_gap_ble_api.h>
#elif defined(CONFIG_BT_NIMBLE_ENABLED) && CONFIG_BT_NIMBLE_ENABLED
  #define SCANNER_BLE_NIMBLE 1
  struct ble_gap_event;
#endif
// A chip with a radio for both WiFi bands (ESP32-C5) listens in both.
#if defined(SOC_WIFI_SUPPORT_5G) && SOC_WIFI_SUPPORT_5G
  #define SCANNER_WIFI_5GHZ 1
#endif

#include "ChannelHold.h"
#include "ScanBackend.h"

// Listens on the ESP32's radio: WiFi management frames on channels 1..13 of the 2.4 GHz band
// (on a chip with a radio for it, also on the 20 MHz channels 36..165 of the 5 GHz band) and
// Bluetooth advertisements. Receive only: no WiFi frame and no Bluetooth scan request
// is ever sent.
//
// The WiFi and Bluetooth callbacks run in the radio tasks. They count, pick out the
// frames that carry Remote ID and put those into a queue; decoding is done by
// the main loop, which fetches them with pollFrame().
//
// For the WiFi guard the frames that disconnect devices are only counted, per network,
// right in the WiFi task: a flood of them must not fill the queue of drone frames. The first
// of them also makes the radio stay on its channel for two seconds (ChannelHold.h). In the
// same place every network announcing itself is looked up in a table, to notice networks
// that were not there before.
//
// The main loop of the firmware pauses for several seconds at a time (it rewrites its
// contact file there). Nothing here depends on it running: the WiFi channel is changed
// by a timer, and the queue is large enough to hold what arrives during such a pause.
class Esp32Scanner : public det::ScanBackend {
public:
  Esp32Scanner();

  bool startWifi() override;
  void stopWifi() override;
  bool startBle() override;
  void stopBle() override;
  const char* wifiError() const override { return _wifi_error; }
  const char* bleError() const override;
  void loop(uint32_t now_millis) override;
  void readCounters(det::ScanCounters& dest) const override;
  bool pollFrame(det::Frame& dest) override;
  void setFrameQueue(bool on) override;
  void setGuardListening(bool on) override;
  bool takeDisconnects(guard::DisconnectReport& dest) override;
  bool findNetworkName(const uint8_t* address, guard::NetworkName& dest) override;
  bool takeNetworks(guard::NetworkReport& dest, uint32_t now_millis) override;
  bool takeTools(guard::ToolReport& dest, uint32_t now_millis) override;
  void setWatchList(const guard::WatchList& list) override;
  bool startNetworkScan() override;
  void finishNetworkScan(guard::ScanList& dest) override;
  bool takeWatch(guard::WatchReport& dest) override;
  void newNetworkCrowd(bool was_a_flood) override;
#ifdef SCANNER_WIFI_5GHZ
  void leave24GhzToAnother(bool on) override { _only_5ghz = on; }
#endif

  // What a try of each radio found, for the self-test of a board at its start.
  struct RadioCheck {
    bool wifi_24;      // the WiFi driver starts, listens and tunes to a 2.4 GHz channel
    bool wifi_5;       // ... and to channels of the 5 GHz band (a chip without that band: true)
    bool ble;          // the Bluetooth stack comes up and has an address (not tried with Bluedroid: true)
    uint16_t millis;   // how long the try took
  };
  // Tries each radio once, without listening to anything, and leaves WiFi off as it found
  // it. The Bluetooth stack is waited for at most 'ble_wait_millis' and then stays up, as
  // after a first startBle(). Call it before anything listens.
  void checkRadios(RadioCheck& found, uint32_t ble_wait_millis);

  // Channel changes the driver refused since the start: a channel it does not allow.
  uint32_t hopsRefused() const { return _hops_refused; }

private:
  static void onWifiFrame(void* buffer, wifi_promiscuous_pkt_type_t type);
#ifdef SCANNER_BLE_BLUEDROID
  static void onGapEvent(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t* param);
#endif
#ifdef SCANNER_BLE_NIMBLE
  static int onBleEvent(struct ble_gap_event* event, void* unused);
  static void onBleReady();
  static void onBleRestart(int reason);
  static void bleHostTask(void* unused);
  void beginBleScan();
#endif
  uint8_t nextChannel();
  void tune(uint8_t channel);
  static void onHopTimer(void* self);
  void armHopTimer();
  void setBleError(const char* what, int code);
  bool openWifiDriver();
  void closeWifiDriver();
  void allowAllChannels();
#ifdef SCANNER_BLE_NIMBLE
  bool bringBleStackUp();
#endif
  bool networkFrameDue(const uint8_t* address, uint32_t now_millis);
  bool allocateQueue();
  void enqueue(uint8_t transport, int8_t rssi, uint8_t channel, const uint8_t* address, const uint8_t* data,
               size_t len);

  static Esp32Scanner* _instance;

  volatile bool _wifi_running;
  const char* _wifi_error;
  uint16_t _hop_index;            // used by the hop timer only, once it runs
#ifdef SCANNER_WIFI_5GHZ
  volatile bool _only_5ghz;       // another radio has the 2.4 GHz band: the hop timer stays in the other one
  uint16_t _hop_index_5ghz;       // used by the hop timer only
#endif
  volatile uint32_t _hops_refused;
  esp_timer_handle_t _hop_timer;
  det::ChannelHold _hold;         // staying on a channel after a disconnect frame

  volatile bool _ble_wanted;
#ifdef SCANNER_BLE_NIMBLE
  bool _ble_stack_started;        // the Bluetooth stack was brought up (once, and it stays up)
  uint32_t _ble_silent_since;     // main loop: since when the scan is wanted but not running, 0 = it runs
#endif
  static const size_t BLE_ERROR_SIZE = 48;
  char _ble_error[BLE_ERROR_SIZE];                 // written by the Bluetooth task, under the lock
  mutable char _ble_error_shown[BLE_ERROR_SIZE];   // the main loop's own copy, handed out by bleError()

  volatile uint32_t _wifi_frames;
  volatile uint32_t _wifi_beacons;
  volatile uint32_t _wifi_per_channel[det::WIFI_CHANNEL_COUNT];
  volatile uint32_t _wifi_frames_5ghz;
  volatile uint32_t _ble_adverts;
  volatile uint32_t _dropped_frames;

  // networks that look like a drone's, and when a frame of each was last passed on
  static const int RECENT_NETWORKS = 8;
  struct RecentNetwork {
    bool used;
    uint8_t address[6];
    uint32_t passed_at;
  };
  RecentNetwork _recent_networks[RECENT_NETWORKS];

  // ring buffer between the radio tasks (writers) and the main loop (reader)
  det::Frame* _queue;
  uint16_t _queue_capacity;
  volatile bool _queue_enabled;    // frames are collected: somebody fetches them
  volatile uint16_t _queue_head;   // next frame to read
  volatile uint16_t _queue_count;
  volatile uint16_t _queue_peak;
  mutable portMUX_TYPE _queue_lock;   // guards the queue, the lost-frame counter, the Bluetooth error text,
                                      // the disconnect counts and the table of networks

  // What the guard's part of the radio task keeps between the visits of the main loop:
  // several kilobytes, so in external RAM when the board has it (the internal heap is the
  // scarce one). The lock above, which guards it, stays in internal RAM with the scanner.
  struct GuardCounting {
    guard::DisconnectCollector disconnects;
    guard::NetworkCollector networks;
    guard::ToolCollector tools;
    guard::WatchCollector watch;
    guard::NetworkNames names;
  };
  GuardCounting* _guard;          // NULL: no memory for it, the guard cannot listen
  volatile bool _guard_listening;   // only ever true with _guard in place
  guard::ScanEntry* _scan_table;         // allocated when the guard first listens, then kept
  guard::KnownNetwork* _network_table;   // allocated when the guard first listens, then kept
  int _network_capacity;
};

#endif
