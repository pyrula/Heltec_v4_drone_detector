#ifdef WITH_CMD_CHANNEL

#include "SystemModule.h"

#include <Arduino.h>
#include <stdlib.h>
#include <string.h>

#include "../MyMesh.h"   // the_mesh, board, radio_driver, FIRMWARE_VERSION

#define TEST_ALERT_DEFAULT_SECS 10
#define TEST_ALERT_MAX_SECS     3600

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
  // unsigned subtraction stays correct when millis() wraps around
  if (_test_alert_armed && now_millis - _test_alert_start >= _test_alert_delay_secs * 1000UL) {
    _test_alert_armed = false;
    channel.alert("ALERT: test (requested %u s ago)", (unsigned)_test_alert_delay_secs);
  }
}

void SystemModule::status(cmdch::Reply& reply) {
  uint32_t uptime_secs = millis() / 1000;
  uint32_t days = uptime_secs / 86400;
  uint32_t hours = (uptime_secs / 3600) % 24;
  uint32_t minutes = (uptime_secs / 60) % 60;

  reply.printf("%s (%s)", FIRMWARE_VERSION, FIRMWARE_BUILD_DATE);
  reply.printf("up %ud %02u:%02u, bat %.2f V", (unsigned)days, (unsigned)hours, (unsigned)minutes,
               board.getBattMilliVolts() / 1000.0f);
  reply.printf("noise %d dBm, last rx %d dBm / snr %.1f", (int)radio_driver.getNoiseFloor(),
               (int)radio_driver.getLastRSSI(), radio_driver.getLastSNR());
  reply.printf("rx %u (err %u), tx %u, tx air %u s", (unsigned)radio_driver.getPacketsRecv(),
               (unsigned)radio_driver.getPacketsRecvErrors(), (unsigned)radio_driver.getPacketsSent(),
               (unsigned)(the_mesh.getTotalAirTime() / 1000));
  reply.printf("contacts %d, unread queue %d", the_mesh.getNumContacts(), the_mesh.getOfflineQueueLen());
#ifdef ESP32
  reply.printf("heap free %u k, min %u k", (unsigned)(ESP.getFreeHeap() / 1024),
               (unsigned)(ESP.getMinFreeHeap() / 1024));
  if (ESP.getPsramSize() > 0) {   // external RAM, not part of the heap figures above
    reply.printf("psram free %u k of %u k", (unsigned)(ESP.getFreePsram() / 1024),
                 (unsigned)(ESP.getPsramSize() / 1024));
  } else {
    reply.line("psram: none");
  }
#endif
}

#endif   // WITH_CMD_CHANNEL
