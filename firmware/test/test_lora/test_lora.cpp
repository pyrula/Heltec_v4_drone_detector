#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "../../src/cmd_channel/CommandChannel.h"
#include "../../src/lora_switch/LoraSwitch.h"

using cmdch::CommandChannel;
using lora::LoraModule;

namespace {

struct Message {
  std::string text;
  bool is_alert;
};

class CaptureSink : public cmdch::Sink {
public:
  std::vector<Message> messages;

  void deliver(const char* text, bool is_alert) override {
    messages.push_back({ text, is_alert });
  }

  std::string all() const {
    std::string joined;
    for (const Message& message : messages) {
      joined += message.text + "\n";
    }
    return joined;
  }
};

class FakeRadio : public lora::Radio {
public:
  int off_calls = 0;
  int on_calls = 0;
  int service_calls = 0;
  uint32_t dropped = 0;

  void switchOff() override { off_calls++; }
  void switchOn() override { on_calls++; }
  void service(uint32_t) override { service_calls++; }
  uint32_t packetsDropped() const override { return dropped; }
};

class FakeSettings : public lora::Settings {
public:
  bool has_value = false;
  bool value = true;
  bool save_works = true;
  int saves = 0;

  bool loadAutostart(bool& on_after_restart) override {
    if (has_value) {
      on_after_restart = value;
    }
    return has_value;
  }

  bool saveAutostart(bool on_after_restart) override {
    if (!save_works) {
      return false;
    }
    has_value = true;
    value = on_after_restart;
    saves++;
    return true;
  }
};

const size_t MAX_LEN = 154;

// Companion protocol codes, as the app sends them.
const uint8_t CMD_SEND_TXT_MSG = 2;
const uint8_t CMD_SEND_CHANNEL_TXT_MSG = 3;
const uint8_t CMD_GET_CONTACTS = 4;
const uint8_t CMD_SEND_SELF_ADVERT = 7;
const uint8_t CMD_SEND_LOGIN = 26;
const uint8_t CMD_SEND_TELEMETRY_REQ = 39;

struct LoraFixture : public ::testing::Test {
  CaptureSink sink;
  FakeRadio radio;
  FakeSettings settings;
  CommandChannel channel{ sink, MAX_LEN };
  LoraModule module{ radio, settings };
  uint32_t now = 1000;

  void start() {
    module.begin();
    channel.addModule(&module);
    channel.loop(now);
  }

  void pass(uint32_t millis) {
    now += millis;
    channel.loop(now);
  }

  std::string command(const std::string& text) {
    sink.messages.clear();
    channel.submit(text.c_str(), text.size());
    channel.loop(now);
    return sink.all();
  }
};

}  // namespace

TEST_F(LoraFixture, LoraIsOnByDefault) {
  start();
  EXPECT_FALSE(module.isOff());
  EXPECT_TRUE(module.autostart());
  EXPECT_EQ(radio.off_calls, 0);
  EXPECT_EQ(command("lora"), "LoRa ON, autostart on\n");
}

TEST_F(LoraFixture, OffAndOnSwitchTheRadio) {
  start();
  std::string answer = command("lora off");
  EXPECT_NE(answer.find("LoRa OFF: no mesh traffic until 'lora on'"), std::string::npos);
  EXPECT_NE(answer.find("after a restart it is on again"), std::string::npos);
  EXPECT_TRUE(module.isOff());
  EXPECT_EQ(radio.off_calls, 1);

  answer = command("lora on");
  EXPECT_EQ(answer, "LoRa ON\n");
  EXPECT_FALSE(module.isOff());
  EXPECT_EQ(radio.on_calls, 1);
}

TEST_F(LoraFixture, RepeatedCommandsDoNotTouchTheRadioAgain) {
  start();
  EXPECT_EQ(command("lora on"), "LoRa is already ON\n");
  EXPECT_EQ(radio.on_calls, 0);
  command("lora off");
  EXPECT_EQ(command("lora off"), "LoRa is already OFF\n");
  EXPECT_EQ(radio.off_calls, 1);
}

TEST_F(LoraFixture, StateShowsHowLongLoraHasBeenOff) {
  start();
  command("lora off");
  pass(5 * 60 * 1000 + 12 * 1000);
  std::string answer = command("lora");
  EXPECT_NE(answer.find("LoRa OFF for 5m 12s, autostart on"), std::string::npos);
  EXPECT_NE(answer.find("'lora on' switches it on"), std::string::npos);
}

TEST_F(LoraFixture, AutostartIsStored) {
  start();
  std::string answer = command("lora autostart off");
  EXPECT_EQ(answer, "LoRa autostart off: after a restart LoRa stays off\n");
  EXPECT_TRUE(settings.has_value);
  EXPECT_FALSE(settings.value);
  EXPECT_FALSE(module.isOff()) << "the setting is about the next start, not about now";

  answer = command("lora autostart on");
  EXPECT_EQ(answer, "LoRa autostart on: after a restart LoRa is on\n");
  EXPECT_TRUE(settings.value);
}

