#include <gtest/gtest.h>

#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "../../src/detector/SealedStore.h"

using det::SealedStore;

namespace {

typedef std::vector<uint8_t> Bytes;

// A file system in memory that can lose power in the middle of a write.
class FakeFiles : public det::BlobFiles {
public:
  std::map<std::string, Bytes> files;

  // Power failure: the write with this number (counting from 0) stops after
  // 'partial_len' bytes. Nothing works after that until the next "start".
  int fail_at_write = -1;
  size_t partial_len = 0;
  // How a file is rewritten: emptied first (false), or overwritten in place, so that
  // an interrupted write leaves the rest of the old content behind (true).
  bool in_place = false;
  bool dead = false;
  int writes = 0;
  int reads = 0;
  int removes = 0;

  bool refuse_writes = false;   // storage full or broken: write() reports failure
  bool corrupt_writes = false;  // storage that stores something else than it was given

  size_t read(const char* path, uint8_t* dest, size_t max_len) override {
    reads++;
    auto found = files.find(path);
    if (dead || found == files.end()) {
      return 0;
    }
    size_t len = found->second.size() < max_len ? found->second.size() : max_len;
    if (len > 0) {
      memcpy(dest, found->second.data(), len);
    }
    return len;
  }

  bool write(const char* path, const uint8_t* src, size_t len) override {
    if (dead) {
      return false;
    }
    if (writes++ == fail_at_write) {
      dead = true;
      size_t kept = partial_len < len ? partial_len : len;
      Bytes result(src, src + kept);
      const Bytes& old = files[path];
      if (in_place && old.size() > kept) {
        result.insert(result.end(), old.begin() + (long)kept, old.end());
      }
      files[path] = result;
      return false;
    }
    if (refuse_writes) {
      return false;
    }
    files[path] = Bytes(src, src + len);
    if (corrupt_writes && len > 0) {
      files[path][len / 2] ^= 0x10;
    }
    return true;
  }

  bool remove(const char* path) override {
    removes++;
    return !dead && files.erase(path) > 0;
  }
};

// One start of the firmware: a store with its work memory on top of the given files.
struct Boot {
  uint8_t work[det::STORE_WORK_SIZE];
  SealedStore store;

  explicit Boot(FakeFiles& files) : store(files, work, sizeof(work)) { }
};

det::Settings makeSettings(uint16_t update_secs, bool autostart) {
  det::Settings settings;
  settings.autostart = autostart;
  settings.wifi_enabled = true;
  settings.ble_enabled = !autostart;
  settings.update_secs = update_secs;
  settings.possible_enabled = autostart;
  return settings;
}

bool sameSettings(const det::Settings& a, const det::Settings& b) {
  return a.autostart == b.autostart && a.wifi_enabled == b.wifi_enabled && a.ble_enabled == b.ble_enabled &&
         a.update_secs == b.update_secs && a.possible_enabled == b.possible_enabled;
}

det::IgnoreList makeIgnoreList(int count, char tag) {
  det::IgnoreList list;
  list.count = (uint8_t)count;
  for (int i = 0; i < det::IGNORE_CAPACITY; i++) {
    memset(&list.entries[i], 0, sizeof(list.entries[i]));
  }
  for (int i = 0; i < count; i++) {
    for (int b = 0; b < 6; b++) {
      list.entries[i].address[b] = (uint8_t)(tag + i * 7 + b);
    }
    snprintf(list.entries[i].name, sizeof(list.entries[i].name), "TELLO-%c%02d", tag, i);
  }
  return list;
}

bool sameIgnoreList(const det::IgnoreList& a, const det::IgnoreList& b) {
  if (a.count != b.count) {
    return false;
  }
  for (int i = 0; i < a.count; i++) {
    if (memcmp(a.entries[i].address, b.entries[i].address, 6) != 0 || strcmp(a.entries[i].name, b.entries[i].name) != 0) {
      return false;
    }
  }
  return true;
}

// A detection log as firmware up to 0.9.0 kept it, with 'entries' detections (4 + 56 bytes each).
Bytes makeLog(int entries, char tag) {
  Bytes log(4 + (size_t)entries * 56, 0);
  log[0] = 'D';
  log[1] = 'L';
  log[2] = 1;
  log[3] = (uint8_t)entries;
  for (int i = 0; i < entries; i++) {
    uint8_t* record = &log[4 + (size_t)i * 56];
    record[8] = (uint8_t)(i + 1);
    snprintf((char*)&record[16], 40, "DRONE-%c-%03d", tag, i);
  }
  return log;
}

// Everything the store holds, as one value to compare.
struct Content {
  bool has_settings;
  det::Settings settings;
  bool has_list;
  det::IgnoreList list;

