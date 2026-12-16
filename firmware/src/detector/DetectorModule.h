#pragma once

#include "../cmd_channel/AlertBudget.h"
#include "../cmd_channel/CommandChannel.h"
#include "RemoteId.h"
#include "ScanBackend.h"
#include "StatsStore.h"
#include "Tracker.h"

// The "det" commands of the command channel: WiFi/Bluetooth detection.
//
//   det                     state and counters
//   det on | off            start / stop listening (not kept across a reboot)
//   det list [n]            drones heard now; with a number, everything known about one
//   det log [all | clear]   past detections, newest first; kept in flash, so they survive a restart
//   det stats [reset]       the counters since they were last reset (kept in flash); reset them
//   det autostart on | off  whether detection starts by itself after a reboot (stored)
//   det update <s> | off    how often a drone that stays in range is reported again (stored)
//   det wifi on | off       use the WiFi radio (stored)
//   det ble on | off        use the Bluetooth radio (stored)
//   det possible on | off   report "possible drones": WiFi networks with a drone's name or maker (stored)
//   det ignore [n | clear]  the networks not reported; add possible drone n of 'det list'; forget all (stored)
//   det ch                  WiFi frames seen per channel
//   det selftest            runs sample Remote ID frames through decoder, tracker and alert text
//
// Alerts are sent by the module itself: when a drone appears, while it stays (at the
// update interval) and when it has gone.
//
// This class has no hardware dependencies; the radio is behind det::ScanBackend.

namespace det {

const uint32_t AUTOSTART_DELAY_MILLIS = 8000;   // lets the rest of the firmware start first
const uint32_t RESUME_DELAY_MILLIS = 500;       // from taking the work over from another board to listening
const uint32_t RATE_WINDOW_MILLIS = 5000;
const int MAX_FRAMES_PER_PASS = 8;              // frames decoded in one main loop pass

const int ALERTS_PER_MINUTE = cmdch::ALERTS_PER_MINUTE;   // so a busy sky cannot flood the message queue
const uint32_t ALERT_WINDOW_MILLIS = cmdch::ALERT_WINDOW_MILLIS;
const int LOG_LINES_DEFAULT = 5;

// The log goes to flash when it has changed: a little after the change, so that events
// that come together make one write, and not more often than once in a while, because
// a write pauses the firmware for about a second.
const uint32_t LOG_SAVE_DELAY_MILLIS = 2000;
const uint32_t LOG_SAVE_INTERVAL_MILLIS = 30000;

// The counters kept across restarts (StatsStore), in the order they are stored.
enum DetectorTotal {
  TOTAL_SINCE = 0,      // when counting began, seconds since 1970; 0 = not known
  TOTAL_SECONDS,        // time spent detecting
  TOTAL_WIFI_FRAMES,
  TOTAL_WIFI_BEACONS,
  TOTAL_WIFI_5GHZ,      // of the WiFi frames, those from the 5 GHz band
  TOTAL_BLE_ADVERTS,
  TOTAL_RID_DECODED,
  TOTAL_RID_REJECTED,
  TOTAL_ALERTS,
  TOTAL_SINCE_ESTIMATED,   // 1: the start was found out afterwards, from the detecting time (it is at least that old)
  DETECTOR_TOTAL_COUNT,
};

class DetectorModule : public cmdch::Module {
public:
  DetectorModule(ScanBackend& backend, SettingsStore& store, Tracker& tracker, PositionSource& position,
                 TimeSource& clock);

  void begin();   // loads the settings and the saved log; call once at boot

  // Keeps the counters across restarts in 'store', written this often while detecting (and
  // when detection stops). Without it they count from the start of the board.
  void attachStats(StatsStore& store, uint32_t save_millis = STATS_SAVE_MILLIS) {
    _stats = &store;
    _stats_save_millis = save_millis;
  }

  // The work moves to the detector unit and back, see cmdch::Module.
  // pause() also writes the log at once: the other board reads it next.
  bool wantsToWork() const override { return _wanted; }
  void pause() override;
  void resume(bool work) override;
  bool isPaused() const { return _paused; }

