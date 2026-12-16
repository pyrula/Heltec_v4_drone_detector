#include <gtest/gtest.h>

#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "../../src/cmd_channel/CommandChannel.h"
#include "../../src/detector/DetectorModule.h"
#include "../../src/detector/StatsStore.h"
#include "../../src/detector/TimeText.h"
#include "../../src/detector/FileLog.h"

namespace {

typedef std::vector<uint8_t> Bytes;

const uint32_t DECEMBER_EVENING = 1797454800;   // 2026-12-16 21:00:00 UTC

// Whole files in memory, for det::BlobFiles.
class MemoryBlobs : public det::BlobFiles {
public:
  std::map<std::string, Bytes> files;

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
    files[path].assign(src, src + len);
    return true;
  }
  bool remove(const char* path) override { return files.erase(path) > 0; }
};

class StubClock : public det::TimeSource {
public:
  uint32_t epoch = 0;
  uint32_t epochSeconds() override { return epoch; }
};

class CaptureSink : public cmdch::Sink {
public:
  struct Message {
    std::string text;
    bool is_alert;
  };
  std::vector<Message> messages;
  void deliver(const char* text, bool is_alert) override { messages.push_back({ text, is_alert }); }
};

}  // namespace

/* -------------------------------------- dates as text -------------------------------------- */

TEST(TimeText, DatesAndTimesInUtc) {
  char text[32];
  det::formatDateTime(DECEMBER_EVENING, true, text, sizeof(text));
  EXPECT_STREQ(text, "2026-12-16 21:00");
  det::formatDateTime(DECEMBER_EVENING + 3 * 3600 + 5 * 60 + 9, false, text, sizeof(text));
  EXPECT_STREQ(text, "12-17 00:05:09");
  det::formatDateTime(951782400, true, text, sizeof(text));   // a leap day
  EXPECT_STREQ(text, "2000-02-29 00:00");
  EXPECT_EQ(det::daysFromCivil(1970, 1, 1), 0);
  int year;
  int month;
  int day;
  det::civilFromDays(det::daysFromCivil(2028, 2, 29), year, month, day);
  EXPECT_EQ(year * 10000 + month * 100 + day, 20280229);
}

TEST(TimeText, DaysAsTheUserTypesThem) {
  int32_t day;
  int32_t december_16 = det::daysFromCivil(2026, 12, 16);
  ASSERT_TRUE(det::parseDay("2026-12-16", 0, day));
  EXPECT_EQ(day, december_16);
  EXPECT_FALSE(det::parseDay("12-16", 0, day));   // which year: needs the clock
  ASSERT_TRUE(det::parseDay("12-16", DECEMBER_EVENING, day));
  EXPECT_EQ(day, december_16);
  ASSERT_TRUE(det::parseDay("today", DECEMBER_EVENING, day));
  EXPECT_EQ(day, december_16);
  ASSERT_TRUE(det::parseDay("yesterday", DECEMBER_EVENING, day));
  EXPECT_EQ(day, december_16 - 1);
  EXPECT_FALSE(det::parseDay("today", 0, day));
  EXPECT_FALSE(det::parseDay("2026-02-30", 0, day));
  EXPECT_FALSE(det::parseDay("2026-13-01", 0, day));
  EXPECT_FALSE(det::parseDay("16.12.2026", DECEMBER_EVENING, day));
  EXPECT_FALSE(det::parseDay("", DECEMBER_EVENING, day));
}

/* ------------------------------------ the counters' record ------------------------------------ */

TEST(StatsStore, PartsAreKeptApartAndSurviveAReopen) {
  MemoryBlobs blobs;
  std::vector<uint8_t> work(det::STATS_STORE_WORK_SIZE);
  det::SealedStatsStore store(blobs, work.data(), work.size());
  uint32_t values[3];
  EXPECT_FALSE(store.load(det::STATS_PART_DETECTOR, values, 3));   // nothing yet
  EXPECT_EQ(values[0] + values[1] + values[2], 0u);

  const uint32_t detector[3] = { 7, 0xFFFFFFFF, 123456 };
  const uint32_t guard_part[2] = { 9, 10 };
  ASSERT_TRUE(store.save(det::STATS_PART_DETECTOR, detector, 3));
  ASSERT_TRUE(store.save(det::STATS_PART_GUARD, guard_part, 2));

  det::SealedStatsStore again(blobs, work.data(), work.size());
  ASSERT_TRUE(again.load(det::STATS_PART_DETECTOR, values, 3));
  EXPECT_EQ(values[0], 7u);
  EXPECT_EQ(values[1], 0xFFFFFFFFu);
  EXPECT_EQ(values[2], 123456u);
  ASSERT_TRUE(again.load(det::STATS_PART_GUARD, values, 3));
  EXPECT_EQ(values[0], 9u);
  EXPECT_EQ(values[1], 10u);
  EXPECT_EQ(values[2], 0u);   // a number a later version appended reads as zero
  EXPECT_FALSE(again.damagedDataFound());
}

