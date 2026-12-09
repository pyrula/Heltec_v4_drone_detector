#include <gtest/gtest.h>

#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "../../src/cmd_channel/CommandChannel.h"
#include "../../src/cmd_channel/ModuleVersion.h"
#include "../../src/cmd_channel/RunSummary.h"

using cmdch::CommandChannel;
using cmdch::Module;
using cmdch::Reply;
using cmdch::Sink;

namespace {

struct Message {
  std::string text;
  bool is_alert;
};

class CaptureSink : public Sink {
public:
  std::vector<Message> messages;

  void deliver(const char* text, bool is_alert) override {
    messages.push_back({ text, is_alert });
  }
};

// Records what it was asked and can raise an alert from loop().
class EchoModule : public Module {
public:
  std::string last_command;
  std::string last_args;
  bool raise_alert = false;
  int loop_count = 0;

  const char* name() const override { return "echo"; }

  void help(Reply& reply) override { reply.line("echo <text> - repeat the text"); }

  bool handleCommand(const char* command, const char* args, Reply& reply) override {
    if (std::string(command) != "echo") {
      return false;
    }
    last_command = command;
    last_args = args;
    reply.printf("echo: %s", args);
    return true;
  }

  void loop(CommandChannel& channel, uint32_t now_millis) override {
    loop_count++;
    if (raise_alert) {
      raise_alert = false;
      channel.alert("ALERT at %u", (unsigned)now_millis);
    }
  }
};

void send(CommandChannel& channel, const std::string& text) {
  channel.submit(text.c_str(), text.size());
}

const size_t MAX_LEN = 154;   // what the firmware uses: 160 minus "node: "

}  // namespace

TEST(CmdChannel, CommandRunsOnLoopNotOnSubmit) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  EchoModule echo;
  ASSERT_TRUE(channel.addModule(&echo));

  send(channel, "echo hello");
  EXPECT_TRUE(sink.messages.empty());
  EXPECT_TRUE(channel.hasPendingCommands());

  channel.loop(0);
  ASSERT_EQ(sink.messages.size(), 1u);
  EXPECT_EQ(sink.messages[0].text, "echo: hello");
  EXPECT_FALSE(sink.messages[0].is_alert);
  EXPECT_FALSE(channel.hasPendingCommands());
}

TEST(CmdChannel, CommandWordIsCaseInsensitiveAndTrimmed) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  EchoModule echo;
  channel.addModule(&echo);

  send(channel, "  Echo   Keep THIS Case \r\n");
  channel.loop(0);

  EXPECT_EQ(echo.last_command, "echo");
  EXPECT_EQ(echo.last_args, "Keep THIS Case");
}

TEST(CmdChannel, SlashAndBangPrefixesAreAccepted) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  EchoModule echo;
  channel.addModule(&echo);

  send(channel, "/echo a");
  send(channel, "!echo b");
  channel.loop(0);
  channel.loop(0);

  ASSERT_EQ(sink.messages.size(), 2u);
  EXPECT_EQ(sink.messages[0].text, "echo: a");
  EXPECT_EQ(sink.messages[1].text, "echo: b");
}

TEST(CmdChannel, HelpListsBuiltInAndModuleCommands) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  EchoModule echo;
  channel.addModule(&echo);

  send(channel, "Help");
  channel.loop(0);

  ASSERT_EQ(sink.messages.size(), 1u);
  EXPECT_EQ(sink.messages[0].text, "Commands:\nhelp - this list\necho <text> - repeat the text");
}

TEST(CmdChannel, UnknownCommandIsReported) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  EchoModule echo;
  channel.addModule(&echo);

  send(channel, "frobnicate now");
  channel.loop(0);

  ASSERT_EQ(sink.messages.size(), 1u);
  EXPECT_EQ(sink.messages[0].text, "Unknown command 'frobnicate'. Send 'help'.");
}

TEST(CmdChannel, EmptyTextGivesNoAnswer) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);

  send(channel, "   ");
  send(channel, "/");
  channel.loop(0);
  channel.loop(0);

  EXPECT_TRUE(sink.messages.empty());
}

TEST(CmdChannel, OneCommandPerLoopInOrder) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  EchoModule echo;
  channel.addModule(&echo);

  send(channel, "echo 1");
  send(channel, "echo 2");
  send(channel, "echo 3");

  channel.loop(0);
  ASSERT_EQ(sink.messages.size(), 1u);
  channel.loop(0);
  channel.loop(0);
  ASSERT_EQ(sink.messages.size(), 3u);
  EXPECT_EQ(sink.messages[0].text, "echo: 1");
  EXPECT_EQ(sink.messages[2].text, "echo: 3");
}

