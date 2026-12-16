#include <gtest/gtest.h>

#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "../../src/cmd_channel/CommandChannel.h"
#include "../../src/detector/FileLog.h"
#include "../../src/detector/TimeText.h"
#include "../../src/detector/TimeZone.h"
#include "../../src/unit_link/LinkFiles.h"

namespace {

typedef std::vector<uint8_t> Bytes;

uint32_t utc(int year, int month, int day, int hour, int minute) {
  return (uint32_t)det::daysFromCivil(year, month, day) * 86400u + (uint32_t)(hour * 3600 + minute * 60);
}

// The zone is one for the whole firmware: every test leaves it as UTC.
class ZoneTest : public ::testing::Test {
protected:
  void TearDown() override { det::setTimeZone(det::TimeZone()); }
};

class ZoneBlobs : public det::BlobFiles {
public:
  std::map<std::string, Bytes> files;
  bool fail_writes = false;
  size_t read(const char* path, uint8_t* dest, size_t max_len) override {
    auto found = files.find(path);
    if (found == files.end()) {
      return 0;
    }
    size_t len = found->second.size() < max_len ? found->second.size() : max_len;
    memcpy(dest, found->second.data(), len);
    return len;
  }
  bool write(const char* path, const uint8_t* src, size_t len) override {
    if (fail_writes) {
      return false;
    }
    files[path].assign(src, src + len);
    return true;
  }
  bool remove(const char* path) override { return files.erase(path) > 0; }
};

class ZoneClock : public det::TimeSource {
public:
  uint32_t epoch = 0;
  uint32_t epochSeconds() override { return epoch; }
};

class ZoneSink : public cmdch::Sink {
public:
  std::vector<std::string> said;
  void deliver(const char* text, bool) override { said.push_back(text); }
};

struct ZoneRig {
  ZoneBlobs& files;
  std::vector<uint8_t> work;
  det::TimeZoneStore store;
  ZoneClock clock;
  det::TimeZoneModule module;
  ZoneSink sink;
  cmdch::CommandChannel channel;

  explicit ZoneRig(ZoneBlobs& shared_files)
      : files(shared_files), work(det::TIME_ZONE_WORK_SIZE), store(files, work.data(), work.size()),
        module(&store, clock), channel(sink, 154) {
    module.begin();
    channel.addModule(&module);
  }

  std::string run(const std::string& command) {
    size_t before = sink.said.size();
    channel.submit(command.c_str(), command.size());
    channel.loop(1000);
    std::string answer;
    for (size_t i = before; i < sink.said.size(); i++) {
      answer += (answer.empty() ? "" : "\n") + sink.said[i];
    }
    return answer;
  }
};

}  // namespace

TEST_F(ZoneTest, EuSummerTimeBeginsAndEndsAtOneUtcOnTheLastSundays) {
  // 2026: 29 March and 25 October
  EXPECT_FALSE(det::euSummerTime(utc(2026, 3, 29, 0, 59)));
  EXPECT_TRUE(det::euSummerTime(utc(2026, 3, 29, 1, 0)));
  EXPECT_TRUE(det::euSummerTime(utc(2026, 7, 1, 12, 0)));
  EXPECT_TRUE(det::euSummerTime(utc(2026, 10, 25, 0, 59)));
  EXPECT_FALSE(det::euSummerTime(utc(2026, 10, 25, 1, 0)));
  EXPECT_FALSE(det::euSummerTime(utc(2026, 12, 16, 21, 0)));
  // 2027: 28 March and 31 October (the last day of the month is a Sunday)
  EXPECT_FALSE(det::euSummerTime(utc(2027, 3, 28, 0, 59)));
  EXPECT_TRUE(det::euSummerTime(utc(2027, 3, 28, 1, 0)));
  EXPECT_TRUE(det::euSummerTime(utc(2027, 10, 31, 0, 59)));
  EXPECT_FALSE(det::euSummerTime(utc(2027, 10, 31, 1, 0)));
}