TEST(StatsStore, BothFilesDamagedMeansAFreshCountAndIsTold) {
  MemoryBlobs blobs;
  std::vector<uint8_t> work(det::STATS_STORE_WORK_SIZE);
  {
    det::SealedStatsStore store(blobs, work.data(), work.size());
    const uint32_t values[1] = { 5 };
    store.save(det::STATS_PART_DETECTOR, values, 1);
    store.save(det::STATS_PART_DETECTOR, values, 1);
  }
  for (auto& file : blobs.files) {
    file.second[20] ^= 0x40;
  }
  det::SealedStatsStore store(blobs, work.data(), work.size());
  uint32_t value;
  EXPECT_FALSE(store.load(det::STATS_PART_DETECTOR, &value, 1));
  EXPECT_TRUE(store.damagedDataFound());
}

TEST(StatsStore, APartOfAnotherFormatIsNotRead) {
  uint8_t part[det::STATS_PART_SIZE] = { 0 };
  uint32_t value = 1;
  EXPECT_FALSE(det::decodeStatsPart(part, &value, 1));
  EXPECT_EQ(value, 0u);
  part[0] = 'X';
  part[1] = 1;
  EXPECT_FALSE(det::decodeStatsPart(part, &value, 1));
}

TEST(CountingStart, FoundOutOnceTheClockIsSet) {
  det::CountingStart start;
  start.begin(10000, 0);
  EXPECT_TRUE(start.pending);
  EXPECT_FALSE(start.settle(20000, 0));
  EXPECT_TRUE(start.settle(70000, DECEMBER_EVENING));
  EXPECT_EQ(start.epoch, DECEMBER_EVENING - 60);
  EXPECT_FALSE(start.settle(80000, DECEMBER_EVENING + 10));   // once
  start.begin(5000, DECEMBER_EVENING);
  EXPECT_FALSE(start.pending);
  EXPECT_EQ(start.epoch, DECEMBER_EVENING);
}

/* ---------------------------------- the detector's counters ---------------------------------- */

namespace {

class CountingBackend : public det::ScanBackend {
public:
  det::ScanCounters counters;
  bool wifi_on = false;
  bool ble_on = false;
  std::deque<det::Frame> frames;

  bool startWifi() override { return wifi_on = true; }
  void stopWifi() override { wifi_on = false; }
  bool startBle() override { return ble_on = true; }
  void stopBle() override { ble_on = false; }
  const char* wifiError() const override { return ""; }
  const char* bleError() const override { return ""; }
  void loop(uint32_t) override { }
  void readCounters(det::ScanCounters& dest) const override { dest = counters; }
  bool pollFrame(det::Frame&) override { return false; }

  // the radio hears this much more
  void hear(uint32_t wifi, uint32_t ble, uint32_t wifi_5ghz = 0) {
    counters.wifi_frames += wifi;
    counters.wifi_beacons += wifi / 2;
    counters.wifi_frames_5ghz += wifi_5ghz;
    counters.ble_adverts += ble;
  }
};

class NoSettings : public det::SettingsStore {
public:
  bool load(det::Settings&) override { return false; }
  bool save(const det::Settings&) override { return true; }
  bool loadIgnoreList(det::IgnoreList&) override { return false; }
  bool saveIgnoreList(const det::IgnoreList&) override { return true; }
};

class NoPosition : public det::PositionSource {
public:
  det::Position ownPosition() override { return det::Position(); }
};

class MemoryStats : public det::StatsStore {
public:
  std::map<int, std::vector<uint32_t>> parts;
  int saves = 0;

  bool load(int part, uint32_t* dest, int count) override {
    memset(dest, 0, sizeof(uint32_t) * (size_t)count);
    auto found = parts.find(part);
    if (found == parts.end()) {
      return false;
    }
    for (int i = 0; i < count && i < (int)found->second.size(); i++) {
      dest[i] = found->second[i];
    }
    return true;
  }
  bool save(int part, const uint32_t* src, int count) override {
    parts[part].assign(src, src + count);
    saves++;
    return true;
  }
};

const uint32_t TEST_SAVE_MILLIS = 60000;

struct DetectorRig {
  CaptureSink sink;
  CountingBackend backend;
  NoSettings settings;
  NoPosition position;
  StubClock clock;
  MemoryStats& stats;
  std::vector<det::Track> tracks;
  det::Tracker tracker;
  det::DetectorModule detector;
  cmdch::CommandChannel channel;
  uint32_t now;

  explicit DetectorRig(MemoryStats& shared_stats, uint32_t epoch = 0)
      : stats(shared_stats), tracks(det::TRACK_CAPACITY), tracker(tracks.data(), det::TRACK_CAPACITY),
        detector(backend, settings, tracker, position, clock), channel(sink, 154), now(1000) {
    clock.epoch = epoch;
    detector.attachStats(stats, TEST_SAVE_MILLIS);
    detector.begin();
    channel.addModule(&detector);
    channel.loop(now);
  }

