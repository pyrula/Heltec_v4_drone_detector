#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "../../src/cmd_channel/BluetoothSleep.h"
#include "../../src/cmd_channel/CommandChannel.h"

using btsleep::SleepModule;
using cmdch::CommandChannel;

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

class FakeController : public btsleep::Controller {
public:
  bool start_works = true;
  bool change_works = true;
  int starts = 0;
  std::vector<bool> changes;   // every allowSleep() that was taken

  bool startWithSleep() override {
    starts++;
    return start_works;
  }

  bool allowSleep(bool allow) override {
    if (!change_works) {
      return false;
    }
    changes.push_back(allow);
    return true;
  }
};

class FakeSettings : public btsleep::Settings {
public:
  bool has_value = false;
  bool value = true;
  bool save_works = true;
  int saves = 0;

  bool loadSleep(bool& wanted) override {
    if (has_value) {
      wanted = value;
    }
    return has_value;
  }

  bool saveSleep(bool wanted) override {
    if (!save_works) {
      return false;
    }
    has_value = true;
    value = wanted;
    saves++;
    return true;
  }
};

const size_t MAX_LEN = 154;

struct BluetoothSleepFixture : public ::testing::Test {
  CaptureSink sink;
  FakeController controller;
  FakeSettings settings;
  CommandChannel channel{ sink, MAX_LEN };
  SleepModule module{ controller, settings };
  uint32_t now = 1000;

  // The firmware with the Bluetooth app link: the stack is brought up right at the start.
  void start() {
    module.begin();
    channel.addModule(&module);
    module.stackStarts();
    channel.loop(now);
  }