TEST_F(ZoneTest, PolandIsOneHourAheadInWinterAndTwoInSummer) {
  det::TimeZone poland;
  poland.offset_minutes = 60;
  poland.eu_summer_time = true;
  det::setTimeZone(poland);
  char text[32];
  det::formatDateTime(det::localTime(utc(2026, 12, 16, 21, 0)), true, text, sizeof(text));
  EXPECT_STREQ(text, "2026-12-16 22:00");
  det::formatZoneAt(utc(2026, 12, 16, 21, 0), text, sizeof(text));
  EXPECT_STREQ(text, "UTC+1");
  det::formatDateTime(det::localTime(utc(2026, 7, 1, 21, 30)), true, text, sizeof(text));
  EXPECT_STREQ(text, "2026-07-01 23:30");
  det::formatZoneAt(utc(2026, 7, 1, 21, 30), text, sizeof(text));
  EXPECT_STREQ(text, "UTC+2");
  // the night of the change in spring: 02:00 local becomes 03:00
  det::formatDateTime(det::localTime(utc(2026, 3, 29, 0, 59)), false, text, sizeof(text));
  EXPECT_STREQ(text, "03-29 01:59:00");
  det::formatDateTime(det::localTime(utc(2026, 3, 29, 1, 0)), false, text, sizeof(text));
  EXPECT_STREQ(text, "03-29 03:00:00");
  det::describeTimeZone(poland, text, sizeof(text));
  EXPECT_STREQ(text, "UTC+1 with EU summer time");
}

TEST_F(ZoneTest, OffsetsAsTheUserTypesThem) {
  int16_t minutes = 1;
  EXPECT_TRUE(det::parseZoneOffset("utc", minutes));
  EXPECT_EQ(minutes, 0);
  EXPECT_TRUE(det::parseZoneOffset("+1", minutes));
  EXPECT_EQ(minutes, 60);
  EXPECT_TRUE(det::parseZoneOffset("1", minutes));
  EXPECT_EQ(minutes, 60);
  EXPECT_TRUE(det::parseZoneOffset("-3:30", minutes));
  EXPECT_EQ(minutes, -210);
  EXPECT_TRUE(det::parseZoneOffset("+5:45", minutes));
  EXPECT_EQ(minutes, 345);
  EXPECT_TRUE(det::parseZoneOffset("+14", minutes));
  EXPECT_TRUE(det::parseZoneOffset("-12", minutes));
  EXPECT_FALSE(det::parseZoneOffset("+15", minutes));
  EXPECT_FALSE(det::parseZoneOffset("-13", minutes));
  EXPECT_FALSE(det::parseZoneOffset("+1:15", minutes));
  EXPECT_FALSE(det::parseZoneOffset("+1:3", minutes));
  EXPECT_FALSE(det::parseZoneOffset("cet", minutes));
  EXPECT_FALSE(det::parseZoneOffset("+", minutes));
  EXPECT_FALSE(det::parseZoneOffset("1h", minutes));
  char text[16];
  det::TimeZone zone;
  zone.offset_minutes = -210;
  det::setTimeZone(zone);
  det::formatZoneAt(0, text, sizeof(text));
  EXPECT_STREQ(text, "UTC-3:30");
}