  bool operator==(const Content& other) const {
    return has_settings == other.has_settings && (!has_settings || sameSettings(settings, other.settings)) &&
           has_list == other.has_list && (!has_list || sameIgnoreList(list, other.list));
  }
};

Content readAll(SealedStore& store) {
  Content content;
  content.has_settings = store.load(content.settings);
  content.has_list = store.loadIgnoreList(content.list);
  return content;
}

Content readAfterRestart(FakeFiles& files) {
  files.dead = false;
  files.fail_at_write = -1;
  Boot run(files);
  return readAll(run.store);
}

void putOldFiles(FakeFiles& files, const det::Settings& settings, const det::IgnoreList& list, const Bytes& log) {
  Bytes settings_blob(det::SETTINGS_BLOB_SIZE);
  det::encodeSettings(settings, settings_blob.data());
  files.files[SealedStore::OLD_SETTINGS_PATH] = settings_blob;
  Bytes ignore_blob(det::IGNORE_BLOB_SIZE);
  det::encodeIgnoreList(list, ignore_blob.data());
  files.files[SealedStore::OLD_IGNORE_PATH] = ignore_blob;
  files.files[SealedStore::OLD_LOG_PATH] = log;
}

}  // namespace

/* ------------------------------------ checksum ------------------------------------ */

TEST(SealedStoreCrc, MatchesTheStandardCheckValue) {
  const char* text = "123456789";
  EXPECT_EQ(det::crc32((const uint8_t*)text, 9), 0xCBF43926u);
  EXPECT_EQ(det::crc32(NULL, 0), 0u);
  // in two pieces
  EXPECT_EQ(det::crc32((const uint8_t*)text + 4, 5, det::crc32((const uint8_t*)text, 4)), 0xCBF43926u);
}

TEST(SealedStoreRecord, EveryDamagedBitAndEveryCutIsNoticed) {
  FakeFiles files;
  Boot run(files);
  ASSERT_TRUE(run.store.save(makeSettings(120, true)));
  const Bytes record = files.files[SealedStore::SLOT_PATHS[1]];   // slot 0 got the first, empty record
  ASSERT_EQ(record.size(), det::STORE_RECORD_SIZE);

  uint32_t sequence = 0;
  ASSERT_TRUE(det::storeRecordValid(record.data(), record.size(), sequence));
  EXPECT_EQ(sequence, 2u);

  for (size_t bit = 0; bit < record.size() * 8; bit++) {
    Bytes damaged = record;
    damaged[bit / 8] ^= (uint8_t)(1u << (bit % 8));
    ASSERT_FALSE(det::storeRecordValid(damaged.data(), damaged.size(), sequence)) << "bit " << bit;
  }
  for (size_t len = 0; len < record.size(); len++) {
    ASSERT_FALSE(det::storeRecordValid(record.data(), len, sequence)) << "length " << len;
  }
  Bytes longer = record;
  longer.push_back(0);
  EXPECT_FALSE(det::storeRecordValid(longer.data(), longer.size(), sequence));
}