TEST_F(LoraFixture, AutostartThatCannotBeStoredIsReported) {
  start();
  settings.save_works = false;
  EXPECT_EQ(command("lora autostart off"), "LoRa autostart could NOT be stored\n");
  EXPECT_TRUE(module.autostart());
}

TEST_F(LoraFixture, StoredOffIsAppliedInTheFirstLoopAndAnnouncedLater) {
  settings.has_value = true;
  settings.value = false;
  module.begin();
  EXPECT_EQ(radio.off_calls, 0) << "the radio is not touched while the firmware still sets it up";
  channel.addModule(&module);
  channel.loop(now);
  EXPECT_EQ(radio.off_calls, 1);
  EXPECT_TRUE(module.isOff());
  EXPECT_TRUE(sink.messages.empty());

  pass(lora::START_NOTICE_DELAY_MILLIS - 1);
  EXPECT_TRUE(sink.messages.empty());
  pass(1);
  ASSERT_EQ(sink.messages.size(), 1u);
  EXPECT_TRUE(sink.messages[0].is_alert);
  EXPECT_NE(sink.messages[0].text.find("LoRa is OFF (lora autostart off)"), std::string::npos);

  pass(60000);
  EXPECT_EQ(sink.messages.size(), 1u) << "said once";
}

TEST_F(LoraFixture, AStartWithLoraOnIsAnnouncedToo) {
  module.begin();
  channel.addModule(&module);
  channel.loop(now);
  EXPECT_FALSE(module.isOff());
  pass(lora::START_NOTICE_DELAY_MILLIS - 1);
  EXPECT_TRUE(sink.messages.empty());
  pass(1);
  ASSERT_EQ(sink.messages.size(), 1u);
  EXPECT_TRUE(sink.messages[0].is_alert);
  EXPECT_EQ(sink.messages[0].text, "LoRa started after reboot");

  pass(60000);
  EXPECT_EQ(sink.messages.size(), 1u) << "said once";
}

TEST_F(LoraFixture, NoStartNoticeWhenSwitchedOffByCommandBeforeItIsDue) {
  module.begin();
  channel.addModule(&module);
  channel.loop(now);
  command("lora off");
  sink.messages.clear();
  pass(lora::START_NOTICE_DELAY_MILLIS + 1000);
  EXPECT_TRUE(sink.messages.empty()) << "the answer to the command has told the state";
}

TEST_F(LoraFixture, TheStateForStatusFollowsTheSwitch) {
  start();
  char state[16];
  ASSERT_TRUE(module.describeState(state, sizeof(state)));
  EXPECT_STREQ(state, "LoRa ON");
  command("lora off");
  ASSERT_TRUE(module.describeState(state, sizeof(state)));
  EXPECT_STREQ(state, "LoRa OFF");
}

TEST_F(LoraFixture, NoStartNoticeWhenSwitchedOnBeforeItIsDue) {
  settings.has_value = true;
  settings.value = false;
  start();
  std::string answer = command("lora on");
  EXPECT_NE(answer.find("after a restart it is off again"), std::string::npos);
  sink.messages.clear();
  pass(lora::START_NOTICE_DELAY_MILLIS + 1000);
  EXPECT_TRUE(sink.messages.empty());
}

TEST_F(LoraFixture, TheRadioIsServicedOnEveryLoop) {
  start();
  int before = radio.service_calls;
  pass(10);
  pass(10);
  EXPECT_EQ(radio.service_calls, before + 2);
}

TEST_F(LoraFixture, NothingIsRefusedWhileLoraIsOn) {
  start();
  EXPECT_FALSE(module.refuse(CMD_SEND_TXT_MSG, 20, false));
  EXPECT_FALSE(module.refuse(CMD_SEND_SELF_ADVERT, 2, false));
  pass(100);
  EXPECT_TRUE(sink.messages.empty());
}

TEST_F(LoraFixture, MessagesAndRequestsAreRefusedWhileOff) {
  start();
  command("lora off");
  EXPECT_TRUE(module.refuse(CMD_SEND_TXT_MSG, 20, false));
  EXPECT_TRUE(module.refuse(CMD_SEND_CHANNEL_TXT_MSG, 12, false));
  EXPECT_TRUE(module.refuse(CMD_SEND_SELF_ADVERT, 2, false));
  EXPECT_TRUE(module.refuse(CMD_SEND_LOGIN, 40, false));
  EXPECT_TRUE(module.refuse(CMD_SEND_TELEMETRY_REQ, 36, false));
}

TEST_F(LoraFixture, WhatStaysOnTheBoardIsNotRefused) {
  start();
  command("lora off");
  sink.messages.clear();
  EXPECT_FALSE(module.refuse(CMD_SEND_CHANNEL_TXT_MSG, 12, true)) << "a command for the module itself";
  EXPECT_FALSE(module.refuse(CMD_GET_CONTACTS, 1, false));
  EXPECT_FALSE(module.refuse(CMD_SEND_TELEMETRY_REQ, 4, false)) << "telemetry of the board itself";
  pass(100);
  EXPECT_TRUE(sink.messages.empty());
}