TEST_F(ZoneTest, TheCommandSetsShowsAndStoresTheZone) {
  ZoneBlobs files;
  {
    ZoneRig rig(files);
    EXPECT_EQ(rig.run("time zone"), "Time zone UTC: the clock is not set");
    rig.clock.epoch = utc(2026, 12, 16, 18, 43);
    EXPECT_EQ(rig.run("time"), "Time zone UTC: now 2026-12-16 18:43 (UTC)");
    EXPECT_EQ(rig.run("Time Zone EU +1"), "Time zone set to UTC+1 with EU summer time: now 2026-12-16 19:43 (UTC+1)");
    EXPECT_EQ(det::timeZone().offset_minutes, 60);
    EXPECT_TRUE(det::timeZone().eu_summer_time);
    EXPECT_EQ(rig.run("time zone +13"), "Time zone set to UTC+13: now 2026-12-17 07:43 (UTC+13)");
    EXPECT_EQ(rig.run("time zone eu +1"), "Time zone set to UTC+1 with EU summer time: now 2026-12-16 19:43 (UTC+1)");
    EXPECT_EQ(rig.run("time zone +1:15").rfind("Usage: time zone", 0), 0u);
    EXPECT_EQ(rig.run("time zone eu").rfind("Usage: time zone", 0), 0u);
    EXPECT_EQ(rig.run("time zone +1 eu").rfind("Usage: time zone", 0), 0u);
    EXPECT_EQ(rig.run("time machine").rfind("Usage: time zone", 0), 0u);
    EXPECT_TRUE(det::timeZone().eu_summer_time);   // a wrong command changes nothing
  }
  det::setTimeZone(det::TimeZone());   // a restart
  ZoneRig after(files);
  EXPECT_EQ(det::timeZone().offset_minutes, 60);
  EXPECT_TRUE(det::timeZone().eu_summer_time);
  EXPECT_EQ(after.run("time zone utc"), "Time zone set to UTC: the clock is not set");
  det::setTimeZone(det::TimeZone());
  ZoneRig again(files);
  EXPECT_EQ(det::timeZone().offset_minutes, 0);
  EXPECT_FALSE(det::timeZone().eu_summer_time);
}

TEST_F(ZoneTest, AStorageErrorIsShownAndTheZoneIsUsedAllTheSame) {
  ZoneBlobs files;
  files.fail_writes = true;
  ZoneRig rig(files);
  EXPECT_EQ(rig.run("time zone +2"), "Time zone set (NOT saved: storage error) to UTC+2: the clock is not set");
  EXPECT_EQ(det::timeZone().offset_minutes, 120);
}

TEST_F(ZoneTest, DamagedOrStrangeStoredZonesAreNotUsed) {
  det::TimeZone zone;
  uint8_t blob[det::TIME_ZONE_BLOB_SIZE] = { 'Z', 0x00, 0x00, 0x04 };   // +1024 minutes
  EXPECT_FALSE(det::decodeTimeZone(blob, sizeof(blob), zone));
  blob[1] = 0x02;
  blob[3] = 0;
  EXPECT_FALSE(det::decodeTimeZone(blob, sizeof(blob), zone));
  det::TimeZone poland;
  poland.offset_minutes = 60;
  poland.eu_summer_time = true;
  det::encodeTimeZone(poland, blob);
  ASSERT_TRUE(det::decodeTimeZone(blob, sizeof(blob), zone));
  EXPECT_EQ(zone.offset_minutes, 60);
  EXPECT_TRUE(zone.eu_summer_time);
}

TEST_F(ZoneTest, TheUnitTakesTheZoneWithThePositionAndTheTime) {
  det::TimeZone poland;
  poland.offset_minutes = 60;
  poland.eu_summer_time = true;
  det::setTimeZone(poland);
  det::Position position = { true, 522297000, 210122000 };
  unitlink::Frame frame;
  memset(&frame, 0, sizeof(frame));
  frame.type = unitlink::MSG_CONTEXT;
  unitlink::encodeContext(position, utc(2026, 12, 16, 21, 0), frame.payload);
  frame.len = unitlink::CONTEXT_SIZE;

  det::setTimeZone(det::TimeZone());   // the unit, before it was told
  unitlink::UnitContext context;
  ASSERT_TRUE(context.take(frame, 5000));
  EXPECT_EQ(det::timeZone().offset_minutes, 60);
  EXPECT_TRUE(det::timeZone().eu_summer_time);
  EXPECT_EQ(context.epochSeconds(), utc(2026, 12, 16, 21, 0));

  // the message of an earlier Heltec, without the zone: the rest is taken, the zone stays
  det::setTimeZone(det::TimeZone());
  frame.len = unitlink::CONTEXT_SIZE_WITHOUT_ZONE;
  ASSERT_TRUE(context.take(frame, 6000));
  EXPECT_EQ(det::timeZone().offset_minutes, 0);
  EXPECT_TRUE(context.ownPosition().valid);
}