  std::string run(const std::string& command) {
    size_t before = sink.messages.size();
    channel.submit(command.c_str(), command.size());
    channel.loop(now);
    std::string answer;
    for (size_t i = before; i < sink.messages.size(); i++) {
      if (!sink.messages[i].is_alert) {
        answer += (answer.empty() ? "" : "\n") + sink.messages[i].text;
      }
    }
    return answer;
  }

  void advance(uint32_t millis) {
    for (uint32_t passed = 0; passed < millis; passed += 500) {
      now += 500;
      if (clock.epoch != 0 && now % 1000 == 0) {
        clock.epoch++;
      }
      channel.loop(now);
    }
  }
};

}  // namespace

TEST(DetectorStats, CountsOnlyWhileDetectingAndSurvivesARestart) {
  MemoryStats stats;
  {
    DetectorRig rig(stats);
    rig.backend.hear(500, 500);   // heard before detection started (the guard uses the radio too)
    rig.run("det on");
    rig.backend.hear(1000, 200, 300);
    rig.advance(10000);
    rig.run("det off");
    rig.backend.hear(700, 700);   // after it stopped
  }
  DetectorRig rig(stats);
  std::string totals = rig.run("det stats");
  EXPECT_NE(totals.find("detecting 10s"), std::string::npos) << totals;
  EXPECT_NE(totals.find("totals: wifi 1000 frames (5 GHz 300), ble 200 adverts, rid 0 decoded, 0 rejected, alerts 0"),
            std::string::npos)
      << totals;

  // the status while detecting shows the same totals, going on from there
  rig.run("det on");
  rig.backend.hear(10, 5);
  rig.advance(6000);
  std::string status = rig.run("det");
  // (began in the earlier run while the clock was not set: when, is not known)
  EXPECT_NE(status.find("\ncounting since: not known (clock not set), detecting 16s\nwifi: 1010 frames, 505 beacons"),
            std::string::npos)
      << status;
  EXPECT_NE(status.find("ble: 205 adverts"), std::string::npos) << status;
  // the OFF status stays short
  rig.run("det off");
  EXPECT_EQ(rig.run("det").find("counting"), std::string::npos);
}

TEST(DetectorStats, AResetStartsAFreshCountFromNow) {
  MemoryStats stats;
  DetectorRig rig(stats, DECEMBER_EVENING);
  rig.run("det on");
  rig.backend.hear(100, 100);
  rig.advance(4000);
  EXPECT_EQ(rig.run("det stats reset"), "Detect counters reset");
  rig.backend.hear(3, 4);
  rig.advance(2000);
  std::string totals = rig.run("det stats");
  EXPECT_NE(totals.find("counting since 2026-12-16 21:00 UTC, detecting 2s"), std::string::npos) << totals;
  EXPECT_NE(totals.find("wifi 3 frames, ble 4 adverts"), std::string::npos) << totals;
  EXPECT_EQ(rig.run("det stats now"), "Usage: det stats [reset]");
  // it is written at once, not at the next interval
  EXPECT_EQ(stats.parts[det::STATS_PART_DETECTOR][det::TOTAL_WIFI_FRAMES], 0u);
}

TEST(DetectorStats, WrittenAtTheIntervalAndWhenTheWorkMoves) {
  MemoryStats stats;
  DetectorRig rig(stats);
  rig.run("det on");
  int at_start = stats.saves;
  for (int i = 0; i < 20; i++) {
    rig.backend.hear(50, 10);
    rig.advance(1000);
  }
  EXPECT_EQ(stats.saves, at_start);
  rig.advance(TEST_SAVE_MILLIS);
  EXPECT_EQ(stats.saves, at_start + 1);
  rig.backend.hear(5, 0);
  rig.advance(5000);   // past the next window of the rates
  rig.detector.pause();
  EXPECT_EQ(stats.saves, at_start + 2);
  EXPECT_EQ(stats.parts[det::STATS_PART_DETECTOR][det::TOTAL_WIFI_FRAMES], 1005u);
}

TEST(DetectorStats, ACounterThatWentBackIsANewBaselineNotAHugeJump) {
  MemoryStats stats;
  DetectorRig rig(stats);
  rig.run("det on");
  rig.backend.hear(1000, 0);
  rig.advance(6000);
  rig.backend.counters.wifi_frames = 10;   // the radio side started anew
  rig.advance(6000);
  rig.backend.hear(5, 0);
  rig.advance(6000);
  EXPECT_EQ(rig.detector.total(det::TOTAL_WIFI_FRAMES), 1005u);
}

