#pragma once

#include <stddef.h>
#include <stdint.h>

#include "ScanBackend.h"
#include "Tracker.h"

// Keeps what the detector stores (settings, ignore list, detection log) in a way that
// survives a power cut at any moment and notices damaged data.
//
// All three live in one record of fixed size with a sequence number and a checksum
// (CRC-32). There are two files, and a save always overwrites the one that does NOT
// hold the latest record. So the latest complete record is never touched: after a
// power cut in the middle of a save the half-written file fails its checksum and the
// other one, with the state before that save, is used. A read returns either the old
// or the new content, never something in between.
//
// Why not "write a temporary file, then rename it": on the ESP32's file system every
// operation that looks a file up by name takes about 0.4 s, and creating a file about
// 2 s (measured on 2026-12-03); the main loop stands still for that time. This scheme
// needs one such operation per save.
//
// The record is kept in memory after the first read, so loading costs nothing later
// and a save writes all three parts together.
//
// The three separate files of earlier firmware are read once and taken over.
//
// No hardware dependencies: the file system is behind det::BlobFiles.

namespace det {

// The few file operations needed. Implemented with SPIFFS on the ESP32 and by a fake
// in the tests.
class BlobFiles {
public:
  virtual ~BlobFiles() { }
  // Returns the number of bytes read, at most 'max_len'; 0 when the file does not exist.
  virtual size_t read(const char* path, uint8_t* dest, size_t max_len) = 0;
  // Replaces the content of the file, creating it when needed. False when not
  // everything could be written.
  virtual bool write(const char* path, const uint8_t* src, size_t len) = 0;
  virtual bool remove(const char* path) = 0;   // false when there was no such file
};

// The record: header, then the three parts at fixed places.
const size_t STORE_HEADER_SIZE = 12;          // magic (2), version, spare, sequence (4), CRC-32 (4)
const size_t STORE_RECORD_SIZE = STORE_HEADER_SIZE + 2 + SETTINGS_BLOB_SIZE + IGNORE_BLOB_SIZE + 2 + LOG_BLOB_MAX_SIZE;

// Work memory the store needs: the record, and room to read a file for comparison.
const size_t STORE_WORK_SIZE = 2 * STORE_RECORD_SIZE;

// CRC-32 as used by Ethernet, zip and many others (polynomial 0xEDB88320).
// To checksum data in pieces, pass the previous result as 'previous'.
uint32_t crc32(const uint8_t* data, size_t len, uint32_t previous = 0);

// Checks a file as read from storage: right size, known format, checksum correct.
// 'sequence' then tells which of two valid records is the later one.
bool storeRecordValid(const uint8_t* record, size_t len, uint32_t& sequence);

class SealedStore : public SettingsStore {
public:
  // 'work' must hold STORE_WORK_SIZE bytes and stay valid; on the ESP32 it lives in external RAM.
  SealedStore(BlobFiles& files, uint8_t* work, size_t work_size);

  bool load(Settings& dest) override;
  bool save(const Settings& src) override;
  bool loadIgnoreList(IgnoreList& dest) override;
  bool saveIgnoreList(const IgnoreList& src) override;
  size_t loadLog(uint8_t* dest, size_t max_len) override;
  bool saveLog(const uint8_t* src, size_t len) override;

  // Stored data was there but unreadable (both files damaged), so defaults are in use.
  bool damagedDataFound() const override { return _damaged_found; }

  static const char* const SLOT_PATHS[2];
  // the files of firmware from before this store
  static const char* const OLD_SETTINGS_PATH;
  static const char* const OLD_IGNORE_PATH;
  static const char* const OLD_LOG_PATH;

private:
  void ensureLoaded();
  bool takeOverOldFiles();
  bool commit();
  uint8_t* record() { return _work; }
  uint8_t* scratch() { return _work + STORE_RECORD_SIZE; }

  BlobFiles& _files;
  uint8_t* _work;
  bool _usable;        // the work memory is large enough
  bool _loaded;
  int _current_slot;   // which file holds the latest record; -1 = none yet
  bool _damaged_found;
};

}  // namespace det
