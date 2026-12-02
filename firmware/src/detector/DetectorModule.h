#pragma once

#include "../cmd_channel/CommandChannel.h"
#include "RemoteId.h"
#include "ScanBackend.h"

// The "det" commands of the command channel: WiFi/Bluetooth detection.
//
//   det                     state and counters
//   det on | off            start / stop listening (not kept across a reboot)
//   det autostart on | off  whether detection starts by itself after a reboot (stored)
//   det wifi on | off       use the WiFi radio (stored)
//   det ble on | off        use the Bluetooth radio (stored)
//   det ch                  WiFi frames seen per channel
//   det rid                 the Remote ID transmitter heard last
//   det selftest            runs sample Remote ID frames through the decoder, no radio needed
//
// This class has no hardware dependencies; the radio is behind det::ScanBackend.

namespace det {

const uint32_t AUTOSTART_DELAY_MILLIS = 8000;   // lets the rest of the firmware start first
const uint32_t RATE_WINDOW_MILLIS = 5000;
const int MAX_FRAMES_PER_PASS = 8;   // frames decoded in one main loop pass

// The Remote ID transmitter heard last. Bluetooth sends one message per advertisement,
// so the picture of one transmitter builds up over several frames.
struct LastSeen {
  bool valid;
  uint8_t transport;
  uint8_t channel;
  int8_t rssi;
  uint8_t address[6];
  uint32_t seen_at;        // millis of the latest frame

  bool has_id;
  rid::BasicId id;
  bool has_location;
  rid::Location location;
  bool has_system;
  rid::System system;
  bool has_operator_id;
  rid::OperatorId operator_id;
};

class DetectorModule : public cmdch::Module {
public:
  DetectorModule(ScanBackend& backend, SettingsStore& store);

  void begin();   // loads the settings; call once at boot

  const char* name() const override { return "detector"; }
  void help(cmdch::Reply& reply) override;
  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override;
  void loop(cmdch::CommandChannel& channel, uint32_t now_millis) override;

  bool isRunning() const { return _running; }
  uint32_t decodedFrames() const { return _rid_decoded; }
  uint32_t rejectedFrames() const { return _rid_rejected; }
  const LastSeen& lastSeen() const { return _last; }
  const Settings& settings() const { return _settings; }

private:
  bool start();
  void stop();
  void describeStart(char* dest, size_t dest_size) const;
  void showStatus(cmdch::Reply& reply);
  void showChannels(cmdch::Reply& reply);
  void showRemoteId(cmdch::Reply& reply);
  void selfTest(cmdch::Reply& reply);
  void handleFrame(const Frame& frame);
  void remember(const Frame& frame, const rid::Report& report);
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

  uint32_t _rid_decoded;     // Remote ID frames read successfully
  uint32_t _rid_rejected;    // frames that claimed to be Remote ID but were damaged
  LastSeen _last;
  Frame _frame;              // work buffer for the frame being handled
};

// "45s", "12m 05s", "3h 07m", "2d 04h"
void formatDuration(uint32_t seconds, char* dest, size_t dest_size);

// Degrees * 10^7 as text with 5 decimals (about 1 m), e.g. "52.22968" or "-70.64827"
void formatCoordinate(int32_t value_e7, char* dest, size_t dest_size);

}  // namespace det
