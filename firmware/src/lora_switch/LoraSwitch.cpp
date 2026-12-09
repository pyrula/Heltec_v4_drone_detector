#include "LoraSwitch.h"

#include <stdio.h>
#include <string.h>

namespace lora {

// Command codes of the companion protocol (the app's requests), as in MeshCore's
// examples/companion_radio/MyMesh.cpp. Only those that put something on the air.
namespace {
const uint8_t CMD_SEND_TXT_MSG = 2;
const uint8_t CMD_SEND_CHANNEL_TXT_MSG = 3;
const uint8_t CMD_SEND_SELF_ADVERT = 7;
const uint8_t CMD_SHARE_CONTACT = 16;
const uint8_t CMD_SEND_RAW_DATA = 25;
const uint8_t CMD_SEND_LOGIN = 26;
const uint8_t CMD_SEND_STATUS_REQ = 27;
const uint8_t CMD_SEND_TRACE_PATH = 36;
const uint8_t CMD_SEND_TELEMETRY_REQ = 39;
const uint8_t CMD_SEND_BINARY_REQ = 50;
const uint8_t CMD_SEND_PATH_DISCOVERY_REQ = 52;
const uint8_t CMD_SEND_CONTROL_DATA = 55;
const uint8_t CMD_SEND_ANON_REQ = 57;
const uint8_t CMD_SEND_CHANNEL_DATA = 62;
const uint8_t CMD_SEND_RAW_PACKET = 65;

// A telemetry request of this length asks the board about itself: nothing is sent.
const size_t SELF_TELEMETRY_FRAME_LEN = 4;

void describeDuration(uint32_t seconds, char* dest, size_t size) {
  if (seconds < 60) {
    snprintf(dest, size, "%us", (unsigned)seconds);
  } else if (seconds < 3600) {
    snprintf(dest, size, "%um %02us", (unsigned)(seconds / 60), (unsigned)(seconds % 60));
  } else if (seconds < 86400) {
    snprintf(dest, size, "%uh %02um", (unsigned)(seconds / 3600), (unsigned)(seconds / 60 % 60));
  } else {
    snprintf(dest, size, "%ud %02uh", (unsigned)(seconds / 86400), (unsigned)(seconds / 3600 % 24));
  }
}

// "1 message", "3 messages"
void describeCount(uint32_t count, const char* what, char* dest, size_t size) {
  snprintf(dest, size, "%u %s%s", (unsigned)count, what, count == 1 ? "" : "s");
}
}  // namespace

Transmission transmissionOf(uint8_t command, size_t frame_len) {
  switch (command) {
    case CMD_SEND_TXT_MSG:
    case CMD_SEND_CHANNEL_TXT_MSG:
      return TRANSMITS_MESSAGE;
    case CMD_SEND_TELEMETRY_REQ:
      return frame_len == SELF_TELEMETRY_FRAME_LEN ? TRANSMITS_NOTHING : TRANSMITS_REQUEST;
    case CMD_SEND_SELF_ADVERT:
    case CMD_SHARE_CONTACT:
    case CMD_SEND_RAW_DATA:
    case CMD_SEND_LOGIN:
    case CMD_SEND_STATUS_REQ:
    case CMD_SEND_TRACE_PATH:
    case CMD_SEND_BINARY_REQ:
    case CMD_SEND_PATH_DISCOVERY_REQ:
    case CMD_SEND_CONTROL_DATA:
    case CMD_SEND_ANON_REQ:
    case CMD_SEND_CHANNEL_DATA:
    case CMD_SEND_RAW_PACKET:
      return TRANSMITS_REQUEST;
    default:
      return TRANSMITS_NOTHING;
  }
}

LoraModule::LoraModule(Radio& radio, Settings& settings)
    : _radio(radio), _settings(settings), _off(false), _autostart(true), _off_at_start(false),
      _start_notice_due(false), _clock_known(false), _now(0), _started_at(0), _off_since(0),
      _refused_messages(0), _refused_requests(0), _unannounced_messages(0), _unannounced_requests(0),
      _noticed_before(false), _last_notice_at(0) {
}

void LoraModule::begin() {
  bool stored = true;
  _autostart = _settings.loadAutostart(stored) ? stored : true;
  _off_at_start = !_autostart;
}

void LoraModule::help(cmdch::Reply& reply) {
  reply.line("lora [on|off] - LoRa radio on/off (off saves battery, no mesh)");
  reply.line("lora autostart on|off - LoRa on after a restart");
}

void LoraModule::switchOff() {
  _radio.switchOff();
  _off = true;
  _off_since = _now;
  _start_notice_due = false;   // the user has just been told the state, or is about to be
}

bool LoraModule::describeState(char* text, size_t size) const {
  snprintf(text, size, "LoRa %s", _off ? "OFF" : "ON");
  return true;
}

void LoraModule::switchOn() {
  _radio.switchOn();
  _off = false;
  _off_at_start = false;
  _start_notice_due = false;
  _unannounced_messages = 0;   // what was refused is known to the user or no longer matters
  _unannounced_requests = 0;
}

bool LoraModule::handleCommand(const char* command, const char* args, cmdch::Reply& reply) {
  if (strcmp(command, "lora") != 0) {
    return false;
  }

  if (*args == 0) {
    if (!_off) {
      reply.printf("LoRa ON, autostart %s", _autostart ? "on" : "off");
    } else {
      char duration[16];
      describeDuration((_now - _off_since) / 1000, duration, sizeof(duration));
      reply.printf("LoRa OFF for %s, autostart %s", duration, _autostart ? "on" : "off");
      reply.line("no mesh traffic; 'lora on' switches it on");
    }
    uint32_t dropped = _radio.packetsDropped();
    if (_refused_messages > 0 || _refused_requests > 0 || dropped > 0) {
      char messages[24], requests[24];
      describeCount(_refused_messages, "message", messages, sizeof(messages));
      describeCount(_refused_requests, "request", requests, sizeof(requests));
      reply.printf("not sent: %s, %s, %u of the firmware's own", messages, requests, (unsigned)dropped);
    }
    return true;
  }

  if (strcmp(args, "off") == 0) {
    if (_off) {
      reply.line("LoRa is already OFF");
      return true;
    }
    switchOff();
    reply.line("LoRa OFF: no mesh traffic until 'lora on'");
    if (_autostart) {
      reply.line("after a restart it is on again ('lora autostart off' keeps it off)");
    }
    return true;
  }

  if (strcmp(args, "on") == 0) {
    if (!_off) {
      reply.line("LoRa is already ON");
      return true;
    }
    switchOn();
    reply.line("LoRa ON");
    if (!_autostart) {
      reply.line("after a restart it is off again ('lora autostart on' changes that)");
    }
    return true;
  }

  if (strcmp(args, "autostart on") == 0 || strcmp(args, "autostart off") == 0) {
    bool wanted = strcmp(args, "autostart on") == 0;
    if (!_settings.saveAutostart(wanted)) {
      reply.line("LoRa autostart could NOT be stored");
      return true;
    }
    _autostart = wanted;
    reply.printf("LoRa autostart %s: after a restart LoRa %s", wanted ? "on" : "off",
                 wanted ? "is on" : "stays off");
    return true;
  }

  reply.line("Usage: lora [on|off] | lora autostart on|off");
  return true;
}

bool LoraModule::refuse(uint8_t command, size_t frame_len, bool to_command_channel) {
  if (!_off || to_command_channel) {
    return false;
  }
  switch (transmissionOf(command, frame_len)) {
    case TRANSMITS_MESSAGE:
      _refused_messages++;
      _unannounced_messages++;
      return true;
    case TRANSMITS_REQUEST:
      _refused_requests++;
      _unannounced_requests++;
      return true;
    default:
      return false;
  }
}

void LoraModule::sendNotice(cmdch::CommandChannel& channel) {
  char what[64];
  if (_unannounced_messages > 0 && _unannounced_requests > 0) {
    char messages[24], requests[24];
    describeCount(_unannounced_messages, "message", messages, sizeof(messages));
    describeCount(_unannounced_requests, "request", requests, sizeof(requests));
    snprintf(what, sizeof(what), "%s and %s", messages, requests);
  } else if (_unannounced_messages > 1) {
    describeCount(_unannounced_messages, "message", what, sizeof(what));
  } else if (_unannounced_messages == 1) {
    snprintf(what, sizeof(what), "message");
  } else if (_unannounced_requests > 1) {
    describeCount(_unannounced_requests, "request", what, sizeof(what));
  } else {
    snprintf(what, sizeof(what), "request");
  }
  channel.alert("LoRa is OFF: %s NOT sent. 'lora on' switches LoRa on", what);
  _unannounced_messages = 0;
  _unannounced_requests = 0;
  _noticed_before = true;
  _last_notice_at = _now;
}

void LoraModule::loop(cmdch::CommandChannel& channel, uint32_t now_millis) {
  _now = now_millis;
  if (!_clock_known) {
    _clock_known = true;
    _started_at = now_millis;
    if (_off_at_start) {
      // Only now: the firmware has set the radio up for good, and setting it up wakes it.
      switchOff();
    }
    _start_notice_due = true;   // said in both states, like the start of 'det' and 'guard'
  }

  _radio.service(now_millis);

  if (_start_notice_due && now_millis - _started_at >= START_NOTICE_DELAY_MILLIS) {
    _start_notice_due = false;
    if (_off) {
      channel.alert("LoRa is OFF (lora autostart off): no mesh traffic. 'lora on' switches it on");
    } else {
      channel.alert("LoRa started after reboot");
    }
  }

  bool something_to_tell = _unannounced_messages > 0 || _unannounced_requests > 0;
  if (something_to_tell && (!_noticed_before || now_millis - _last_notice_at >= NOTICE_INTERVAL_MILLIS)) {
    sendNotice(channel);
  }
}

}  // namespace lora