TEST(DetectorStats, ACountFromBeforeTheClockWasSetIsDatedByTheTimeDetected) {
  MemoryStats stats;
  {
    DetectorRig rig(stats);
    rig.run("det on");
    rig.advance(90000);
    rig.run("det off");
  }
  DetectorRig rig(stats);
  EXPECT_NE(rig.run("det stats").find("counting since: not known (clock not set), detecting 1m 30s"),
            std::string::npos);
  rig.clock.epoch = DECEMBER_EVENING;
  rig.advance(500);
  EXPECT_NE(rig.run("det stats").find("counting since before 2026-12-16 20:58 UTC, detecting 1m 30s"),
            std::string::npos)
      << rig.run("det stats");
  EXPECT_EQ(stats.parts[det::STATS_PART_DETECTOR][det::TOTAL_SINCE_ESTIMATED], 0u);   // not written yet
  rig.advance(TEST_SAVE_MILLIS);
  EXPECT_EQ(stats.parts[det::STATS_PART_DETECTOR][det::TOTAL_SINCE_ESTIMATED], 1u);
}

/* -------------------------------------- the guard's log -------------------------------------- */

namespace {

// Files in memory that can be made to fail.
class MemoryLogFiles : public evlog::LogFiles {
public:
  std::map<std::string, Bytes> files;
  int appends = 0;
  int reads = 0;
  int lookups = 0;   // listings of the file system
  bool can_append = true;

  void sizes(const char* const* paths, int count, size_t* dest) override {
    lookups++;
    for (int i = 0; i < count; i++) {
      auto found = files.find(paths[i]);
      dest[i] = found == files.end() ? 0 : found->second.size();
    }
  }
  size_t read(const char* path, size_t offset, uint8_t* dest, size_t len) override {
    reads++;
    auto found = files.find(path);
    if (found == files.end() || offset >= found->second.size()) {
      return 0;
    }
    size_t got = found->second.size() - offset < len ? found->second.size() - offset : len;
    memcpy(dest, &found->second[offset], got);
    return got;
  }
  bool append(const char* path, const uint8_t* src, size_t len) override {
    if (!can_append) {
      return false;
    }
    appends++;
    Bytes& file = files[path];
    file.insert(file.end(), src, src + len);
    return true;
  }
  bool remove(const char* path) override { return files.erase(path) > 0; }

  size_t total() const {
    size_t sum = 0;
    for (const auto& file : files) {
      sum += file.second.size();
    }
    return sum;
  }
};

// A log as the Heltec has it, with smaller memory where that makes the tests quicker.
struct LogRig {
  MemoryLogFiles& files;
  StubClock clock;
  std::vector<evlog::LogEntryInfo> index;
  std::vector<uint8_t> pending;
  std::vector<uint8_t> cache;
  evlog::FileLog log;
  uint32_t now;

  explicit LogRig(MemoryLogFiles& shared_files, uint16_t run = 0x1234, uint32_t epoch = 0,
                  int index_capacity = evlog::LOG_INDEX_CAPACITY)
      : files(shared_files), index(index_capacity), pending(evlog::LOG_PENDING_SIZE), cache(evlog::LOG_CACHE_SIZE),
        log(files, evlog::FileLog::GUARD_PATHS, clock, index.data(), index_capacity, pending.data(), pending.size(),
            cache.data(), cache.size(), run),
        now(1000) {
    clock.epoch = epoch;
    log.begin(now);
  }

  void advance(uint32_t millis) {
    now += millis;
    if (clock.epoch != 0) {
      clock.epoch += millis / 1000;
    }
    log.tick(now);
  }

  std::string text(int rank) {
    evlog::LogLine line;
    if (!log.readLine(rank, line)) {
      return "<none>";
    }
    return line.damaged ? "<damaged>" : line.text;
  }
};

std::string numberedText(int n) {
  char text[64];
  snprintf(text, sizeof(text), "WIFI ATTACK: test number %05d, deauth flood on somewhere", n);
  return text;
}

}  // namespace

TEST(GuardLog, EntriesAreGatheredAndWrittenALittleLaterInOneGo) {
  MemoryLogFiles files;
  LogRig rig(files, 0x1234, DECEMBER_EVENING);
  rig.log.record(evlog::EVENT_BEGINS, "WIFI ATTACK: one", 0);
  rig.advance(500);
  rig.log.record(evlog::EVENT_OVER, "WIFI ATTACK over: one", 0);
  rig.advance(500);
  EXPECT_EQ(files.appends, 0);
  EXPECT_EQ(rig.log.count(), 2);
  EXPECT_EQ(rig.text(0), "WIFI ATTACK over: one");   // readable before it is written
  rig.advance(evlog::LOG_WRITE_DELAY_MILLIS);
  EXPECT_EQ(files.appends, 1);
  // the next ones wait for the interval since the last write
  rig.log.record(evlog::EVENT_BEGINS, "WIFI ATTACK: two", 0);
  rig.advance(evlog::LOG_WRITE_DELAY_MILLIS + 1000);
  EXPECT_EQ(files.appends, 1);
  rig.advance(evlog::LOG_WRITE_INTERVAL_MILLIS);
  EXPECT_EQ(files.appends, 2);
  EXPECT_EQ(rig.text(0), "WIFI ATTACK: two");
  EXPECT_EQ(rig.text(2), "WIFI ATTACK: one");
}