TEST(SealedRecord, ContentCanGrowInALaterVersionWithoutLosingWhatIsStored) {
  FakeFiles files;
  {
    uint8_t work[2 * (det::SEALED_HEADER_SIZE + 10)];
    det::SealedRecord record(files, "/x.a", "/x.b", work, sizeof(work), 10);
    ASSERT_EQ(record.load(), det::SEALED_NOTHING);
    memcpy(record.content(), "ABCDEFGHIJ", 10);
    ASSERT_TRUE(record.commit());
  }
  // later firmware keeps 30 bytes in the same record
  uint8_t work[2 * (det::SEALED_HEADER_SIZE + 30)];
  det::SealedRecord record(files, "/x.a", "/x.b", work, sizeof(work), 30);
  ASSERT_EQ(record.load(), det::SEALED_LOADED);
  EXPECT_EQ(memcmp(record.content(), "ABCDEFGHIJ", 10), 0);
  for (int i = 10; i < 30; i++) {
    EXPECT_EQ(record.content()[i], 0) << "byte " << i;
  }
  record.content()[29] = 'Z';
  ASSERT_TRUE(record.commit());

  uint8_t work_again[2 * (det::SEALED_HEADER_SIZE + 30)];
  det::SealedRecord again(files, "/x.a", "/x.b", work_again, sizeof(work_again), 30);
  ASSERT_EQ(again.load(), det::SEALED_LOADED);
  EXPECT_EQ(memcmp(again.content(), "ABCDEFGHIJ", 10), 0);
  EXPECT_EQ(again.content()[29], 'Z');
}

TEST(SealedRecord, SaysWhetherThereWasNothingOrDamage) {
  FakeFiles files;
  uint8_t work[2 * (det::SEALED_HEADER_SIZE + 10)];
  {
    det::SealedRecord record(files, "/x.a", "/x.b", work, sizeof(work), 10);
    EXPECT_EQ(record.load(), det::SEALED_NOTHING);
    EXPECT_EQ(record.load(), det::SEALED_NOTHING);   // asked again: the same answer
    ASSERT_TRUE(record.commit());
  }
  files.files["/x.a"][det::SEALED_HEADER_SIZE] ^= 0x04;
  det::SealedRecord record(files, "/x.a", "/x.b", work, sizeof(work), 10);
  EXPECT_EQ(record.load(), det::SEALED_DAMAGED);
  for (int i = 0; i < 10; i++) {
    EXPECT_EQ(record.content()[i], 0);
  }
}

TEST(SealedRecord, WithoutEnoughMemoryItIsUnusable) {
  FakeFiles files;
  uint8_t work[8];
  det::SealedRecord record(files, "/x.a", "/x.b", work, sizeof(work), 10);
  EXPECT_FALSE(record.usable());
  EXPECT_EQ(record.content(), nullptr);
  EXPECT_FALSE(record.commit());
  EXPECT_TRUE(files.files.empty());
}

/* ---------------------------------- normal operation ---------------------------------- */

TEST(SealedStore, NothingStoredLoadsNothing) {
  FakeFiles files;
  Boot run(files);
  det::Settings settings = makeSettings(77, true);
  det::Settings untouched = settings;
  EXPECT_FALSE(run.store.load(settings));
  EXPECT_TRUE(sameSettings(settings, untouched));
  det::IgnoreList list;
  EXPECT_FALSE(run.store.loadIgnoreList(list));
  EXPECT_FALSE(run.store.damagedDataFound());
}

TEST(SealedStore, SavesAndLoadsBothParts) {
  FakeFiles files;
  det::Settings settings = makeSettings(120, true);
  det::IgnoreList list = makeIgnoreList(3, 'A');
  {
    Boot run(files);
    ASSERT_TRUE(run.store.save(settings));
    ASSERT_TRUE(run.store.saveIgnoreList(list));
  }
  // exactly the two files, both of the fixed size
  ASSERT_EQ(files.files.size(), 2u);
  EXPECT_EQ(files.files[SealedStore::SLOT_PATHS[0]].size(), det::STORE_RECORD_SIZE);
  EXPECT_EQ(files.files[SealedStore::SLOT_PATHS[1]].size(), det::STORE_RECORD_SIZE);

  Boot after_restart(files);
  Content content = readAll(after_restart.store);
  ASSERT_TRUE(content.has_settings);
  ASSERT_TRUE(content.has_list);
  EXPECT_TRUE(sameSettings(content.settings, settings));
  EXPECT_TRUE(sameIgnoreList(content.list, list));
  EXPECT_FALSE(after_restart.store.damagedDataFound());
}