  // The firmware without it: Bluetooth stays untouched until the detector listens.
  void startWithoutStack() {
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

  std::string state() {
    char text[40];
    module.describeState(text, sizeof(text));
    return text;
  }
};

TEST_F(BluetoothSleepFixture, SleepsByDefault) {
  start();
  EXPECT_EQ(controller.starts, 1);
  EXPECT_TRUE(controller.changes.empty());   // a controller started with its sleep needs no word more
  EXPECT_TRUE(module.asleep());
  EXPECT_EQ(state(), "BT sleep ON");
  EXPECT_EQ(command("bt"), "Bluetooth sleep ON: the radio sleeps between its events\n");
}

TEST_F(BluetoothSleepFixture, TheControllerIsStartedOnce) {
  start();
  module.stackStarts();
  module.stackStarts();
  EXPECT_EQ(controller.starts, 1);
}

TEST_F(BluetoothSleepFixture, SaysNothingByItselfWhenAllIsWell) {
  start();
  pass(btsleep::START_NOTICE_DELAY_MILLIS + 5000);
  EXPECT_TRUE(sink.messages.empty());
}

TEST_F(BluetoothSleepFixture, StoredOffLeavesTheControllerToTheFirmware) {
  settings.has_value = true;
  settings.value = false;
  start();
  EXPECT_EQ(controller.starts, 0);
  EXPECT_FALSE(module.asleep());
  EXPECT_EQ(state(), "BT sleep OFF");
  EXPECT_NE(command("bt").find("Bluetooth sleep OFF: the radio stays awake"), std::string::npos);
  sink.messages.clear();
  pass(btsleep::START_NOTICE_DELAY_MILLIS + 5000);
  EXPECT_TRUE(sink.messages.empty());
}

TEST_F(BluetoothSleepFixture, StaysAwakeWhileTheBoardListens) {
  start();
  module.scanning(true);
  ASSERT_EQ(controller.changes.size(), 1u);
  EXPECT_FALSE(controller.changes[0]);
  EXPECT_FALSE(module.asleep());
  EXPECT_EQ(state(), "BT sleep ON");   // the setting, not the moment
  EXPECT_EQ(command("bt"), "Bluetooth sleep ON, awake now: the board itself listens for Bluetooth\n");

  module.scanning(false);
  ASSERT_EQ(controller.changes.size(), 2u);
  EXPECT_TRUE(controller.changes[1]);
  EXPECT_TRUE(module.asleep());
}

TEST_F(BluetoothSleepFixture, RepeatedListeningTellsTheControllerOnce) {
  start();
  module.scanning(true);
  module.scanning(true);
  module.scanning(false);
  module.scanning(false);
  EXPECT_EQ(controller.changes.size(), 2u);
}

TEST_F(BluetoothSleepFixture, SwitchedOffAtOnceAndStored) {
  start();
  std::string answer = command("bt sleep off");
  EXPECT_NE(answer.find("Bluetooth sleep OFF: the radio stays awake"), std::string::npos);
  ASSERT_EQ(controller.changes.size(), 1u);
  EXPECT_FALSE(controller.changes[0]);
  EXPECT_TRUE(settings.has_value);
  EXPECT_FALSE(settings.value);
  EXPECT_EQ(state(), "BT sleep OFF");
}

TEST_F(BluetoothSleepFixture, SwitchedOnAgainAtOnce) {
  start();
  command("bt sleep off");
  EXPECT_EQ(command("bt sleep on"), "Bluetooth sleep ON\n");
  ASSERT_EQ(controller.changes.size(), 2u);
  EXPECT_TRUE(controller.changes[1]);
  EXPECT_TRUE(settings.value);
  EXPECT_TRUE(module.asleep());
}

TEST_F(BluetoothSleepFixture, SwitchedOffStaysAwakeAfterTheListening) {
  start();
  module.scanning(true);
  command("bt sleep off");
  module.scanning(false);
  ASSERT_EQ(controller.changes.size(), 1u);   // awake for the listening, and nothing after it
  EXPECT_FALSE(module.asleep());
}

TEST_F(BluetoothSleepFixture, SwitchedOnWhileListeningSleepsAfterIt) {
  settings.has_value = true;
  settings.value = true;
  start();
  command("bt sleep off");
  module.scanning(true);
  command("bt sleep on");
  EXPECT_FALSE(module.asleep());
  module.scanning(false);
  EXPECT_TRUE(module.asleep());
}

TEST_F(BluetoothSleepFixture, SwitchedOnAfterAStartWithoutItWorksAfterARestart) {
  settings.has_value = true;
  settings.value = false;
  start();
  std::string answer = command("bt sleep on");
  EXPECT_EQ(answer, "Bluetooth sleep ON after a restart (the radio was started without it)\n");
  EXPECT_TRUE(settings.value);
  EXPECT_EQ(controller.starts, 0);
  EXPECT_TRUE(controller.changes.empty());
  EXPECT_FALSE(module.asleep());
  EXPECT_EQ(command("bt"), "Bluetooth sleep ON, working after a restart\n");
  EXPECT_EQ(state(), "BT sleep ON after restart");
  sink.messages.clear();
  pass(btsleep::START_NOTICE_DELAY_MILLIS + 5000);
  EXPECT_TRUE(sink.messages.empty());   // the user was told when switching it on
}

TEST_F(BluetoothSleepFixture, AFailedStartIsToldOnce) {
  controller.start_works = false;
  start();
  EXPECT_FALSE(module.working());
  EXPECT_EQ(state(), "BT sleep NOT WORKING");
  EXPECT_EQ(command("bt"), "Bluetooth sleep ON, but NOT working: the radio could not be started with it\n");

  sink.messages.clear();
  pass(btsleep::START_NOTICE_DELAY_MILLIS - 1);
  EXPECT_TRUE(sink.messages.empty());
  pass(1);
  ASSERT_EQ(sink.messages.size(), 1u);
  EXPECT_TRUE(sink.messages[0].is_alert);
  EXPECT_NE(sink.messages[0].text.find("Bluetooth sleep is NOT working"), std::string::npos);
  pass(60000);
  EXPECT_EQ(sink.messages.size(), 1u);
}

TEST_F(BluetoothSleepFixture, AFailedStartLeavesTheControllerAlone) {
  controller.start_works = false;
  start();
  module.scanning(true);
  module.scanning(false);
  command("bt sleep off");
  command("bt sleep on");
  EXPECT_TRUE(controller.changes.empty());
}

TEST_F(BluetoothSleepFixture, ARefusedChangeIsSaid) {
  start();
  controller.change_works = false;
  std::string answer = command("bt sleep off");
  EXPECT_NE(answer.find("the radio did NOT take the change"), std::string::npos);
  EXPECT_FALSE(settings.value);   // stored all the same: after a restart it is off
  EXPECT_EQ(state(), "BT sleep OFF");

  controller.change_works = true;
  EXPECT_EQ(command("bt sleep on"), "Bluetooth sleep ON\n");   // nothing to change: it never stopped sleeping
  EXPECT_TRUE(module.working());
}

TEST_F(BluetoothSleepFixture, ASettingThatCannotBeStoredStillActsNow) {
  start();
  settings.save_works = false;
  std::string answer = command("bt sleep off");
  EXPECT_NE(answer.find("Bluetooth sleep OFF"), std::string::npos);
  EXPECT_NE(answer.find("could NOT be stored: after a restart it sleeps again"), std::string::npos);
  ASSERT_EQ(controller.changes.size(), 1u);
  EXPECT_FALSE(controller.changes[0]);
}

TEST_F(BluetoothSleepFixture, WithoutTheAppLinkTheControllerStartsWithTheListening) {
  startWithoutStack();
  EXPECT_EQ(controller.starts, 0);
  EXPECT_EQ(command("bt"), "Bluetooth sleep ON (Bluetooth is not in use yet)\n");
  EXPECT_EQ(state(), "BT sleep ON");

  module.stackStarts();    // the detector brings Bluetooth up ...
  module.scanning(true);   // ... and listens
  EXPECT_EQ(controller.starts, 1);
  ASSERT_EQ(controller.changes.size(), 1u);
  EXPECT_FALSE(controller.changes[0]);
  module.scanning(false);
  EXPECT_TRUE(module.asleep());
}

TEST_F(BluetoothSleepFixture, SwitchedOffBeforeBluetoothIsUsedNeverStartsTheController) {
  startWithoutStack();
  command("bt sleep off");
  module.stackStarts();
  module.scanning(true);
  module.scanning(false);
  EXPECT_EQ(controller.starts, 0);
  EXPECT_TRUE(controller.changes.empty());
}

TEST_F(BluetoothSleepFixture, HelpAndUsage) {
  start();
  std::string help = command("help");
  EXPECT_NE(help.find("bt sleep on|off"), std::string::npos);
  EXPECT_EQ(command("bt nonsense"), "Usage: bt | bt sleep on|off\n");
  EXPECT_EQ(command("bt sleep"), "Usage: bt | bt sleep on|off\n");
}

}  // namespace