TEST(GuardLog, SurvivesARestartWithDatesAndKinds) {
  MemoryLogFiles files;
  {
    LogRig rig(files, 0x1111, DECEMBER_EVENING);
    rig.log.record(evlog::EVENT_BEGINS, "WIFI ATTACK: one", 5000);   // began 5 s ago
    rig.log.record(evlog::EVENT_NOTE, "Guard OFF", 0);
    ASSERT_TRUE(rig.log.flush());
  }
  LogRig rig(files, 0x2222);
  ASSERT_EQ(rig.log.count(), 2);
  evlog::LogLine line;
  ASSERT_TRUE(rig.log.readLine(1, line));
  EXPECT_STREQ(line.text, "WIFI ATTACK: one");
  EXPECT_EQ(line.kind, evlog::EVENT_BEGINS);
  EXPECT_EQ(line.epoch, DECEMBER_EVENING - 5);
  ASSERT_TRUE(rig.log.readLine(0, line));
  EXPECT_EQ(line.kind, evlog::EVENT_NOTE);
  // what comes now goes on with the running numbers, after them
  rig.log.record(evlog::EVENT_NOTE, "Guard ON", 0);
  rig.log.flush();
  LogRig again(files, 0x3333);
  EXPECT_EQ(again.log.count(), 3);
  EXPECT_EQ(again.text(0), "Guard ON");
}

TEST(GuardLog, AnEntryWithoutTheClockIsDatedFromItsRun) {
  MemoryLogFiles files;
  {
    LogRig rig(files, 0x0A0A);   // the clock is not set
    rig.advance(100000);
    rig.log.record(evlog::EVENT_BEGINS, "WIFI ATTACK: early", 0);
    EXPECT_EQ(rig.log.dateOf(0), 0u);
    rig.advance(50000);
    rig.clock.epoch = DECEMBER_EVENING;   // the app sets it 50 s later
    EXPECT_EQ(rig.log.dateOf(0), DECEMBER_EVENING - 50);   // from the clock of this run
    rig.log.record(evlog::EVENT_OVER, "WIFI ATTACK over: early", 0);
    rig.log.flush();
  }
  LogRig rig(files, 0x0B0B);   // the next run, without the clock again
  EXPECT_EQ(rig.log.dateOf(1), DECEMBER_EVENING - 50);   // from the dated entry of its run
  EXPECT_EQ(rig.log.dateOf(0), DECEMBER_EVENING);
  rig.log.record(evlog::EVENT_NOTE, "Guard ON", 0);
  EXPECT_EQ(rig.log.dateOf(0), 0u);   // nothing to date it by
}

TEST(GuardLog, WhenFullTheOldestFileGoesAndTheUserIsToldNear95Percent) {
  MemoryLogFiles files;
  LogRig rig(files, 0x1234, DECEMBER_EVENING);
  int n = 0;
  bool told = false;
  int told_at = -1;
  while (!told) {
    rig.log.record(evlog::EVENT_BEGINS, numberedText(n++).c_str(), 0);
    rig.log.tick(rig.now);
    told = rig.log.takeNearlyFull();
    if (told) {
      told_at = n;
    }
    ASSERT_LT(n, 20000);
  }
  EXPECT_GE(rig.log.bytesUsed() * 100, evlog::LOG_LIMIT * evlog::LOG_FULL_PERCENT);
  EXPECT_FALSE(rig.log.takeNearlyFull());   // once
  EXPECT_EQ(rig.log.entriesDropped(), 0u);
  // on until the oldest file has to go
  while (rig.log.entriesDropped() == 0) {
    rig.log.record(evlog::EVENT_BEGINS, numberedText(n++).c_str(), 0);
    rig.log.flush();
    ASSERT_LT(n, 20000);
  }
  EXPECT_LE(files.total(), evlog::LOG_LIMIT);
  EXPECT_LE(files.files.size(), (size_t)evlog::LOG_FILE_COUNT);
  EXPECT_EQ(rig.text(0), numberedText(n - 1));
  EXPECT_LT(rig.log.bytesUsed() * 100, evlog::LOG_LIMIT * evlog::LOG_REARM_PERCENT);
  EXPECT_GT(told_at, 3000);   // about 4000 entries of this length fit
  // and it is told again when it fills up anew
  bool told_again = false;
  for (int i = 0; i < 2000 && !told_again; i++) {
    rig.log.record(evlog::EVENT_BEGINS, numberedText(n++).c_str(), 0);
    rig.log.flush();
    told_again = rig.log.takeNearlyFull();
  }
  EXPECT_TRUE(told_again);

  // after a restart the newest are still the newest, the oldest are gone
  LogRig after(files, 0x5678);
  EXPECT_EQ(after.log.count(), rig.log.count());
  EXPECT_EQ(after.text(0), numberedText(n - 1));
  EXPECT_EQ(after.text(after.log.count() - 1), rig.text(rig.log.count() - 1));
  EXPECT_EQ(after.log.damagedBytes(), 0u);
}