TEST(CmdChannel, FullQueueDropsCommandAndTellsTheUser) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  EchoModule echo;
  channel.addModule(&echo);

  for (int i = 0; i < cmdch::MAX_PENDING_COMMANDS; i++) {
    EXPECT_TRUE(channel.submit("echo x", 6));
  }
  EXPECT_FALSE(channel.submit("echo dropped", 12));

  channel.loop(0);
  ASSERT_EQ(sink.messages.size(), 2u);
  EXPECT_EQ(sink.messages[0].text, "Busy: a command was dropped, send it again.");
  EXPECT_EQ(sink.messages[1].text, "echo: x");

  for (int i = 0; i < 10; i++) {
    channel.loop(0);
  }
  EXPECT_EQ(sink.messages.size(), 1u + cmdch::MAX_PENDING_COMMANDS);   // the notice is sent once
}

TEST(CmdChannel, QueueWrapsAround) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  EchoModule echo;
  channel.addModule(&echo);

  for (int i = 0; i < 3 * cmdch::MAX_PENDING_COMMANDS; i++) {
    std::string text = "echo " + std::to_string(i);
    ASSERT_TRUE(channel.submit(text.c_str(), text.size()));
    channel.loop(0);
    ASSERT_EQ(sink.messages.back().text, "echo: " + std::to_string(i));
  }
}

TEST(CmdChannel, OverlongCommandIsCutNotOverflowed) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  EchoModule echo;
  channel.addModule(&echo);

  std::string text = "echo " + std::string(400, 'a');
  send(channel, text);
  channel.loop(0);

  EXPECT_EQ(echo.last_args.size(), cmdch::MAX_COMMAND_LEN - 5);
  for (const Message& message : sink.messages) {
    EXPECT_LE(message.text.size(), MAX_LEN);
  }
}

TEST(CmdChannel, AlertIsDeliveredImmediatelyAndMarked) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  EchoModule echo;
  channel.addModule(&echo);

  echo.raise_alert = true;
  channel.loop(1234);

  ASSERT_EQ(sink.messages.size(), 1u);
  EXPECT_EQ(sink.messages[0].text, "ALERT at 1234");
  EXPECT_TRUE(sink.messages[0].is_alert);
}

TEST(CmdChannel, ModuleLimitIsEnforced) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  EchoModule modules[cmdch::MAX_MODULES + 1];

  for (int i = 0; i < cmdch::MAX_MODULES; i++) {
    EXPECT_TRUE(channel.addModule(&modules[i]));
  }
  EXPECT_FALSE(channel.addModule(&modules[cmdch::MAX_MODULES]));
  EXPECT_FALSE(channel.addModule(NULL));
}

TEST(CmdReply, LinesArePackedIntoOneMessage) {
  CaptureSink sink;
  {
    Reply reply(sink, 40);
    reply.line("one");
    reply.line("two");
    reply.printf("three %d", 3);
    EXPECT_TRUE(sink.messages.empty());   // nothing is sent until it is full or done
  }
  ASSERT_EQ(sink.messages.size(), 1u);
  EXPECT_EQ(sink.messages[0].text, "one\ntwo\nthree 3");
}

TEST(CmdReply, NewMessageStartsWhenLineDoesNotFit) {
  CaptureSink sink;
  {
    Reply reply(sink, 20);
    reply.line("0123456789");     // 10
    reply.line("abcdefghi");      // 10 + 1 + 9 = 20, still fits
    reply.line("x");              // would be 22
  }
  ASSERT_EQ(sink.messages.size(), 2u);
  EXPECT_EQ(sink.messages[0].text, "0123456789\nabcdefghi");
  EXPECT_EQ(sink.messages[1].text, "x");
}

TEST(CmdReply, LongLineIsSplitWithoutLosingText) {
  CaptureSink sink;
  std::string long_line(55, 'z');
  {
    Reply reply(sink, 20);
    reply.line("head");
    reply.line(long_line.c_str());
  }
  ASSERT_EQ(sink.messages.size(), 4u);
  EXPECT_EQ(sink.messages[0].text, "head");

  std::string joined;
  for (size_t i = 1; i < sink.messages.size(); i++) {
    EXPECT_LE(sink.messages[i].text.size(), 20u);
    joined += sink.messages[i].text;
  }
  EXPECT_EQ(joined, long_line);
}

TEST(CmdReply, SplitDoesNotCutUtf8Characters) {
  CaptureSink sink;
  std::string text;
  for (int i = 0; i < 12; i++) {
    text += "\xC5\x82";   // 'l with stroke', 2 bytes
  }
  {
    Reply reply(sink, 9);   // odd limit: a naive cut would land inside a character
    reply.line(text.c_str());
  }
  std::string joined;
  for (const Message& message : sink.messages) {
    EXPECT_LE(message.text.size(), 9u);
    EXPECT_EQ(message.text.size() % 2, 0u);
    joined += message.text;
  }
  EXPECT_EQ(joined, text);
}

