#pragma once

#include <stddef.h>
#include <stdint.h>

#include "ScanBackend.h"
#include "SealedRecord.h"

// Keeps what the detector stores (settings, ignore list) in one sealed record: two files, a
// sequence number and a checksum, so that it survives a power cut at any moment and damage
// is noticed. How that works is in SealedRecord.
//
// The record is read once and kept in memory; a save writes it whole.
//
// Up to version 0.9.0 the record held the detection log as well; the log has files of its
// own now (evlog::FileLog). Its place stays, so that the record keeps its size and a record
// of earlier firmware is read as it is; what was in it is wiped at the first start.
//
// The separate files of still earlier firmware are read once and taken over.
//
// No hardware dependencies: the file system is behind det::BlobFiles.

namespace det {

// The record: header, then the parts at fixed places.
const size_t STORE_HEADER_SIZE = SEALED_HEADER_SIZE;
const size_t STORE_OLD_LOG_SIZE = 4 + 20 * 56;   // the detection log of version 0.9.0 and earlier
const size_t STORE_CONTENT_SIZE = 2 + SETTINGS_BLOB_SIZE + IGNORE_BLOB_SIZE + 2 + STORE_OLD_LOG_SIZE;
const size_t STORE_RECORD_SIZE = STORE_HEADER_SIZE + STORE_CONTENT_SIZE;

// Work memory the store needs: the record, and room to read a file for comparison.
const size_t STORE_WORK_SIZE = 2 * STORE_RECORD_SIZE;

// Checks a file of the detector's store as read from storage: right size, known format,
// checksum correct, content possible. 'sequence' then tells which of two valid records
// is the later one.
bool storeRecordValid(const uint8_t* record, size_t len, uint32_t& sequence);

class SealedStore : public SettingsStore {
public:
  // 'work' must hold STORE_WORK_SIZE bytes and stay valid; on the ESP32 it lives in external RAM.
  SealedStore(BlobFiles& files, uint8_t* work, size_t work_size);

  bool load(Settings& dest) override;
  bool save(const Settings& src) override;
  bool loadIgnoreList(IgnoreList& dest) override;
  bool saveIgnoreList(const IgnoreList& src) override;

  // Stored data was there but unreadable (both files damaged), so defaults are in use.
  bool damagedDataFound() const override { return _damaged_found; }
  void reopen() override;

  static const char* const SLOT_PATHS[2];
  // the files of firmware from before this store
  static const char* const OLD_SETTINGS_PATH;
  static const char* const OLD_IGNORE_PATH;
  static const char* const OLD_LOG_PATH;

private:
  bool ensureLoaded();   // false: no usable memory
  bool takeOverOldFiles();

  SealedRecord _record;
  bool _loaded;
  bool _damaged_found;
};

}  // namespace det
