#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../cmd_channel/CommandChannel.h"

// The "lora" commands of the command channel: the LoRa radio switched off to save battery.
//
//   lora                      state: on or off, autostart, what could not be sent
//   lora on | off             switch the LoRa radio on / off (not kept across a restart)
//   lora autostart on | off   whether LoRa is on after a restart (stored; on by default)
//
// With LoRa off the board takes no part in the mesh: it receives nothing and sends nothing.
// The phone connection, the command channel and the detector work as before. A message the
// app wants to send meanwhile is not kept for later: the app gets an error at once and the
// user a notice on the command channel. What the firmware wants to send by itself
// (advertisements, acknowledgements) is dropped without a word.
//
// No hardware dependencies; the radio and the stored setting are behind the two interfaces.

namespace lora {

// The state after a restart is announced once the rest of the firmware has started.
const uint32_t START_NOTICE_DELAY_MILLIS = 10000;
// At most one notice about refused messages in this time; the ones in between are counted
// and told in the next notice.
const uint32_t NOTICE_INTERVAL_MILLIS = 10000;

// The radio, as far as this module needs it. Implemented by the firmware glue (and by tests).
class Radio {
public:
  virtual ~Radio() { }
  virtual void switchOff() = 0;   // from now on nothing is received and nothing is sent
  virtual void switchOn() = 0;
  virtual void service(uint32_t now_millis) = 0;   // called on every pass of the main loop
  // Packets the firmware itself wanted to send while the radio was off.
  virtual uint32_t packetsDropped() const = 0;
};

// Where "LoRa on after a restart" is kept.
class Settings {
public:
  virtual ~Settings() { }
  // False when nothing was stored yet: LoRa then starts switched on.
  virtual bool loadAutostart(bool& on_after_restart) = 0;
  virtual bool saveAutostart(bool on_after_restart) = 0;
};

// What a command frame of the app asks to be sent over LoRa.
enum Transmission : uint8_t {
  TRANSMITS_NOTHING = 0,
  TRANSMITS_MESSAGE,   // a text for a contact or a channel
  TRANSMITS_REQUEST,   // anything else that goes on the air: advertisement, login, status request ...
};

// 'command' is the first byte of the frame the app sent, 'frame_len' the length of that frame.
Transmission transmissionOf(uint8_t command, size_t frame_len);

class LoraModule : public cmdch::Module {
public:
  LoraModule(Radio& radio, Settings& settings);

  // Reads the stored setting. The radio is not touched before the first loop().
  void begin();

  const char* name() const override { return "lora"; }
  void help(cmdch::Reply& reply) override;
  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override;
  void loop(cmdch::CommandChannel& channel, uint32_t now_millis) override;
  bool describeState(char* text, size_t size) const override;

  bool isOff() const { return _off; }
  bool autostart() const { return _autostart; }

  // The app sent a command frame. True when it must be refused because LoRa is off; the
  // user is then told on the command channel, from loop(). A text for the command channel
  // itself never goes on the air and is never refused.
  bool refuse(uint8_t command, size_t frame_len, bool to_command_channel);

private:
  void switchOff();
  void switchOn();
  void sendNotice(cmdch::CommandChannel& channel);

  Radio& _radio;
  Settings& _settings;

  bool _off;
  bool _autostart;             // LoRa on after a restart
  bool _off_at_start;          // the stored setting asks for "off": applied in the first loop()
  bool _start_notice_due;
  bool _clock_known;
  uint32_t _now;               // millis of the last loop()
  uint32_t _started_at;        // millis of the first loop()
  uint32_t _off_since;

  uint32_t _refused_messages;  // since the start
  uint32_t _refused_requests;
  uint32_t _unannounced_messages;   // refused, the user has not been told yet
  uint32_t _unannounced_requests;
  bool _noticed_before;
  uint32_t _last_notice_at;
};

}  // namespace lora