TEST(CmdReply, MessageLimitIsClampedToBufferSize) {
  CaptureSink sink;
  std::string text(500, 'q');
  {
    Reply reply(sink, 100000);
    reply.line(text.c_str());
  }
  std::string joined;
  for (const Message& message : sink.messages) {
    EXPECT_LE(message.text.size(), cmdch::MAX_MESSAGE_LEN);
    joined += message.text;
  }
  EXPECT_EQ(joined, text);
}

/* ------------------------------ the note about the run ------------------------------ */

namespace {

// A module that has raised a given number of alerts.
class CountingModule : public Module {
public:
  explicit CountingModule(uint32_t alerts) : alerts(alerts) { }
  const char* name() const override { return "counting"; }
  void help(Reply&) override { }
  bool handleCommand(const char*, const char*, Reply&) override { return false; }
  uint32_t alertCount() const override { return alerts; }
  uint32_t alerts;
};

cmdch::RunSummary nightRun() {
  cmdch::RunSummary run;
  run.uptime_secs = 9 * 3600 + 15 * 60 + 40;
  run.heap_min = 47 * 1024 + 500;
  run.stack_min = 4332;
  run.alerts = 3;
  return run;
}

}  // namespace

TEST(CmdChannel, TheAlertsOfAllModulesAreCountedTogether) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  EchoModule echo;   // counts none
  CountingModule drones(2);
  CountingModule attacks(5);
  channel.addModule(&echo);
  channel.addModule(&drones);
  channel.addModule(&attacks);
  EXPECT_EQ(7u, channel.alertCount());
}

namespace {

// A module with a state worth a word in 'status'.
class StatefulModule : public Module {
public:
  explicit StatefulModule(const char* state) : state(state) { }
  const char* name() const override { return "stateful"; }
  void help(Reply&) override { }
  bool handleCommand(const char*, const char*, Reply&) override { return false; }
  bool describeState(char* text, size_t size) const override {
    snprintf(text, size, "%s", state);
    return true;
  }
  const char* state;
};

}  // namespace

TEST(CmdChannel, TheStatesOfTheModulesMakeOneLine) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  char line[64] = "untouched";
  channel.describeStates(line, sizeof(line));
  EXPECT_STREQ("", line) << "no module, nothing to say";

  EchoModule echo;   // says nothing of itself
  StatefulModule detector("det ON");
  StatefulModule guard("guard OFF");
  StatefulModule radio("LoRa ON");
  channel.addModule(&echo);
  channel.addModule(&detector);
  channel.addModule(&guard);
  channel.addModule(&radio);
  channel.describeStates(line, sizeof(line));
  EXPECT_STREQ("det ON, guard OFF, LoRa ON", line);
}

TEST(CmdChannel, AStateThatDoesNotFitIsLeftOutWhole) {
  CaptureSink sink;
  CommandChannel channel(sink, MAX_LEN);
  StatefulModule detector("det ON");
  StatefulModule guard("guard OFF");
  channel.addModule(&detector);
  channel.addModule(&guard);
  char line[12];   // room for the first state and half of the second
  channel.describeStates(line, sizeof(line));
  EXPECT_STREQ("det ON", line);
}

TEST(RunSummary, SurvivesBeingStored) {
  uint8_t blob[cmdch::RUN_SUMMARY_BLOB_SIZE];
  cmdch::encodeRunSummary(nightRun(), blob);
  cmdch::RunSummary back;
  ASSERT_TRUE(cmdch::decodeRunSummary(blob, sizeof(blob), back));
  EXPECT_EQ(9u * 3600 + 15 * 60 + 40, back.uptime_secs);
  EXPECT_EQ(47u * 1024 + 500, back.heap_min);
  EXPECT_EQ(4332u, back.stack_min);
  EXPECT_EQ(3u, back.alerts);
}