namespace {

class ZoneLogFiles : public evlog::LogFiles {
public:
  std::map<std::string, Bytes> files;
  void sizes(const char* const* paths, int count, size_t* dest) override {
    for (int i = 0; i < count; i++) {
      auto found = files.find(paths[i]);
      dest[i] = found == files.end() ? 0 : found->second.size();
    }
  }
  size_t read(const char* path, size_t offset, uint8_t* dest, size_t len) override {
    auto found = files.find(path);
    if (found == files.end() || offset >= found->second.size()) {
      return 0;
    }
    size_t got = found->second.size() - offset < len ? found->second.size() - offset : len;
    memcpy(dest, &found->second[offset], got);
    return got;
  }
  bool append(const char* path, const uint8_t* src, size_t len) override {
    files[path].insert(files[path].end(), src, src + len);
    return true;
  }
  bool remove(const char* path) override { return files.erase(path) > 0; }
};

}  // namespace

TEST_F(ZoneTest, TheLogsShowLocalTimesAndTheDaysAreLocalDays) {
  ZoneLogFiles files;
  ZoneClock clock;
  std::vector<evlog::LogEntryInfo> index(32);
  std::vector<uint8_t> pending(evlog::LOG_PENDING_SIZE);
  std::vector<uint8_t> cache(evlog::LOG_CACHE_SIZE);
  evlog::FileLog log(files, evlog::FileLog::GUARD_PATHS, clock, index.data(), 32, pending.data(), pending.size(),
                     cache.data(), cache.size(), 1);
  log.begin(1000);
  clock.epoch = utc(2026, 12, 16, 23, 30);   // 00:30 on the 17th in Poland
  log.record(evlog::EVENT_NOTE, "Guard ON", 0);
  clock.epoch = utc(2026, 7, 1, 21, 30);     // summer
  log.record(evlog::EVENT_NOTE, "Guard OFF", 0);
  clock.epoch = utc(2026, 12, 17, 12, 0);

  evlog::LogCommands commands(clock);
  commands.addLog("guard", "guard log", "Guard log", log);
  ZoneSink sink;
  cmdch::CommandChannel channel(sink, 154);
  channel.addModule(&commands);
  auto run = [&](const std::string& command) {
    size_t before = sink.said.size();
    channel.submit(command.c_str(), command.size());
    channel.loop(2000);
    std::string answer;
    for (size_t i = before; i < sink.said.size(); i++) {
      answer += (answer.empty() ? "" : "\n") + sink.said[i];
    }
    return answer;
  };

  std::string shown = run("guard log");
  EXPECT_NE(shown.find("times UTC\n07-01 21:30:00 Guard OFF\n12-16 23:30:00 Guard ON"), std::string::npos) << shown;
  EXPECT_NE(run("guard log 2026-12-16").find("Guard ON"), std::string::npos);

  det::TimeZone poland;
  poland.offset_minutes = 60;
  poland.eu_summer_time = true;
  det::setTimeZone(poland);
  shown = run("guard log");
  EXPECT_NE(shown.find("times UTC+1 with EU summer time\n07-01 23:30:00 Guard OFF\n12-17 00:30:00 Guard ON"),
            std::string::npos)
      << shown;
  EXPECT_EQ(run("guard log 2026-12-16"), "No entries on 2026-12-16");
  EXPECT_NE(run("guard log today").find("Guard ON"), std::string::npos);   // the 17th, in Poland
}
