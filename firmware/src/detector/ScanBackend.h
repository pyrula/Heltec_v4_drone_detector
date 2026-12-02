#pragma once

#include <stddef.h>
#include <stdint.h>

// Interfaces between the detector logic and the hardware, so the logic can be tested on a PC.

namespace det {

const int WIFI_CHANNEL_COUNT = 13;   // 2.4 GHz channels 1..13

struct ScanCounters {
  uint32_t wifi_frames = 0;    // WiFi management frames received
  uint32_t wifi_beacons = 0;   // ... of which beacons
  uint32_t ble_adverts = 0;    // Bluetooth advertisements received
  uint32_t wifi_per_channel[WIFI_CHANNEL_COUNT] = { 0 };   // frames by channel, index 0 = channel 1
};

// The radio side: listens only, never transmits.
class ScanBackend {
public:
  virtual ~ScanBackend() { }

  // Start/stop return quickly. When a start fails, the matching error text says why.
  virtual bool startWifi() = 0;
  virtual void stopWifi() = 0;
  virtual bool startBle() = 0;
  virtual void stopBle() = 0;

  // "" when there is no problem. Bluetooth starts asynchronously, so its error can
  // appear after startBle() returned true.
  virtual const char* wifiError() const = 0;
  virtual const char* bleError() const = 0;

  virtual void loop(uint32_t now_millis) = 0;   // WiFi channel hopping
  virtual void readCounters(ScanCounters& dest) const = 0;
};

struct Settings {
  bool autostart = false;      // start detection by itself after a reboot
  bool wifi_enabled = true;
  bool ble_enabled = true;
};

const size_t SETTINGS_BLOB_SIZE = 8;

// Fixed-size, versioned record. Unknown or damaged data decodes to false and the
// defaults stay in 'dest'.
void encodeSettings(const Settings& src, uint8_t dest[SETTINGS_BLOB_SIZE]);
bool decodeSettings(const uint8_t* src, size_t len, Settings& dest);

class SettingsStore {
public:
  virtual ~SettingsStore() { }
  virtual bool load(Settings& dest) = 0;   // false: nothing stored, 'dest' untouched
  virtual bool save(const Settings& src) = 0;
};

}  // namespace det