TEST(RunSummary, DamagedOrForeignDataIsNotRead) {
  uint8_t blob[cmdch::RUN_SUMMARY_BLOB_SIZE];
  cmdch::encodeRunSummary(nightRun(), blob);
  cmdch::RunSummary back;

  for (size_t i = 0; i < sizeof(blob); i++) {   // any single byte changed
    uint8_t damaged[cmdch::RUN_SUMMARY_BLOB_SIZE];
    memcpy(damaged, blob, sizeof(blob));
    damaged[i] ^= 0x40;
    EXPECT_FALSE(cmdch::decodeRunSummary(damaged, sizeof(damaged), back)) << "byte " << i;
  }
  EXPECT_FALSE(cmdch::decodeRunSummary(blob, sizeof(blob) - 1, back));   // cut short
  uint8_t longer[cmdch::RUN_SUMMARY_BLOB_SIZE + 1] = { 0 };
  memcpy(longer, blob, sizeof(blob));
  EXPECT_FALSE(cmdch::decodeRunSummary(longer, sizeof(longer), back));
  uint8_t nothing[cmdch::RUN_SUMMARY_BLOB_SIZE] = { 0 };
  EXPECT_FALSE(cmdch::decodeRunSummary(nothing, sizeof(nothing), back));
}

TEST(RunSummary, IsToldInOneLine) {
  char text[96];
  cmdch::describePreviousRun(nightRun(), text, sizeof(text));
  EXPECT_STREQ("previous run: at least 9h 15m, heap min 47 k, stack min 4332, alerts 3", text);

  cmdch::RunSummary run = nightRun();
  run.uptime_secs = 5 * 60 + 2;
  run.alerts = 0;
  cmdch::describePreviousRun(run, text, sizeof(text));
  EXPECT_STREQ("previous run: at least 5m, heap min 47 k, stack min 4332, alerts 0", text);

  run.uptime_secs = 3 * 86400 + 2 * 3600 + 5 * 60;
  cmdch::describePreviousRun(run, text, sizeof(text));
  EXPECT_STREQ("previous run: at least 3d 2h 05m, heap min 47 k, stack min 4332, alerts 0", text);

  // the largest figures still fit and stay within the buffer
  run.uptime_secs = run.heap_min = run.stack_min = run.alerts = 0xFFFFFFFFu;
  char small[40];
  cmdch::describePreviousRun(run, small, sizeof(small));
  EXPECT_EQ(strlen(small), sizeof(small) - 1);   // cut off, not written past the end
  char large[120];   // what 'status' gives it
  cmdch::describePreviousRun(run, large, sizeof(large));
  EXPECT_STREQ("previous run: at least 49710d 6h 28m, heap min 4194303 k, stack min 4294967295, alerts 4294967295", large);
}

TEST(RunClock, NotesAfterFiveMinutesAndThenEveryQuarterOfAnHour) {
  cmdch::RunClock clock;
  std::vector<uint32_t> noted_at;   // seconds
  for (uint32_t now = 1000; now <= 60UL * 60UL * 1000UL; now += 250) {
    if (clock.tick(now)) {
      noted_at.push_back(now / 1000);
    }
  }
  ASSERT_EQ(4u, noted_at.size());
  EXPECT_EQ(300u, noted_at[0]);
  EXPECT_EQ(300u + 900u, noted_at[1]);
  EXPECT_EQ(300u + 1800u, noted_at[2]);
  EXPECT_EQ(300u + 2700u, noted_at[3]);
  EXPECT_EQ(3600u, clock.uptimeSecs());
}

TEST(RunClock, CountsOnAcrossTheWrapOfTheMillisecondCounter) {
  cmdch::RunClock clock;
  uint32_t now = 0xFFFFFFFFu - 120000;   // two minutes before the counter starts again at zero
  // (a run that is older than five minutes at its first call notes itself at once)
  EXPECT_TRUE(clock.tick(now));
  uint32_t started_with = clock.uptimeSecs();
  int notes = 0;
  for (int step = 0; step < 4 * 20 * 60; step++) {   // twenty minutes in steps of a quarter second
    now += 250;
    if (clock.tick(now)) {
      notes++;
    }
  }
  EXPECT_EQ(started_with + 20 * 60, clock.uptimeSecs());
  EXPECT_EQ(1, notes);   // a quarter of an hour after the first one
}

TEST(RunClock, ALongPauseOfTheMainLoopGivesOneNote) {
  cmdch::RunClock clock;
  clock.tick(1000);
  EXPECT_TRUE(clock.tick(1000 + 4UL * 3600UL * 1000UL));   // four hours without a pass
  EXPECT_FALSE(clock.tick(1000 + 4UL * 3600UL * 1000UL + 250));
  EXPECT_EQ(4u * 3600 + 1, clock.uptimeSecs());
}

// The firmware shows MODULE_VERSION; the project's version is the VERSION file at its top.
// (The tests run from the project folder.)
TEST(ModuleVersion, IsTheOneInTheVersionFile) {
  std::ifstream version_file("VERSION");
  ASSERT_TRUE(version_file.is_open());
  std::string version;
  std::getline(version_file, version);
  while (!version.empty() && (version.back() == '\r' || version.back() == ' ')) {
    version.pop_back();
  }
  EXPECT_EQ(version, MODULE_VERSION);
}
