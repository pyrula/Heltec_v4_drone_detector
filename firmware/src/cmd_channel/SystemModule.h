#pragma once

#include "CommandChannel.h"

// Built-in commands of the command channel:
//   ping              - "pong", checks that the channel works
//   status            - firmware, uptime, battery, radio and packet counters
//   testalert [secs]  - raises a test alert after a delay (default 10 s), so alert
//                       delivery can be checked with the phone disconnected
class SystemModule : public cmdch::Module {
public:
  SystemModule() : _test_alert_armed(false), _test_alert_start(0), _test_alert_delay_secs(0) { }

  const char* name() const override { return "system"; }
  void help(cmdch::Reply& reply) override;
  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override;
  void loop(cmdch::CommandChannel& channel, uint32_t now_millis) override;

private:
  void status(cmdch::Reply& reply);

  bool _test_alert_armed;
  uint32_t _test_alert_start;
  uint32_t _test_alert_delay_secs;
};
