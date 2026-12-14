#ifdef WITH_CMD_CHANNEL

#include "SystemModule.h"

#include <Arduino.h>
#include <stdlib.h>
#include <string.h>

#include "BuildCheck.h"
#include "ModuleVersion.h"
#include "MyMesh.h"   // the_mesh, board, radio_driver, FIRMWARE_VERSION
#include "TwinFileHooks.h"
#ifdef WITH_DETECTOR_UNIT
  #include "../unit_link/UnitSetup.h"
#endif

#ifdef ESP32
  #include <Preferences.h>
  #include <esp_rom_sys.h>   // the chip's own, more detailed reset cause
  #include <freertos/FreeRTOS.h>
  #include <freertos/task.h>
#endif

#define TEST_ALERT_DEFAULT_SECS 10
#define TEST_ALERT_MAX_SECS     3600

// The alert about an unusual restart waits until the rest of the firmware has started.
#define RESTART_ALERT_DELAY_MILLIS 10000

// Why the module last restarted, in a few words; 'unusual' tells whether it is worth an alert.
static const char* restartReason(bool& unusual) {
  unusual = false;
#ifdef ESP32
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:
      return "power on";   // also the reset button and a firmware upload
    case ESP_RST_SW:
      return "restart command";
    case ESP_RST_DEEPSLEEP:
      return "wake from sleep";
    case ESP_RST_EXT:
      return "external reset";
    case ESP_RST_BROWNOUT:
      unusual = true;
      return "supply voltage dropped (brownout)";
    case ESP_RST_PANIC:
      unusual = true;
      return "firmware crash";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
      unusual = true;
      return "watchdog (firmware hung)";
    default: {
      // The framework does not name every cause. The chip's own code tells more: on the
      // ESP32-S3 a reset over USB (firmware upload, serial tool) is 21 or 22.
      int chip_code = (int)esp_rom_get_reset_reason(0);
      if (chip_code == 0x15 || chip_code == 0x16) {
        return "reset over USB";
      }
      static char text[32];
      snprintf(text, sizeof(text), "unknown (code %d/%d)", (int)esp_reset_reason(), chip_code);
      return text;
    }
  }
#else
  return "unknown";
#endif
}

// The note about the run lives in the chip's settings area (NVS), like the state of the
// stored files: a value there is replaced as a whole, also when the power goes in the middle.
#ifdef ESP32
static const char* const RUN_NAMESPACE = "nodecmd";
static const char* const RUN_KEY = "run";
#endif

// Reads the note the run before this one left, once, before this run writes its own.
void SystemModule::lookUpPreviousRun() {
  if (_previous_looked_up) {
    return;
  }
  _previous_looked_up = true;
#ifdef ESP32
  Preferences settings;
  if (!settings.begin(RUN_NAMESPACE, true)) {   // read only; fails while nothing was ever stored
    return;
  }
  uint8_t blob[cmdch::RUN_SUMMARY_BLOB_SIZE];
  if (settings.getBytesLength(RUN_KEY) == sizeof(blob) && settings.getBytes(RUN_KEY, blob, sizeof(blob)) == sizeof(blob)) {
    _previous_known = cmdch::decodeRunSummary(blob, sizeof(blob), _previous);
  }
  settings.end();
#endif
}

void SystemModule::noteThisRun(uint32_t alerts) {
#ifdef ESP32
  cmdch::RunSummary run;
  run.uptime_secs = _run_clock.uptimeSecs();
  run.heap_min = ESP.getMinFreeHeap();
  run.stack_min = (uint32_t)uxTaskGetStackHighWaterMark(NULL);
  run.alerts = alerts;
  uint8_t blob[cmdch::RUN_SUMMARY_BLOB_SIZE];
  cmdch::encodeRunSummary(run, blob);
  Preferences settings;
  if (settings.begin(RUN_NAMESPACE, false)) {
    settings.putBytes(RUN_KEY, blob, sizeof(blob));
    settings.end();
  }
#else
  (void)alerts;
#endif
}

void SystemModule::help(cmdch::Reply& reply) {
  reply.line("ping - check the channel");
  reply.line("status - battery, radio, counters");
  reply.line("testalert [secs] - test alert after a delay");
}

bool SystemModule::handleCommand(const char* command, const char* args, cmdch::Reply& reply) {
  if (strcmp(command, "ping") == 0) {
    reply.line("pong");
    return true;
  }

  if (strcmp(command, "status") == 0) {
    status(reply);
    return true;
  }

  if (strcmp(command, "testalert") == 0) {
    uint32_t delay_secs = TEST_ALERT_DEFAULT_SECS;
    if (*args) {
      char* end;
      unsigned long value = strtoul(args, &end, 10);
      if (end == args || *end != 0 || value < 1 || value > TEST_ALERT_MAX_SECS) {
        reply.printf("Usage: testalert [1-%d seconds]", TEST_ALERT_MAX_SECS);
        return true;
      }
      delay_secs = value;
    }
    _test_alert_armed = true;
    _test_alert_start = millis();
    _test_alert_delay_secs = delay_secs;
    reply.printf("Test alert in %u s", (unsigned)delay_secs);
    return true;
  }

  return false;
}

