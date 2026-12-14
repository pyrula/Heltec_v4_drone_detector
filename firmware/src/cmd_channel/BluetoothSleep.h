#pragma once

#include <stddef.h>
#include <stdint.h>

#include "CommandChannel.h"

// The "bt" commands of the command channel: the Bluetooth radio asleep between its events.
//
//   bt                  whether the Bluetooth radio sleeps, and why not when it does not
//   bt sleep on | off   the radio sleeps between its events / stays awake (stored; on by default)
//
// The Bluetooth controller of the ESP32-S3 keeps the radio powered all the time unless it
// is started with its sleep switched on, which the Arduino libraries do not do. Started
// that way it wakes the radio only for what it has to send or receive: advertising, the
// connection to the phone. On a Heltec V4 that is about 55 mA less.
//
// While the board itself listens for Bluetooth (the detector without a detector unit) the
// controller is kept awake, as it always was: the WiFi receiver keeps the radio powered
// then anyway, and nothing about the listening changes.
//
// 'bt sleep off' is the way out in the field should the sleep ever disturb the connection
// to the phone: the radio is kept awake at once, and after the next restart the firmware
// starts Bluetooth its own way, exactly as it does without this module.
//
// No hardware dependencies; the controller and the stored setting are behind the two
// interfaces.

namespace btsleep {

// Trouble with the start is told once the rest of the firmware has started.
const uint32_t START_NOTICE_DELAY_MILLIS = 10000;

// The Bluetooth controller, as far as this module needs it. Implemented by the firmware
// glue (and by tests).
class Controller {
public:
  virtual ~Controller() { }
  // Brings the controller up with its sleep available and switched on. To be called before
  // anything else starts Bluetooth. False when that did not work or the controller was up
  // already: the firmware then starts it its own way and it never sleeps.
  virtual bool startWithSleep() = 0;
  // Lets the controller sleep between its events, or keeps it awake. False when refused.
  virtual bool allowSleep(bool allow) = 0;
};

// Where "the Bluetooth radio sleeps" is kept.
class Settings {
public:
  virtual ~Settings() { }
  // False when nothing was stored yet: the radio then sleeps.
  virtual bool loadSleep(bool& wanted) = 0;
  virtual bool saveSleep(bool wanted) = 0;
};

class SleepModule : public cmdch::Module {
public:
  SleepModule(Controller& controller, Settings& settings);

  // Reads the stored setting. The controller is not touched.
  void begin();

  // Bluetooth is about to be brought up, by the firmware for the app or by the detector for
  // listening: the last moment to start the controller with its sleep. Only the first call
  // does anything.
  void stackStarts();

  // The board itself listens for Bluetooth (true) or has stopped (false).
  void scanning(bool on);

  const char* name() const override { return "bt"; }
  void help(cmdch::Reply& reply) override;
  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override;
  void loop(cmdch::CommandChannel& channel, uint32_t now_millis) override;
  bool describeState(char* text, size_t size) const override;

  bool wanted() const { return _wanted; }
  // The controller was started with its sleep and takes what it is told.
  bool working() const { return _prepared && !_refused; }
  // The controller may sleep right now.
  bool asleep() const { return working() && _allowed; }

private:
  void apply();

  Controller& _controller;
  Settings& _settings;

  bool _wanted;          // the setting
  bool _stack_started;   // stackStarts() was called: too late to start the controller with its sleep
  bool _prepared;        // the controller was started with its sleep
  bool _allowed;         // what the controller was last told
  bool _refused;         // it did not take the last change
  bool _scanning;
  bool _start_failed;    // sleep was wanted at the start and the controller did not come up with it
  bool _notice_sent;
  bool _clock_known;
  uint32_t _started_at;  // millis of the first loop()
};

}  // namespace btsleep
