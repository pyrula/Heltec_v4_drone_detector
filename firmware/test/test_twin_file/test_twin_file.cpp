#include <gtest/gtest.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../../src/cmd_channel/TwinFile.h"

using cmdch::TwinFile;
using cmdch::TwinStorage;

namespace {

const char* const OWN = "/contacts3";
const char* const TWIN = "/contacts3.b";
const char* const KEY = "contacts";

// Files and the state in memory. They outlive a TwinFile, as flash outlives a restart.
class FakeStorage : public TwinStorage {
public:
  std::map<std::string, std::string> files;
  std::map<std::string, uint64_t> states;
  int failing_state_writes = 0;   // so many of the next writes of the state fail
  int measured = 0;
  int looked_up = 0;

  bool exists(const char* path) override {
    looked_up++;
    return files.count(path) != 0;
  }

  bool measure(const char* path, uint32_t& size, uint32_t& checksum) override {
    measured++;
    auto found = files.find(path);
    if (found == files.end()) {
      return false;
    }
    size = (uint32_t)found->second.size();
    checksum = cmdch::fileChecksum((const uint8_t*)found->second.data(), found->second.size());
    return true;
  }

  bool readState(const char* key, uint64_t& state) override {
    auto found = states.find(key);
    if (found == states.end()) {
      return false;
    }
    state = found->second;
    return true;
  }

  bool writeState(const char* key, uint64_t state) override {
    if (failing_state_writes > 0) {
      failing_state_writes--;
      return false;
    }
    states[key] = state;
    return true;
  }
};

// What MeshCore does with the name it is given: empty the file, write it, close it.
void save(FakeStorage& storage, TwinFile& file, const std::string& content) {
  storage.files[file.pathToWrite()] = content;
  file.written(true);
}

// The same, cut short by a restart after 'written_bytes'.
void saveCutShort(FakeStorage& storage, TwinFile& file, const std::string& content, size_t written_bytes) {
  storage.files[file.pathToWrite()] = content.substr(0, written_bytes);
}

std::string read(FakeStorage& storage, TwinFile& file) {
  auto found = storage.files.find(file.pathToRead());
  return found == storage.files.end() ? std::string() : found->second;
}

// What is read after a restart.
std::string readAfterRestart(FakeStorage& storage) {
  TwinFile file(storage, OWN, TWIN, KEY);
  return read(storage, file);
}

}  // namespace

TEST(TwinFile, ChecksumIsTheUsualCrc32AndCanBeTakenInPieces) {
  const uint8_t* digits = (const uint8_t*)"123456789";
  EXPECT_EQ(0xCBF43926u, cmdch::fileChecksum(digits, 9));
  uint32_t first_part = cmdch::fileChecksum(digits, 4);
  EXPECT_EQ(0xCBF43926u, cmdch::fileChecksum(digits + 4, 5, first_part));
  EXPECT_EQ(0u, cmdch::fileChecksum(digits, 0));
}

TEST(TwinFile, TheFirstStartReadsMeshCoresOwnFile) {
  FakeStorage storage;
  storage.files[OWN] = "list of other firmware";
  TwinFile file(storage, OWN, TWIN, KEY);

  EXPECT_STREQ(OWN, file.pathToRead());
  EXPECT_EQ(cmdch::TWIN_FIRST_USE, file.start());
  EXPECT_EQ(0, file.currentCopy());
}

TEST(TwinFile, ASaveGoesToTheOtherCopyAndLeavesTheCurrentOneAlone) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  TwinFile file(storage, OWN, TWIN, KEY);

  EXPECT_STREQ(TWIN, file.pathToWrite());
  storage.files[TWIN] = "list 2";
  EXPECT_EQ("list 1", storage.files[OWN]);
  EXPECT_STREQ(OWN, file.pathToRead());   // not finished yet
  file.written(true);

  EXPECT_STREQ(TWIN, file.pathToRead());
  EXPECT_EQ(1u, file.saves());
  EXPECT_EQ("list 2", readAfterRestart(storage));
}