// Version 0.9.0 and earlier kept the detection log in the record, right after the ignore list.
// A record of theirs is read as it is, and its log is wiped once.
TEST(SealedStore, TheDetectionLogOfEarlierFirmwareIsWipedAndTheSettingsStay) {
  FakeFiles files;
  det::Settings settings = makeSettings(120, true);
  det::IgnoreList list = makeIgnoreList(2, 'W');
  {
    Boot run(files);
    ASSERT_TRUE(run.store.save(settings));
    ASSERT_TRUE(run.store.saveIgnoreList(list));
  }
  // what 0.9.0 wrote: the same record with the log part set (flag 0x04, its length, its entries)
  Bytes log = makeLog(5, 'O');
  for (const char* path : SealedStore::SLOT_PATHS) {
    Bytes& record = files.files[path];
    uint8_t* content = &record[det::STORE_HEADER_SIZE];
    size_t log_offset = 2 + det::SETTINGS_BLOB_SIZE + det::IGNORE_BLOB_SIZE;
    content[0] |= 0x04;
    content[log_offset] = (uint8_t)(log.size() & 0xFF);
    content[log_offset + 1] = (uint8_t)(log.size() >> 8);
    memcpy(&content[log_offset + 2], log.data(), log.size());
    // sealed anew, as the earlier firmware would have
    uint32_t sequence = record[4] | (record[5] << 8) | (record[6] << 16) | ((uint32_t)record[7] << 24);
    uint32_t crc = det::crc32(&record[2], 6);
    crc = det::crc32(&record[det::STORE_HEADER_SIZE], det::STORE_CONTENT_SIZE, crc);
    record[8] = (uint8_t)crc;
    record[9] = (uint8_t)(crc >> 8);
    record[10] = (uint8_t)(crc >> 16);
    record[11] = (uint8_t)(crc >> 24);
    (void)sequence;
  }
  {
    Boot run(files);
    Content content = readAll(run.store);
    ASSERT_TRUE(content.has_settings);
    EXPECT_TRUE(sameSettings(content.settings, settings));
    EXPECT_TRUE(sameIgnoreList(content.list, list));
    EXPECT_FALSE(run.store.damagedDataFound());
  }
  // the latest record no longer holds a byte of it
  uint32_t sequence_a = 0;
  uint32_t sequence_b = 0;
  const Bytes& a = files.files[SealedStore::SLOT_PATHS[0]];
  const Bytes& b = files.files[SealedStore::SLOT_PATHS[1]];
  bool valid_a = det::storeRecordValid(a.data(), a.size(), sequence_a);
  bool valid_b = det::storeRecordValid(b.data(), b.size(), sequence_b);
  ASSERT_TRUE(valid_a || valid_b);
  const Bytes& latest = valid_b && (!valid_a || (int32_t)(sequence_b - sequence_a) > 0) ? b : a;
  const uint8_t* content = &latest[det::STORE_HEADER_SIZE];
  EXPECT_EQ(content[0] & 0x04, 0);
  size_t log_offset = 2 + det::SETTINGS_BLOB_SIZE + det::IGNORE_BLOB_SIZE;
  for (size_t i = log_offset; i < det::STORE_CONTENT_SIZE; i++) {
    ASSERT_EQ(content[i], 0) << "at " << i;
  }
}