void SystemModule::loop(cmdch::CommandChannel& channel, uint32_t now_millis) {
  _channel = &channel;
  // unsigned subtraction stays correct when millis() wraps around
  if (_test_alert_armed && now_millis - _test_alert_start >= _test_alert_delay_secs * 1000UL) {
    _test_alert_armed = false;
    channel.alert("ALERT: test (requested %u s ago)", (unsigned)_test_alert_delay_secs);
  }

  lookUpPreviousRun();
  if (_run_clock.tick(now_millis)) {
    noteThisRun(channel.alertCount());
  }

  if (!_restart_reported && now_millis >= RESTART_ALERT_DELAY_MILLIS) {
    _restart_reported = true;
    bool unusual;
    const char* reason = restartReason(unusual);
    if (unusual) {
      channel.alert("Module restarted: %s", reason);
    }
    // A restart in the middle of a save of the contacts or channels: nothing is lost, but the
    // changes of that one save are, and it tells that restarts do hit saves.
    for (int i = 0; i < twinFileCount(); i++) {
      TwinFileReport report;
      if (twinFileReport(i, report) && report.interrupted) {
        channel.alert("Stored %s: a restart cut the last save short. The copy from before that save is in use.",
                      report.name);
        twinFileInterruptionTold(i);
      }
    }
  }
}

// "saves: contacts 3 (copy b, 2.4 s), channels 0 (copy a)": the saves since the start, which of
// the two copies of each file is the current one, and how long the last save took.
void SystemModule::savesLine(cmdch::Reply& reply) {
  char line[120];
  size_t used = 0;
  for (int i = 0; i < twinFileCount(); i++) {
    TwinFileReport report;
    if (!twinFileReport(i, report) || used >= sizeof(line)) {
      continue;
    }
    char details[48];
    size_t details_used = (size_t)snprintf(details, sizeof(details), "copy %c", report.copy == 0 ? 'a' : 'b');
    if (report.saves + report.failed_saves > 0 && details_used < sizeof(details)) {
      details_used += (size_t)snprintf(details + details_used, sizeof(details) - details_used, ", %.1f s",
                                       report.last_save_millis / 1000.0f);
    }
    if (report.failed_saves > 0 && details_used < sizeof(details)) {
      details_used += (size_t)snprintf(details + details_used, sizeof(details) - details_used, ", %u failed",
                                       (unsigned)report.failed_saves);
    }
    if (report.unprotected && details_used < sizeof(details)) {
      snprintf(details + details_used, sizeof(details) - details_used, ", unprotected");
    }
    used += (size_t)snprintf(line + used, sizeof(line) - used, "%s%s %u (%s)", used == 0 ? "saves: " : ", ",
                             report.name, (unsigned)report.saves, details);
  }
  if (used > 0) {
    reply.line(line);
  }
}

void SystemModule::status(cmdch::Reply& reply) {
  uint32_t uptime_secs = millis() / 1000;
  uint32_t days = uptime_secs / 86400;
  uint32_t hours = (uptime_secs / 3600) % 24;
  uint32_t minutes = (uptime_secs / 60) % 60;

  reply.printf("module %s | MeshCore %s (%s)", MODULE_VERSION, FIRMWARE_VERSION, FIRMWARE_BUILD_DATE);
  if (!builtForThisFirmware()) {
    // (this file alone was compiled for another variant: what it would read from MeshCore is not there)
    reply.line("BUILD ERROR: status was built for another firmware variant; build again with scripts/build.cmd");
    return;
  }
  if (_channel) {
    char states[96];   // "LoRa ON, det ON, guard ON": what is switched on at the moment
    _channel->describeStates(states, sizeof(states));
    if (states[0]) {
      reply.line(states);
    }
  }
#ifdef WITH_DETECTOR_UNIT
  {
    char unit_line[120];   // where the detection runs, on a board that has (had) a detector unit
    if (describeUnit(unit_line, sizeof(unit_line))) {
      reply.line(unit_line);
    }
  }
#endif
  reply.printf("up %ud %02u:%02u, bat %.2f V", (unsigned)days, (unsigned)hours, (unsigned)minutes,
               board.getBattMilliVolts() / 1000.0f);
  bool unusual;
  reply.printf("last restart: %s", restartReason(unusual));
  lookUpPreviousRun();
  if (_previous_known) {
    char previous[120];
    cmdch::describePreviousRun(_previous, previous, sizeof(previous));
    reply.line(previous);
  }
#ifdef WITH_LORA_SWITCH
  if (radio_driver.isOff()) {
    reply.line("LoRa OFF: no mesh traffic ('lora on' switches it on)");
  } else
#endif
  {
    reply.printf("noise %d dBm, last rx %d dBm / snr %.1f", (int)radio_driver.getNoiseFloor(),
                 (int)radio_driver.getLastRSSI(), radio_driver.getLastSNR());
  }
  reply.printf("rx %u (err %u), tx %u, tx air %u s", (unsigned)radio_driver.getPacketsRecv(),
               (unsigned)radio_driver.getPacketsRecvErrors(), (unsigned)radio_driver.getPacketsSent(),
               (unsigned)(the_mesh.getTotalAirTime() / 1000));
  reply.printf("contacts %d, unread queue %d", the_mesh.getNumContacts(), the_mesh.getOfflineQueueLen());
  savesLine(reply);
#ifdef ESP32
  // 'stack min': the least the main task has ever had left of its stack, in bytes. Commands run in
  // that task, so the figure covers every command used since the start.
  reply.printf("heap free %u k, min %u k | stack min %u", (unsigned)(ESP.getFreeHeap() / 1024),
               (unsigned)(ESP.getMinFreeHeap() / 1024), (unsigned)uxTaskGetStackHighWaterMark(NULL));
  if (ESP.getPsramSize() > 0) {   // external RAM, not part of the heap figures above
    reply.printf("psram free %u k of %u k", (unsigned)(ESP.getFreePsram() / 1024),
                 (unsigned)(ESP.getPsramSize() / 1024));
  } else {
    reply.line("psram: none");
  }
#endif
}

#endif   // WITH_CMD_CHANNEL