TEST(TwinFile, SavesAlternateBetweenTheTwoCopies) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  TwinFile file(storage, OWN, TWIN, KEY);

  save(storage, file, "list 2");
  EXPECT_EQ(1, file.currentCopy());
  save(storage, file, "list 3");
  EXPECT_EQ(0, file.currentCopy());
  save(storage, file, "list 4");
  EXPECT_EQ(1, file.currentCopy());

  EXPECT_EQ("list 3", storage.files[OWN]);
  EXPECT_EQ("list 4", storage.files[TWIN]);
  EXPECT_EQ("list 4", readAfterRestart(storage));
  EXPECT_EQ(3u, file.saves());
  EXPECT_EQ(0u, file.failedSaves());
}

TEST(TwinFile, ARestartInTheMiddleOfASaveKeepsTheListFromBeforeIt) {
  for (int saves_before = 1; saves_before <= 2; saves_before++) {   // so that each copy is cut short once
    FakeStorage storage;
    storage.files[OWN] = "list 0, 350 contacts";
    std::string latest = "list 0, 350 contacts";
    {
      TwinFile file(storage, OWN, TWIN, KEY);
      for (int i = 1; i <= saves_before; i++) {
        latest = "list " + std::to_string(i) + ", 350 contacts";
        save(storage, file, latest);
      }
      saveCutShort(storage, file, "newer list, 351 contacts", 9);
    }

    TwinFile after(storage, OWN, TWIN, KEY);
    EXPECT_EQ(latest, read(storage, after)) << saves_before;
    EXPECT_EQ(cmdch::TWIN_SAVE_INTERRUPTED, after.start());

    // the next save goes to the half-written copy again, not to the good one
    std::string good_path = after.pathToRead();
    EXPECT_STRNE(good_path.c_str(), after.pathToWrite());
    storage.files[after.pathToWrite()] = "list after the restart";
    after.written(true);
    EXPECT_EQ("list after the restart", readAfterRestart(storage));
  }
}

TEST(TwinFile, ARestartBeforeTheFileIsTouchedOrAfterItIsCompleteLosesNothingEither) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  {
    TwinFile file(storage, OWN, TWIN, KEY);
    file.pathToWrite();   // announced, nothing written yet
  }
  EXPECT_EQ("list 1", readAfterRestart(storage));

  {
    TwinFile file(storage, OWN, TWIN, KEY);
    storage.files[file.pathToWrite()] = "list 2, all of it";   // written in full, written() not reached
  }
  // complete, but nobody noted it: the list from before the save is the safe answer
  EXPECT_EQ("list 1", readAfterRestart(storage));
}

TEST(TwinFile, AnIncompleteWriteIsNeverMadeTheCurrentCopy) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  TwinFile file(storage, OWN, TWIN, KEY);

  storage.files[file.pathToWrite()] = "list 2, the flash was fu";
  file.written(false);

  EXPECT_STREQ(OWN, file.pathToRead());
  EXPECT_EQ(1u, file.failedSaves());
  EXPECT_EQ(0u, file.saves());
  EXPECT_EQ("list 1", readAfterRestart(storage));

  save(storage, file, "list 2");   // the next one works
  EXPECT_EQ("list 2", readAfterRestart(storage));
}

TEST(TwinFile, AFileThatCouldNotBeOpenedCountsAsAFailedSave) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  TwinFile file(storage, OWN, TWIN, KEY);

  file.pathToWrite();   // MeshCore could not open the file: written() is never called
  save(storage, file, "list 2");

  EXPECT_EQ(1u, file.failedSaves());
  EXPECT_EQ(1u, file.saves());
  EXPECT_EQ("list 2", readAfterRestart(storage));
}

TEST(TwinFile, AnEmptyModuleWritesMeshCoresOwnFileFirst) {
  FakeStorage storage;
  TwinFile file(storage, OWN, TWIN, KEY);
  EXPECT_STREQ(OWN, file.pathToRead());

  EXPECT_STREQ(OWN, file.pathToWrite());   // nothing to protect yet
  storage.files[OWN] = "list 1";
  file.written(true);
  EXPECT_FALSE(file.unprotected());
  EXPECT_EQ(0u, storage.files.count(TWIN));

  save(storage, file, "list 2");   // from now on the copies take turns
  EXPECT_EQ("list 1", storage.files[OWN]);
  EXPECT_EQ("list 2", storage.files[TWIN]);
  EXPECT_EQ("list 2", readAfterRestart(storage));
}