TEST(SealedStore, SavesAlternateBetweenTheTwoFiles) {
  FakeFiles files;
  Boot run(files);
  ASSERT_TRUE(run.store.save(makeSettings(100, true)));
  Bytes a_before = files.files[SealedStore::SLOT_PATHS[0]];
  Bytes b_before = files.files[SealedStore::SLOT_PATHS[1]];

  ASSERT_TRUE(run.store.save(makeSettings(200, true)));   // goes to the file with the older record
  bool a_changed = files.files[SealedStore::SLOT_PATHS[0]] != a_before;
  bool b_changed = files.files[SealedStore::SLOT_PATHS[1]] != b_before;
  EXPECT_NE(a_changed, b_changed);

  ASSERT_TRUE(run.store.save(makeSettings(300, true)));   // and now to the other one
  if (a_changed) {
    EXPECT_NE(files.files[SealedStore::SLOT_PATHS[1]], b_before);
  } else {
    EXPECT_NE(files.files[SealedStore::SLOT_PATHS[0]], a_before);
  }
  Content content = readAfterRestart(files);
  EXPECT_EQ(content.settings.update_secs, 300);
}

TEST(SealedStore, ASaveCostsOneWriteAndLoadingLaterCostsNothing) {
  FakeFiles files;
  Boot run(files);
  det::Settings settings;
  run.store.load(settings);              // first use: reads the files
  int writes_before = files.writes;
  int reads_before = files.reads;

  ASSERT_TRUE(run.store.save(makeSettings(100, true)));
  EXPECT_EQ(files.writes - writes_before, 1);
  EXPECT_EQ(files.reads - reads_before, 1);   // the read-back
  EXPECT_EQ(files.removes, 0);

  reads_before = files.reads;
  det::IgnoreList list;
  run.store.load(settings);
  run.store.loadIgnoreList(list);
  EXPECT_EQ(files.reads, reads_before);
}

TEST(SealedStore, TakesOverTheFilesOfEarlierFirmware) {
  FakeFiles files;
  det::Settings old_settings = makeSettings(60, true);
  det::IgnoreList old_list = makeIgnoreList(2, 'L');
  Bytes old_log = makeLog(5, 'L');
  putOldFiles(files, old_settings, old_list, old_log);

  {
    Boot run(files);
    Content content = readAll(run.store);
    ASSERT_TRUE(content.has_settings);
    ASSERT_TRUE(content.has_list);
    EXPECT_TRUE(sameSettings(content.settings, old_settings));
    EXPECT_TRUE(sameIgnoreList(content.list, old_list));
    EXPECT_FALSE(run.store.damagedDataFound());
  }
  // taken over into the new file at once (all but the old log), and the old files are gone
  EXPECT_EQ(files.files.count(SealedStore::OLD_SETTINGS_PATH), 0u);
  EXPECT_EQ(files.files.count(SealedStore::OLD_IGNORE_PATH), 0u);
  EXPECT_EQ(files.files.count(SealedStore::OLD_LOG_PATH), 0u);
  ASSERT_EQ(files.files.size(), 1u);

  Content again = readAfterRestart(files);
  EXPECT_TRUE(sameSettings(again.settings, old_settings));
}

TEST(SealedStore, OldFilesOfTheWrongSizeAreLeftOut) {
  FakeFiles files;
  files.files[SealedStore::OLD_SETTINGS_PATH] = Bytes(det::SETTINGS_BLOB_SIZE + 10, 0x44);   // not the old format
  files.files[SealedStore::OLD_LOG_PATH] = makeLog(3, 'K');
  Boot run(files);
  Content content = readAll(run.store);
  EXPECT_FALSE(content.has_settings);
  EXPECT_FALSE(content.has_list);
}