TEST(GuardLog, DamagedBytesAreSkippedAndTheRestIsRead) {
  MemoryLogFiles files;
  {
    LogRig rig(files);
    for (int i = 0; i < 10; i++) {
      rig.log.record(evlog::EVENT_BEGINS, numberedText(i).c_str(), 0);
    }
    rig.log.flush();
  }
  Bytes& file = files.files.begin()->second;
  size_t entry_len = file.size() / 10;
  file[3 * entry_len + 20] ^= 0x01;              // one entry changed
  file.insert(file.begin() + 6 * entry_len, 7, 0xAA);   // garbage between two entries
  file.resize(file.size() - 5);                  // the last one cut short (power cut in a write)
  LogRig rig(files);
  EXPECT_EQ(rig.log.count(), 8);
  EXPECT_GT(rig.log.damagedBytes(), 0u);
  EXPECT_EQ(rig.text(0), numberedText(8));
  EXPECT_EQ(rig.text(7), numberedText(0));
}

TEST(GuardLog, AFailedWriteLosesOnlyWhatWasGathered) {
  MemoryLogFiles files;
  LogRig rig(files);
  rig.log.record(evlog::EVENT_BEGINS, "WIFI ATTACK: kept", 0);
  ASSERT_TRUE(rig.log.flush());
  files.can_append = false;
  rig.log.record(evlog::EVENT_BEGINS, "WIFI ATTACK: lost", 0);
  EXPECT_FALSE(rig.log.flush());
  EXPECT_EQ(rig.log.count(), 1);
  EXPECT_EQ(rig.log.writeFailures(), 1u);
  files.can_append = true;
  rig.log.record(evlog::EVENT_BEGINS, "WIFI ATTACK: later", 0);
  ASSERT_TRUE(rig.log.flush());
  LogRig after(files);
  EXPECT_EQ(after.log.count(), 2);
  EXPECT_EQ(after.text(0), "WIFI ATTACK: later");
}

TEST(GuardLog, ManyEntriesAtOnceAreWrittenWithoutWaiting) {
  MemoryLogFiles files;
  LogRig rig(files);
  for (int i = 0; i < 100; i++) {   // more than the memory for them holds
    rig.log.record(evlog::EVENT_BEGINS, numberedText(i).c_str(), 0);
  }
  EXPECT_GT(files.appends, 0);
  EXPECT_EQ(rig.log.count(), 100);
  EXPECT_EQ(rig.text(99), numberedText(0));
}

TEST(GuardLog, ReadingNewestFirstNeedsFewReadsOfTheFiles) {
  MemoryLogFiles files;
  {
    LogRig rig(files);
    for (int i = 0; i < 200; i++) {
      rig.log.record(evlog::EVENT_BEGINS, numberedText(i).c_str(), 0);
    }
    rig.log.flush();
  }
  LogRig rig(files);
  int before = files.reads;
  for (int rank = 0; rank < 50; rank++) {
    EXPECT_EQ(rig.text(rank), numberedText(199 - rank));
  }
  EXPECT_LE(files.reads - before, 2);
}

TEST(GuardLog, ClearRemovesEverything) {
  MemoryLogFiles files;
  LogRig rig(files);
  rig.log.record(evlog::EVENT_BEGINS, "WIFI ATTACK: one", 0);
  rig.log.flush();
  rig.log.record(evlog::EVENT_OVER, "WIFI ATTACK over: one", 0);
  EXPECT_TRUE(rig.log.clear());
  EXPECT_EQ(rig.log.count(), 0);
  EXPECT_TRUE(files.files.empty());
  rig.advance(evlog::LOG_WRITE_INTERVAL_MILLIS);
  LogRig after(files);
  EXPECT_EQ(after.log.count(), 0);
}

TEST(GuardLog, TheFilesAreFoundInOneLookAtTheFileSystem) {
  MemoryLogFiles files;
  LogRig rig(files);
  EXPECT_EQ(files.lookups, 1);
  EXPECT_EQ(files.reads, 0);   // none there: nothing read
}

/* ------------------------------------ "guard log" commands ------------------------------------ */

namespace {

struct LogCommandRig : LogRig {
  CaptureSink sink;
  evlog::LogCommands module;
  cmdch::CommandChannel channel;

  explicit LogCommandRig(MemoryLogFiles& shared_files, uint32_t epoch = DECEMBER_EVENING)
      : LogRig(shared_files, 0x4242, epoch), module(clock), channel(sink, 154) {
    module.addLog("guard", "guard log", "Guard log", log);
    channel.addModule(&module);
  }