TEST(TwinFile, OtherFirmwareThatWroteMeshCoresOwnFileIsNoticed) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  {
    TwinFile file(storage, OWN, TWIN, KEY);
    save(storage, file, "list 2");   // the twin is current now
  }
  storage.files[OWN] = "list 1 plus a contact added under other firmware";

  TwinFile after(storage, OWN, TWIN, KEY);
  EXPECT_EQ("list 1 plus a contact added under other firmware", read(storage, after));
  EXPECT_EQ(cmdch::TWIN_CHANGED_ELSEWHERE, after.start());

  save(storage, after, "list 3");
  EXPECT_EQ("list 3", storage.files[TWIN]);   // the stale twin was the one to overwrite
  EXPECT_EQ("list 3", readAfterRestart(storage));
}

TEST(TwinFile, OtherFirmwareWritingTheSameSizeIsNoticedByTheChecksum) {
  FakeStorage storage;
  storage.files[OWN] = "list A";
  {
    TwinFile file(storage, OWN, TWIN, KEY);
    save(storage, file, "list B");
    save(storage, file, "list C");   // MeshCore's own file again
    save(storage, file, "list D");   // the twin
  }
  storage.files[OWN] = "list X";

  EXPECT_EQ("list X", readAfterRestart(storage));
}

TEST(TwinFile, OtherFirmwareThatOnlyReadChangesNothing) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  {
    TwinFile file(storage, OWN, TWIN, KEY);
    save(storage, file, "list 2");
  }

  TwinFile after(storage, OWN, TWIN, KEY);
  EXPECT_EQ("list 2", read(storage, after));
  EXPECT_EQ(cmdch::TWIN_AS_LEFT, after.start());
}

TEST(TwinFile, AfterAnInterruptedSaveOfMeshCoresOwnFileThatFileIsNotTrusted) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  {
    TwinFile file(storage, OWN, TWIN, KEY);
    save(storage, file, "list 2");                       // the twin is current
    saveCutShort(storage, file, "list 3, long", 6);      // MeshCore's own file is half-written
  }

  // Its size and checksum differ from what was noted, but this is not other firmware's work.
  TwinFile after(storage, OWN, TWIN, KEY);
  EXPECT_EQ("list 2", read(storage, after));
  EXPECT_EQ(cmdch::TWIN_SAVE_INTERRUPTED, after.start());
}

TEST(TwinFile, AMissingTwinFallsBackToMeshCoresOwnFile) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  {
    TwinFile file(storage, OWN, TWIN, KEY);
    save(storage, file, "list 2");
  }
  storage.files.erase(TWIN);

  TwinFile after(storage, OWN, TWIN, KEY);
  EXPECT_EQ("list 1", read(storage, after));
  save(storage, after, "list 3");
  EXPECT_EQ("list 1", storage.files[OWN]);
  EXPECT_EQ("list 3", readAfterRestart(storage));
}

TEST(TwinFile, WithTheStateGoneMeshCoresOwnFileIsRead) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  {
    TwinFile file(storage, OWN, TWIN, KEY);
    save(storage, file, "list 2");
    save(storage, file, "list 3");   // MeshCore's own file
    save(storage, file, "list 4");   // the twin
  }
  storage.states.clear();   // a full flash image wipes the chip's settings area

  TwinFile after(storage, OWN, TWIN, KEY);
  EXPECT_EQ("list 3", read(storage, after));   // one save behind, complete
  EXPECT_EQ(cmdch::TWIN_FIRST_USE, after.start());
}

TEST(TwinFile, WithOnlyATwinLeftAndNoStateTheTwinIsRead) {
  FakeStorage storage;
  storage.files[TWIN] = "list 2";

  EXPECT_EQ("list 2", readAfterRestart(storage));
}