TEST(SealedStore, PowerCutWhileTakingOverOldFilesLosesNothing) {
  det::Settings old_settings = makeSettings(60, true);
  det::IgnoreList old_list = makeIgnoreList(2, 'L');
  Bytes old_log = makeLog(5, 'L');
  for (size_t partial_len = 0; partial_len <= det::STORE_RECORD_SIZE; partial_len += 61) {
    FakeFiles files;
    putOldFiles(files, old_settings, old_list, old_log);
    files.fail_at_write = 0;
    files.partial_len = partial_len;
    {
      Boot run(files);
      det::Settings ignored;
      run.store.load(ignored);
    }
    files.dead = false;
    files.fail_at_write = -1;
    Boot after(files);
    Content content = readAll(after.store);
    ASSERT_TRUE(content.has_settings) << "cut after " << partial_len << " bytes";
    EXPECT_TRUE(sameSettings(content.settings, old_settings));
    EXPECT_TRUE(sameIgnoreList(content.list, old_list));
    EXPECT_FALSE(after.store.damagedDataFound());
  }
}

/* -------------------------------------- damage -------------------------------------- */

TEST(SealedStore, ADamagedLatestRecordFallsBackToTheOneBefore) {
  FakeFiles files;
  {
    Boot run(files);
    ASSERT_TRUE(run.store.save(makeSettings(100, true)));
    ASSERT_TRUE(run.store.save(makeSettings(200, true)));
  }
  // find the file with the later record and damage it
  uint32_t sequence_a = 0;
  uint32_t sequence_b = 0;
  Bytes& a = files.files[SealedStore::SLOT_PATHS[0]];
  Bytes& b = files.files[SealedStore::SLOT_PATHS[1]];
  ASSERT_TRUE(det::storeRecordValid(a.data(), a.size(), sequence_a));
  ASSERT_TRUE(det::storeRecordValid(b.data(), b.size(), sequence_b));
  Bytes& latest = sequence_a > sequence_b ? a : b;
  latest[20] ^= 0x01;

  Boot after(files);
  det::Settings settings;
  ASSERT_TRUE(after.store.load(settings));
  EXPECT_EQ(settings.update_secs, 100);
  EXPECT_FALSE(after.store.damagedDataFound());   // nothing unreadable: the earlier state is in use
}

TEST(SealedStore, BothRecordsDamagedMeansDefaultsAndAWarning) {
  FakeFiles files;
  {
    Boot run(files);
    ASSERT_TRUE(run.store.save(makeSettings(100, true)));
    ASSERT_TRUE(run.store.save(makeSettings(200, true)));
  }
  files.files[SealedStore::SLOT_PATHS[0]][30] ^= 0x80;
  files.files[SealedStore::SLOT_PATHS[1]][30] ^= 0x80;

  Boot after(files);
  det::Settings settings = makeSettings(60, false);
  det::Settings defaults = settings;
  EXPECT_FALSE(after.store.load(settings));
  EXPECT_TRUE(sameSettings(settings, defaults));
  EXPECT_TRUE(after.store.damagedDataFound());

  // a new save puts things right
  ASSERT_TRUE(after.store.save(makeSettings(300, true)));
  EXPECT_EQ(readAfterRestart(files).settings.update_secs, 300);
}