  std::string run(const std::string& command) {
    size_t before = sink.messages.size();
    channel.submit(command.c_str(), command.size());
    channel.loop(now);
    std::string answer;
    for (size_t i = before; i < sink.messages.size(); i++) {
      if (!sink.messages[i].is_alert) {
        answer += (answer.empty() ? "" : "\n") + sink.messages[i].text;
      }
    }
    return answer;
  }
};

}  // namespace

TEST(GuardLogCommands, ShowsTheNewestFiveAndHowManyThereAre) {
  MemoryLogFiles files;
  LogCommandRig rig(files);
  EXPECT_EQ(rig.run("guard log"), "guard log: 0 entries, 0 of 512 kB (0%), times UTC\nNo entries yet");
  for (int i = 0; i < 8; i++) {
    rig.log.record(evlog::EVENT_BEGINS, numberedText(i).c_str(), 0);
    rig.advance(60000);
  }
  std::string shown = rig.run("guard log");
  EXPECT_EQ(shown.find("guard log: 8 entries, 1 of 512 kB (0%), times UTC\n12-16 21:07:00 " + numberedText(7)), 0u)
      << shown;
  EXPECT_NE(shown.find("12-16 21:03:00 " + numberedText(3) + "\n+3 older: 'guard log <n>' (up to 50) or 'guard log <day>'"),
            std::string::npos)
      << shown;
  shown = rig.run("guard log 2");
  EXPECT_NE(shown.find(numberedText(6) + "\n+6 older"), std::string::npos) << shown;
  shown = rig.run("Guard LOG 500");   // at most 50, and all there are
  EXPECT_NE(shown.find(numberedText(0)), std::string::npos);
  EXPECT_EQ(shown.find("older"), std::string::npos);
}

TEST(GuardLogCommands, TheEntriesOfADay) {
  MemoryLogFiles files;
  LogCommandRig rig(files);
  rig.log.record(evlog::EVENT_BEGINS, "WIFI ATTACK: on the 16th", 0);
  rig.advance(4 * 3600 * 1000);   // past midnight
  rig.log.record(evlog::EVENT_BEGINS, "WIFI ATTACK: on the 17th", 0);
  std::string shown = rig.run("guard log 2026-12-16");
  EXPECT_NE(shown.find("12-16 21:00:00 WIFI ATTACK: on the 16th"), std::string::npos) << shown;
  EXPECT_EQ(shown.find("17th"), std::string::npos);
  EXPECT_NE(rig.run("guard log today").find("17th"), std::string::npos);
  EXPECT_NE(rig.run("guard log yesterday").find("16th"), std::string::npos);
  EXPECT_NE(rig.run("guard log 12-17").find("17th"), std::string::npos);
  EXPECT_EQ(rig.run("guard log 2026-12-01"), "No entries on 2026-12-01 (UTC)");
  EXPECT_EQ(rig.run("guard log soon").find("Usage: guard log"), 0u);
}

TEST(GuardLogCommands, AnEntryWithoutADateSaysHowLongAfterTheStart) {
  MemoryLogFiles files;
  LogCommandRig rig(files, 0);
  rig.advance(125000);
  rig.log.record(evlog::EVENT_NOTE, "Guard started after reboot", 0);
  EXPECT_NE(rig.run("guard log").find("[clock not set, up 2m 06s] Guard started after reboot"), std::string::npos)
      << rig.run("guard log");
  EXPECT_EQ(rig.run("guard log today").find("Usage"), 0u);   // which day it is: not known
}

TEST(GuardLogCommands, ClearAndTheOtherGuardCommandsAreLeftAlone) {
  MemoryLogFiles files;
  LogCommandRig rig(files);
  rig.log.record(evlog::EVENT_BEGINS, "WIFI ATTACK: one", 0);
  EXPECT_EQ(rig.run("guard log clear"), "Guard log cleared: 1 entries removed");
  EXPECT_EQ(rig.log.count(), 0);
  // not this module's: the channel says so, as it would for any unknown command
  EXPECT_EQ(rig.run("guard on").find("Unknown command"), 0u);
  EXPECT_EQ(rig.run("guardlog").find("Unknown command"), 0u);
}

TEST(GuardLogCommands, NearlyFullIsAnAlert) {
  MemoryLogFiles files;
  LogCommandRig rig(files);
  int n = 0;
  while (rig.log.bytesUsed() * 100 < evlog::LOG_LIMIT * evlog::LOG_FULL_PERCENT) {
    rig.log.record(evlog::EVENT_BEGINS, numberedText(n++).c_str(), 0);
    rig.log.flush();
  }
  rig.channel.loop(rig.now);
  ASSERT_FALSE(rig.sink.messages.empty());
  const CaptureSink::Message& alert = rig.sink.messages.back();
  EXPECT_TRUE(alert.is_alert);
  EXPECT_EQ(alert.text.find("Guard log 95% full (486 of 512 kB): the oldest entries will be removed"), 0u)
      << alert.text;
}


