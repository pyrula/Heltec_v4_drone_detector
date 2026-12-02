#pragma once

#include "../cmd_channel/CommandChannel.h"
#include "ScanBackend.h"

// The "det" commands of the command channel: WiFi/Bluetooth detection.
//
//   det                     state and counters
//   det on | off            start / stop listening (not kept across a reboot)
//   det autostart on | off  whether detection starts by itself after a reboot (stored)
//   det wifi on | off       use the WiFi radio (stored)
//   det ble on | off        use the Bluetooth radio (stored)
//   det ch                  WiFi frames seen per channel
//
// This class has no hardware dependencies; the radio is behind det::ScanBackend.

namespace det {

const uint32_t AUTOSTART_DELAY_MILLIS = 8000;   // lets the rest of the firmware start first
const uint32_t RATE_WINDOW_MILLIS = 5000;

class DetectorModule : public cmdch::Module {
public:
  DetectorModule(ScanBackend& backend, SettingsStore& store);

  void begin();   // loads the settings; call once at boot

  const char* name() const override { return "detector"; }
  void help(cmdch::Reply& reply) override;
  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override;
  void loop(cmdch::CommandChannel& channel, uint32_t now_millis) override;

  bool isRunning() const { return _running; }
  const Settings& settings() const { return _settings; }

private:
  bool start();
  void stop();
  void describeStart(char* dest, size_t dest_size) const;
  void showStatus(cmdch::Reply& reply);
  void showChannels(cmdch::Reply& reply);
  void setRadio(bool is_wifi, bool enable, cmdch::Reply& reply);
  const char* saveNote();

  ScanBackend& _backend;
  SettingsStore& _store;
  Settings _settings;

  bool _running;
  bool _wifi_active;
  bool _ble_active;
  uint32_t _now;          // time of the last loop() pass
  uint32_t _started_at;

  bool _first_loop_done;
  bool _autostart_pending;
  uint32_t _autostart_at;

  uint32_t _rate_sample_at;
  ScanCounters _rate_previous;
  uint32_t _wifi_rate;    // frames per second in the last window
  uint32_t _ble_rate;
};

// "45s", "12m 05s", "3h 07m", "2d 04h"
void formatDuration(uint32_t seconds, char* dest, size_t dest_size);

}  // namespace det