TEST(SealedStore, RandomDamageIsNeverAcceptedAsOtherContent) {
  std::mt19937 rng(20261203);
  FakeFiles files;
  Content old_content;
  Content new_content;
  {
    Boot run(files);
    ASSERT_TRUE(run.store.save(makeSettings(100, true)));
    ASSERT_TRUE(run.store.saveIgnoreList(makeIgnoreList(2, 'Q')));
    old_content = readAll(run.store);
    ASSERT_TRUE(run.store.saveIgnoreList(makeIgnoreList(4, 'R')));
    new_content = readAll(run.store);
  }
  const std::map<std::string, Bytes> original = files.files;

  int fell_back = 0;
  int lost_both = 0;
  for (int round = 0; round < 20000; round++) {
    FakeFiles damaged;
    damaged.files = original;
    bool both = rng() % 4 == 0;
    for (int slot = 0; slot < 2; slot++) {
      if (!both && slot != (int)(round % 2)) {
        continue;
      }
      Bytes& file = damaged.files[SealedStore::SLOT_PATHS[slot]];
      int changes = 1 + (int)(rng() % 4);
      for (int i = 0; i < changes && !file.empty(); i++) {
        switch (rng() % 4) {
          case 0:
            file[rng() % file.size()] ^= (uint8_t)(1u << (rng() % 8));
            break;
          case 1:
            file[rng() % file.size()] = (uint8_t)rng();
            break;
          case 2:
            file.resize(rng() % (file.size() + 1));
            break;
          default:
            file.push_back((uint8_t)rng());
            break;
        }
      }
    }
    Boot reader(damaged);
    Content content = readAll(reader.store);
    Content nothing;
    nothing.has_settings = false;
    nothing.has_list = false;
    bool is_new = content == new_content;
    bool is_old = content == old_content;
    bool is_nothing = content == nothing;
    ASSERT_TRUE(is_new || is_old || is_nothing) << "round " << round;
    fell_back += is_old ? 1 : 0;
    lost_both += is_nothing ? 1 : 0;
    if (is_nothing) {
      EXPECT_TRUE(reader.store.damagedDataFound()) << "round " << round;
    }
  }
  EXPECT_GT(fell_back, 1000);
  EXPECT_GT(lost_both, 1000);
}

/* ------------------------------------ storage faults ------------------------------------ */

TEST(SealedStore, AFailedWriteKeepsWhatWasStored) {
  FakeFiles files;
  Boot run(files);
  det::Settings old_settings = makeSettings(60, true);
  ASSERT_TRUE(run.store.save(old_settings));

  files.refuse_writes = true;
  EXPECT_FALSE(run.store.save(makeSettings(900, false)));
  EXPECT_TRUE(sameSettings(readAfterRestart(files).settings, old_settings));

  // when storage works again, the next save stores the current state
  files.refuse_writes = false;
  ASSERT_TRUE(run.store.saveIgnoreList(makeIgnoreList(1, 'F')));
  Content content = readAfterRestart(files);
  EXPECT_EQ(content.settings.update_secs, 900);
  EXPECT_EQ(content.list.count, 1);
}

TEST(SealedStore, StorageThatAltersDataIsCaughtByReadingBack) {
  FakeFiles files;
  Boot run(files);
  det::Settings old_settings = makeSettings(60, true);
  ASSERT_TRUE(run.store.save(old_settings));

  files.corrupt_writes = true;
  EXPECT_FALSE(run.store.save(makeSettings(900, false)));
  files.corrupt_writes = false;

  Boot after(files);
  det::Settings settings;
  ASSERT_TRUE(after.store.load(settings));
  EXPECT_TRUE(sameSettings(settings, old_settings));
  EXPECT_FALSE(after.store.damagedDataFound());
}

TEST(SealedStore, WithoutEnoughWorkMemoryItDoesNothingRatherThanCrash) {
  FakeFiles files;
  uint8_t small[16];
  SealedStore store(files, small, sizeof(small));
  det::Settings settings;
  EXPECT_FALSE(store.load(settings));
  EXPECT_FALSE(store.save(makeSettings(60, true)));
  EXPECT_TRUE(files.files.empty());
}

/* -------------------------------------- power cuts -------------------------------------- */

struct CutCase {
  int saves_before;   // how many completed saves precede the interrupted one (0 = fresh, or old files)
  bool old_files;     // start from the files of earlier firmware
  bool in_place;      // how the file system rewrites a file
};

class PowerCut : public ::testing::TestWithParam<CutCase> { };

