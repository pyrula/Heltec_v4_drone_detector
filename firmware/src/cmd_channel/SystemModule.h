#pragma once

#include "CommandChannel.h"
#include "RunSummary.h"

// Built-in commands of the command channel:
//   ping              - "pong", checks that the channel works
//   status            - versions, uptime and why it last restarted, how the run before that went,
//                       battery, radio and packet counters, saves of the contacts and channels
//   testalert [secs]  - raises a test alert after a delay (default 10 s), so alert
//                       delivery can be checked with the phone disconnected
//
// After a restart that was not an ordinary power-on (a crash, a watchdog, a drop of the
// supply voltage) it says so once, as an alert. So it does when the restart cut a save of
// the contacts or channels short (see TwinFile.h).
//
// Every quarter of an hour it notes down how the run is going (RunSummary.h); 'status' of the
// next run shows that note, since a restart takes the counters with it.
class SystemModule : public cmdch::Module {
public:
  SystemModule()
      : _test_alert_armed(false), _test_alert_start(0), _test_alert_delay_secs(0), _restart_reported(false),
        _previous_looked_up(false), _previous_known(false), _channel(NULL) { }

  const char* name() const override { return "system"; }
  void help(cmdch::Reply& reply) override;
  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override;
  void loop(cmdch::CommandChannel& channel, uint32_t now_millis) override;

private:
  void status(cmdch::Reply& reply);
  void savesLine(cmdch::Reply& reply);
  void lookUpPreviousRun();
  void noteThisRun(uint32_t alerts);

  bool _test_alert_armed;
  uint32_t _test_alert_start;
  uint32_t _test_alert_delay_secs;
  bool _restart_reported;

  cmdch::RunClock _run_clock;
  bool _previous_looked_up;
  bool _previous_known;
  cmdch::RunSummary _previous;   // the run before this one, as it last noted itself
  cmdch::CommandChannel* _channel;   // known from the first loop(); 'status' asks it for the modules' states
};