TEST(LogCommands, EachCommandWordHasItsOwnLog) {
  MemoryLogFiles files;
  StubClock clock;
  clock.epoch = DECEMBER_EVENING;
  std::vector<evlog::LogEntryInfo> index_a(64);
  std::vector<evlog::LogEntryInfo> index_b(64);
  std::vector<uint8_t> pending_a(evlog::LOG_PENDING_SIZE);
  std::vector<uint8_t> pending_b(evlog::LOG_PENDING_SIZE);
  std::vector<uint8_t> cache_a(evlog::LOG_CACHE_SIZE);
  std::vector<uint8_t> cache_b(evlog::LOG_CACHE_SIZE);
  evlog::FileLog detector_log(files, evlog::FileLog::DETECTOR_PATHS, clock, index_a.data(), 64, pending_a.data(),
                              pending_a.size(), cache_a.data(), cache_a.size(), 1);
  evlog::FileLog guard_log(files, evlog::FileLog::GUARD_PATHS, clock, index_b.data(), 64, pending_b.data(),
                           pending_b.size(), cache_b.data(), cache_b.size(), 1);
  detector_log.begin(1000);
  guard_log.begin(1000);
  evlog::LogCommands commands(clock);
  ASSERT_TRUE(commands.addLog("det", "det log", "Detect log", detector_log));
  ASSERT_TRUE(commands.addLog("guard", "guard log", "Guard log", guard_log));
  CaptureSink sink;
  cmdch::CommandChannel channel(sink, 154);
  channel.addModule(&commands);
  auto run = [&](const std::string& command) {
    size_t before = sink.messages.size();
    channel.submit(command.c_str(), command.size());
    channel.loop(2000);
    std::string answer;
    for (size_t i = before; i < sink.messages.size(); i++) {
      answer += (answer.empty() ? "" : "\n") + sink.messages[i].text;
    }
    return answer;
  };

  detector_log.record(evlog::EVENT_BEGINS, "DRONE TEST-ONE (RID BLE) rssi -60\ndrone 52.22970,21.01220", 0);
  guard_log.record(evlog::EVENT_NOTE, "Guard ON", 0);
  std::string det = run("det log");
  EXPECT_EQ(det.rfind("det log: 1 entries", 0), 0u) << det;
  EXPECT_NE(det.find("12-16 21:00:00 DRONE TEST-ONE (RID BLE) rssi -60\ndrone 52.22970,21.01220"), std::string::npos)
      << det;
  EXPECT_EQ(det.find("Guard ON"), std::string::npos);
  EXPECT_NE(run("guard log").find("Guard ON"), std::string::npos);
  for (int i = 0; i < 60; i++) {
    detector_log.record(evlog::EVENT_NOTE, "Detect ON", 0);
  }
  std::string all = run("det log all");   // as many as one answer takes
  EXPECT_NE(all.find("+11 older: 'det log <n>' (up to 50) or 'det log <day>'"), std::string::npos) << all;
  EXPECT_EQ(run("det log clear"), "Detect log cleared: 61 entries removed");
  EXPECT_EQ(guard_log.count(), 1);
  // the modules' own commands are not taken
  EXPECT_EQ(run("det on").find("Unknown command"), 0u);
  EXPECT_FALSE(commands.addLog("x", "x log", "X log", guard_log));   // two at the most
  // the files are apart
  detector_log.record(evlog::EVENT_NOTE, "Detect OFF", 0);
  detector_log.flush();
  guard_log.flush();
  EXPECT_EQ(files.files.count("/glog0"), 1u);
  EXPECT_EQ(files.files.count("/dlog0"), 1u);
}

TEST(LogCommands, AnEntryOfSeveralLinesIsSplitBetweenItsLines) {
  MemoryLogFiles files;
  LogCommandRig rig(files);
  std::string alert = "DRONE TEST-HELTEC-0001 (RID WiFi) rssi -54\n"
                      "drone 52.23105,21.01232 height 60 m, 8.0 m/s\n"
                      "21.0 km SE (155\xC2\xB0) of you | takeoff 21.2 km SE (155\xC2\xB0)";
  rig.log.record(evlog::EVENT_BEGINS, alert.c_str(), 0);
  rig.run("guard log");
  for (const CaptureSink::Message& message : rig.sink.messages) {
    EXPECT_LE(message.text.size(), 154u);
    EXPECT_NE(message.text.front(), '\xB0') << message.text;   // no character cut in two
  }
  std::string all;
  for (const CaptureSink::Message& message : rig.sink.messages) {
    all += message.text + "\n";
  }
  EXPECT_NE(all.find("12-16 21:00:00 DRONE TEST-HELTEC-0001 (RID WiFi) rssi -54\n"), std::string::npos) << all;
  EXPECT_NE(all.find("21.0 km SE (155\xC2\xB0) of you | takeoff 21.2 km SE (155\xC2\xB0)\n"), std::string::npos) << all;
}