  // Makes this module count its alerts against a limit it shares with other modules.
  void shareAlertBudget(cmdch::AlertBudget& shared) { _budget = &shared; }

  const char* name() const override { return "detector"; }
  void help(cmdch::Reply& reply) override;
  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override;
  void loop(cmdch::CommandChannel& channel, uint32_t now_millis) override;

  bool isRunning() const { return _running; }
  const Settings& settings() const { return _settings; }
  const IgnoreList& ignoreList() const { return _ignored; }
  uint32_t decodedFrames() const { return _rid_decoded; }
  uint32_t rejectedFrames() const { return _rid_rejected; }
  uint32_t alertsSent() const { return _alerts_sent; }
  uint32_t alertCount() const override { return _alerts_sent; }
  bool describeState(char* text, size_t size) const override;
  const Tracker& tracker() const { return _tracker; }
  // The counters since the last reset (see DetectorTotal), up to the latest loop() pass.
  uint32_t total(DetectorTotal which) const { return _totals[which]; }

private:
  bool start();
  void stop();
  void describeStart(char* dest, size_t dest_size) const;
  void showStatus(cmdch::Reply& reply);
  void showTotals(cmdch::Reply& reply);
  void describeCounting(char* dest, size_t dest_size);
  void statsCommand(const char* argument, cmdch::Reply& reply);
  void loadTotals();
  void countSince(uint32_t now_millis);   // new baselines: what was counted until now is in the totals
  void addToTotals();
  bool saveTotals();
  void saveTotalsWhenDue();
  void showChannels(cmdch::Reply& reply);
  void showList(const char* argument, cmdch::Reply& reply);
  void showLog(const char* argument, cmdch::Reply& reply);
  void selfTest(cmdch::Reply& reply);
  void setRadio(bool is_wifi, bool enable, cmdch::Reply& reply);
  void setUpdate(const char* value, cmdch::Reply& reply);
  void setPossible(bool enable, cmdch::Reply& reply);
  void ignoreCommand(const char* argument, cmdch::Reply& reply);
  bool isIgnored(const uint8_t* address) const;
  const char* saveNote();

  Track* feed(const Frame& frame, Tracker& tracker, uint32_t& decoded, uint32_t& rejected);
  Track* feedNetwork(const Frame& frame, Tracker& tracker, bool use_ignore_list);
  void driveAlerts(cmdch::CommandChannel& channel);
  bool allowAlert();
  void saveLogWhenDue();
  void saveLog(uint32_t revision);

  ScanBackend& _backend;
  SettingsStore& _store;
  Tracker& _tracker;
  PositionSource& _position;
  TimeSource& _clock;
  Settings _settings;
  IgnoreList _ignored;

  bool _running;
  bool _wifi_active;
  bool _ble_active;
  uint32_t _now;          // time of the latest loop() pass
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
  Frame _frame;              // work buffer for the frame being handled

  uint32_t _saved_log_revision;   // what is in flash
  bool _log_change_pending;
  uint32_t _log_changed_at;
  bool _log_saved_before;
  uint32_t _log_saved_at;
  bool _log_save_failed;
  uint8_t _log_blob[LOG_BLOB_MAX_SIZE];   // work buffer for reading and writing the log

  uint32_t _alerts_sent;

  // the counters kept across restarts
  StatsStore* _stats;
  uint32_t _stats_save_millis;
  uint32_t _totals[DETECTOR_TOTAL_COUNT];
  CountingStart _since;
  bool _totals_changed;      // since they were last written
  uint32_t _totals_saved_at;
  bool _totals_save_failed;
  ScanCounters _counted;     // the radio's counters as of the last addToTotals()
  uint32_t _counted_at;
  uint32_t _counted_millis;  // detecting time not yet a whole second in the totals
  uint32_t _rid_decoded_counted;
  uint32_t _rid_rejected_counted;

  cmdch::AlertBudget _own_budget;   // used unless a shared one is set
  cmdch::AlertBudget* _budget;

  bool _wanted;            // listening, or to start by itself: what the user last asked for
  bool _paused;            // another board does the work
  bool _resumed;           // the pending start is not the one after a reboot
  uint32_t _start_delay;   // from the first loop() pass to the start that is pending
};

}  // namespace det