TEST(TwinFile, AStateFromSomethingElseIsIgnored) {
  const uint64_t not_ours[] = {
    0,
    0xFFFFFFFFFFFFFFFFull,
    0x1234,
    0xC5 | (1ull << 9),               // says the first copy is current and is being written
    0xC5 | (1ull << 8) | (2ull << 9),   // the same for the twin
    0xC5 | (3ull << 9),               // no such copy
  };
  for (uint64_t state : not_ours) {
    FakeStorage storage;
    storage.files[OWN] = "list 1";
    storage.files[TWIN] = "something old";
    storage.states[KEY] = state;

    TwinFile file(storage, OWN, TWIN, KEY);
    EXPECT_EQ("list 1", read(storage, file)) << std::hex << state;
    EXPECT_EQ(cmdch::TWIN_FIRST_USE, file.start());
  }
}

TEST(TwinFile, WhenTheStateCannotBeWrittenTheCurrentCopyIsWrittenItself) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  TwinFile file(storage, OWN, TWIN, KEY);

  storage.failing_state_writes = 2;   // the first try and the second one
  EXPECT_STREQ(OWN, file.pathToWrite());
  storage.files[OWN] = "list 2";
  file.written(true);
  EXPECT_TRUE(file.unprotected());
  EXPECT_EQ("list 2", readAfterRestart(storage));

  save(storage, file, "list 3");   // the state can be written again
  EXPECT_FALSE(file.unprotected());
  EXPECT_EQ("list 2", storage.files[OWN]);
  EXPECT_EQ("list 3", readAfterRestart(storage));
}

TEST(TwinFile, OneFailedWriteOfTheStateIsTriedAgain) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  TwinFile file(storage, OWN, TWIN, KEY);

  storage.failing_state_writes = 1;
  EXPECT_STREQ(TWIN, file.pathToWrite());
  storage.files[TWIN] = "list 2";
  storage.failing_state_writes = 1;
  file.written(true);

  EXPECT_FALSE(file.unprotected());
  EXPECT_EQ("list 2", readAfterRestart(storage));
}

TEST(TwinFile, ACompleteCopyThatCouldNotBeNotedIsWrittenAgainByTheNextSave) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  TwinFile file(storage, OWN, TWIN, KEY);

  EXPECT_STREQ(TWIN, file.pathToWrite());
  storage.files[TWIN] = "list 2";
  storage.failing_state_writes = 2;
  file.written(true);

  EXPECT_EQ(1u, file.failedSaves());
  EXPECT_TRUE(file.unprotected());
  EXPECT_EQ("list 1", readAfterRestart(storage));   // the safe answer

  save(storage, file, "list 3");
  EXPECT_EQ("list 1", storage.files[OWN]);
  EXPECT_EQ("list 3", storage.files[TWIN]);
  EXPECT_FALSE(file.unprotected());
  EXPECT_EQ("list 3", readAfterRestart(storage));
}

TEST(TwinFile, AnInterruptedSaveIsToldOnceAcrossRestarts) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  {
    TwinFile file(storage, OWN, TWIN, KEY);
    saveCutShort(storage, file, "list 2", 3);
  }
  {
    TwinFile file(storage, OWN, TWIN, KEY);
    EXPECT_EQ(cmdch::TWIN_SAVE_INTERRUPTED, file.start());
    file.interruptionReported();
    EXPECT_EQ(cmdch::TWIN_SAVE_INTERRUPTED, file.start());   // for the rest of this run
  }

  TwinFile later(storage, OWN, TWIN, KEY);
  EXPECT_EQ(cmdch::TWIN_AS_LEFT, later.start());
  EXPECT_EQ("list 1", read(storage, later));          // the half-written twin is still not read
  EXPECT_STREQ(TWIN, later.pathToWrite());            // and is the next one to be written
}

TEST(TwinFile, ANewInterruptionAfterAToldOneIsToldAgain) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  {
    TwinFile file(storage, OWN, TWIN, KEY);
    saveCutShort(storage, file, "list 2", 3);
  }
  {
    TwinFile file(storage, OWN, TWIN, KEY);
    file.interruptionReported();
    saveCutShort(storage, file, "list 2 again", 5);
  }

  TwinFile later(storage, OWN, TWIN, KEY);
  EXPECT_EQ(cmdch::TWIN_SAVE_INTERRUPTED, later.start());
  EXPECT_EQ("list 1", read(storage, later));
}

