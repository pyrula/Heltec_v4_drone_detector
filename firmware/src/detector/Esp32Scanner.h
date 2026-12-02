#pragma once

#if defined(ESP32) && defined(WITH_DETECTOR)

#include <Arduino.h>
#include <esp_gap_ble_api.h>
#include <esp_wifi.h>

#include "ScanBackend.h"

// Listens on the ESP32's 2.4 GHz radio: WiFi management frames on channels 1..13 and
// Bluetooth advertisements. Receive only: no WiFi frame and no Bluetooth scan request
// is ever sent.
//
// The WiFi and Bluetooth callbacks run in the radio tasks. They only count; anything
// more goes through the main loop.
class Esp32Scanner : public det::ScanBackend {
public:
  Esp32Scanner();

  bool startWifi() override;
  void stopWifi() override;
  bool startBle() override;
  void stopBle() override;
  const char* wifiError() const override { return _wifi_error; }
  const char* bleError() const override { return _ble_error; }
  void loop(uint32_t now_millis) override;
  void readCounters(det::ScanCounters& dest) const override;

private:
  static void onWifiFrame(void* buffer, wifi_promiscuous_pkt_type_t type);
  static void onGapEvent(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t* param);
  void setBleError(const char* what, int code);

  static Esp32Scanner* _instance;

  bool _wifi_running;
  const char* _wifi_error;
  uint8_t _hop_index;
  uint32_t _last_hop;

  volatile bool _ble_wanted;
  char _ble_error[48];

  volatile uint32_t _wifi_frames;
  volatile uint32_t _wifi_beacons;
  volatile uint32_t _wifi_per_channel[det::WIFI_CHANNEL_COUNT];
  volatile uint32_t _ble_adverts;
};

#endif
