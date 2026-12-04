#include <gtest/gtest.h>

#include <fstream>
#include <string>
#include <vector>

#include "../../src/cmd_channel/CommandChannel.h"
#include "../../src/cmd_channel/ModuleVersion.h"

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