TEST(TwinFile, AnOrdinaryStartLooksAtNoFile) {
  FakeStorage storage;
  storage.files[OWN] = "list 1";
  {
    TwinFile file(storage, OWN, TWIN, KEY);
    save(storage, file, "list 2");
    save(storage, file, "list 3");   // MeshCore's own file is current
  }
  storage.measured = 0;
  storage.looked_up = 0;

  TwinFile after(storage, OWN, TWIN, KEY);
  EXPECT_STREQ(OWN, after.pathToRead());
  EXPECT_EQ(0, storage.measured);    // every look at a file costs about half a second on the module
  EXPECT_EQ(0, storage.looked_up);
}

TEST(TwinFile, AFileTooLargeToNoteItsSizeStillTakesTurns) {
  FakeStorage storage;
  storage.files[OWN] = std::string(cmdch::TWIN_MARK_MAX_SIZE + 1, 'x');
  {
    TwinFile file(storage, OWN, TWIN, KEY);
    save(storage, file, "list 2");
  }
  EXPECT_EQ("list 2", readAfterRestart(storage));
}

TEST(TwinFile, TwoFilesKeepSeparateStates) {
  FakeStorage storage;
  storage.files["/contacts3"] = "contacts 1";
  storage.files["/channels2"] = "channels 1";
  TwinFile contacts(storage, "/contacts3", "/contacts3.b", "contacts");
  TwinFile channels(storage, "/channels2", "/channels2.b", "channels");

  save(storage, contacts, "contacts 2");
  EXPECT_STREQ("/contacts3.b", contacts.pathToRead());
  EXPECT_STREQ("/channels2", channels.pathToRead());
}

// Random sequences of saves, restarts at every possible moment, failed writes and other
// firmware in between. After every restart the content read must be exactly the content of
// the last save that came to its end, never a part of a file and never an older list.
TEST(TwinFile, RandomSavesAndRestartsNeverLoseACompletedSave) {
  uint32_t seed = 20261204;
  auto random = [&seed](uint32_t below) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % below;
  };

  for (int round = 0; round < 300; round++) {
    FakeStorage storage;
    std::string expected;
    if (random(4) != 0) {
      expected = "list from before, round " + std::to_string(round);
      storage.files[OWN] = expected;
    }
    std::unique_ptr<TwinFile> file(new TwinFile(storage, OWN, TWIN, KEY));
    ASSERT_EQ(expected, read(storage, *file));

    for (int step = 0; step < 40; step++) {
      std::string content = "list " + std::to_string(round) + "/" + std::to_string(step) + std::string(random(40), '.');
      bool restart = false;
      switch (random(8)) {
        case 0:   // a restart right after the save was announced
          file->pathToWrite();
          restart = true;
          break;
        case 1: {   // a restart in the middle of the write
          const char* path = file->pathToWrite();
          bool in_place = std::string(path) == file->pathToRead();
          storage.files[path] = content.substr(0, random((uint32_t)content.size()));
          if (in_place) {
            // only where there was nothing to protect: an empty module's first save
            ASSERT_EQ("", expected);
            storage.files.erase(path);   // keeps the model simple: that file never came to be
          }
          restart = true;
          break;
        }
        case 2:   // a restart after the write, before it was noted
          if (!expected.empty()) {
            storage.files[file->pathToWrite()] = content;
            restart = true;
          }
          break;
        case 3:   // a write that did not get everything out
          if (!expected.empty()) {
            storage.files[file->pathToWrite()] = content.substr(0, 3);
            file->written(false);
          }
          break;
        case 4:   // a plain restart
          restart = true;
          break;
        default:
          save(storage, *file, content);
          expected = content;
          break;
      }
      if (restart) {
        file.reset(new TwinFile(storage, OWN, TWIN, KEY));
      }
      ASSERT_EQ(expected, read(storage, *file)) << "round " << round << ", step " << step;
    }
  }
}