TEST_F(LoraFixture, ARefusedMessageIsToldAtOnce) {
  start();
  command("lora off");
  sink.messages.clear();
  module.refuse(CMD_SEND_TXT_MSG, 20, false);
  pass(10);
  ASSERT_EQ(sink.messages.size(), 1u);
  EXPECT_TRUE(sink.messages[0].is_alert);
  EXPECT_EQ(sink.messages[0].text, "LoRa is OFF: message NOT sent. 'lora on' switches LoRa on");
}

TEST_F(LoraFixture, FurtherRefusalsAreToldTogetherAfterAWhile) {
  start();
  command("lora off");
  sink.messages.clear();
  module.refuse(CMD_SEND_TXT_MSG, 20, false);
  pass(10);
  ASSERT_EQ(sink.messages.size(), 1u);

  module.refuse(CMD_SEND_TXT_MSG, 20, false);
  module.refuse(CMD_SEND_CHANNEL_TXT_MSG, 12, false);
  module.refuse(CMD_SEND_SELF_ADVERT, 2, false);
  pass(lora::NOTICE_INTERVAL_MILLIS - 100);
  EXPECT_EQ(sink.messages.size(), 1u) << "not a notice per message";
  pass(100);
  ASSERT_EQ(sink.messages.size(), 2u);
  EXPECT_EQ(sink.messages[1].text, "LoRa is OFF: 2 messages and 1 request NOT sent. 'lora on' switches LoRa on");

  pass(lora::NOTICE_INTERVAL_MILLIS * 3);
  EXPECT_EQ(sink.messages.size(), 2u) << "nothing new, nothing said";
}

TEST_F(LoraFixture, ARefusedRequestIsNamedAsSuch) {
  start();
  command("lora off");
  sink.messages.clear();
  module.refuse(CMD_SEND_SELF_ADVERT, 2, false);
  pass(10);
  ASSERT_EQ(sink.messages.size(), 1u);
  EXPECT_EQ(sink.messages[0].text, "LoRa is OFF: request NOT sent. 'lora on' switches LoRa on");
}

TEST_F(LoraFixture, StateCountsWhatWasNotSent) {
  start();
  command("lora off");
  module.refuse(CMD_SEND_TXT_MSG, 20, false);
  module.refuse(CMD_SEND_TXT_MSG, 20, false);
  module.refuse(CMD_SEND_LOGIN, 40, false);
  radio.dropped = 7;
  pass(10);
  std::string answer = command("lora");
  EXPECT_NE(answer.find("not sent: 2 messages, 1 request, 7 of the firmware's own"), std::string::npos);
}

TEST_F(LoraFixture, SwitchingOnForgetsNoticesNotYetGiven) {
  start();
  command("lora off");
  module.refuse(CMD_SEND_TXT_MSG, 20, false);
  pass(10);
  module.refuse(CMD_SEND_TXT_MSG, 20, false);
  command("lora on");
  sink.messages.clear();
  pass(lora::NOTICE_INTERVAL_MILLIS * 2);
  EXPECT_TRUE(sink.messages.empty());
}

TEST_F(LoraFixture, WrongArgumentsGetTheUsage) {
  start();
  EXPECT_EQ(command("lora maybe"), "Usage: lora [on|off] | lora autostart on|off\n");
  EXPECT_EQ(command("lora autostart"), "Usage: lora [on|off] | lora autostart on|off\n");
  EXPECT_EQ(radio.off_calls, 0);
}

TEST_F(LoraFixture, HelpListsTheCommands) {
  start();
  std::string answer = command("help");
  EXPECT_NE(answer.find("lora [on|off]"), std::string::npos);
  EXPECT_NE(answer.find("lora autostart on|off"), std::string::npos);
}

TEST(LoraTransmission, KnowsWhatGoesOnTheAir) {
  EXPECT_EQ(lora::transmissionOf(CMD_SEND_TXT_MSG, 20), lora::TRANSMITS_MESSAGE);
  EXPECT_EQ(lora::transmissionOf(CMD_SEND_CHANNEL_TXT_MSG, 10), lora::TRANSMITS_MESSAGE);
  EXPECT_EQ(lora::transmissionOf(CMD_SEND_SELF_ADVERT, 2), lora::TRANSMITS_REQUEST);
  EXPECT_EQ(lora::transmissionOf(CMD_SEND_TELEMETRY_REQ, 36), lora::TRANSMITS_REQUEST);
  EXPECT_EQ(lora::transmissionOf(CMD_SEND_TELEMETRY_REQ, 4), lora::TRANSMITS_NOTHING);
  EXPECT_EQ(lora::transmissionOf(CMD_GET_CONTACTS, 1), lora::TRANSMITS_NOTHING);
  EXPECT_EQ(lora::transmissionOf(1, 8), lora::TRANSMITS_NOTHING);     // CMD_APP_START
  EXPECT_EQ(lora::transmissionOf(11, 14), lora::TRANSMITS_NOTHING);   // CMD_SET_RADIO_PARAMS
}