// The power goes after every possible number of bytes of a save. After the restart the
// content is what it was before that save or what was being saved, never anything else;
// a second cut during the next save is survived the same way; and saving works again.
TEST_P(PowerCut, DuringASaveLeavesTheStateBeforeOrAfter) {
  const CutCase test_case = GetParam();
  const det::IgnoreList list = makeIgnoreList(3, 'P');
  const Bytes log = makeLog(7, 'P');

  int kept_old = 0;
  int got_new = 0;
  int cases = 0;
  for (size_t partial_len = 0; partial_len <= det::STORE_RECORD_SIZE; partial_len++) {
    if (partial_len > 80 && partial_len < det::STORE_RECORD_SIZE - 80 && partial_len % 17 != 0) {
      continue;   // every byte near both ends, a sample in between
    }
    FakeFiles files;
    files.in_place = test_case.in_place;
    if (test_case.old_files) {
      putOldFiles(files, makeSettings(60, true), list, log);
    }
    Content before;
    {
      Boot run(files);
      for (int i = 0; i < test_case.saves_before; i++) {
        ASSERT_TRUE(run.store.save(makeSettings((uint16_t)(100 + i), true)));
        ASSERT_TRUE(run.store.saveIgnoreList(makeIgnoreList(1 + i % 3, 'P')));
      }
      before = readAll(run.store);

      files.fail_at_write = files.writes;   // the next write is the one that gets cut
      files.partial_len = partial_len;
      EXPECT_FALSE(run.store.save(makeSettings(900, false)));
      ASSERT_TRUE(files.dead);
    }
    Content expected_new = before;
    expected_new.has_settings = true;
    expected_new.settings = makeSettings(900, false);

    std::string where = "cut after " + std::to_string(partial_len) + " bytes";
    Content after;
    {
      files.dead = false;
      files.fail_at_write = -1;
      Boot run(files);
      after = readAll(run.store);
      bool is_old = after == before;
      bool is_new = after == expected_new;
      ASSERT_TRUE(is_old || is_new) << where;
      kept_old += is_old ? 1 : 0;
      got_new += is_new ? 1 : 0;
      EXPECT_FALSE(run.store.damagedDataFound()) << where;

      // a second power cut, in the middle of the next save
      files.fail_at_write = files.writes;
      files.partial_len = det::STORE_RECORD_SIZE / 2;
      EXPECT_FALSE(run.store.saveIgnoreList(makeIgnoreList(5, 'Q'))) << where;
    }
    {
      files.dead = false;
      files.fail_at_write = -1;
      Boot run(files);
      Content after_second = readAll(run.store);
      Content with_new_list = after;
      with_new_list.has_list = true;
      with_new_list.list = makeIgnoreList(5, 'Q');
      // (overwriting in place, half a record can already be all that differed)
      ASSERT_TRUE(after_second == after || (test_case.in_place && after_second == with_new_list))
          << where << ", after the second cut";
      EXPECT_FALSE(run.store.damagedDataFound()) << where;

      // and then everything works as usual
      ASSERT_TRUE(run.store.save(makeSettings(1234, true))) << where;
    }
    Content final_content = readAfterRestart(files);
    EXPECT_EQ(final_content.settings.update_secs, 1234) << where;
    // the list as it was after the second cut (overwriting in place it may be the new one already)
    EXPECT_TRUE(sameIgnoreList(final_content.list, after.list) ||
                (test_case.in_place && sameIgnoreList(final_content.list, makeIgnoreList(5, 'Q'))))
        << where;
    cases++;
  }
  EXPECT_GT(cases, 200);
  EXPECT_GT(kept_old, 0);   // cut before the end: the earlier state stays
  if (test_case.in_place) {
    EXPECT_GE(got_new, 1);  // complete as soon as every byte that differs is out
  } else {
    EXPECT_EQ(got_new, 1);  // only a write that got all its bytes out counts
  }
}

INSTANTIATE_TEST_SUITE_P(SealedStore, PowerCut,
                         ::testing::Values(CutCase{ 0, false, false }, CutCase{ 0, true, false },
                                           CutCase{ 1, false, false }, CutCase{ 2, false, false },
                                           CutCase{ 5, false, false }, CutCase{ 0, false, true },
                                           CutCase{ 0, true, true }, CutCase{ 1, false, true },
                                           CutCase{ 2, false, true }, CutCase{ 5, false, true }));
