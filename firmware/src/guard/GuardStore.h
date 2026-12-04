#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../detector/SealedRecord.h"

// What the WiFi guard keeps across a restart. So far: whether it starts by itself.
//
// Stored in a sealed record of its own (two files, sequence number, checksum: see
// det::SealedRecord), apart from the drone detector's, so that a change here writes a
// few bytes and not the detector's log as well.
//
// No hardware dependencies.

namespace guard {

struct GuardSettings {
  bool autostart = false;   // start watching by itself after a reboot
};

const size_t GUARD_SETTINGS_BLOB_SIZE = 8;

// Fixed-size, versioned record. Unknown or damaged data decodes to false and the
// defaults stay in 'dest'.
void encodeGuardSettings(const GuardSettings& src, uint8_t dest[GUARD_SETTINGS_BLOB_SIZE]);
bool decodeGuardSettings(const uint8_t* src, size_t len, GuardSettings& dest);

class GuardStore {
public:
  virtual ~GuardStore() { }
  virtual bool load(GuardSettings& dest) = 0;   // false: nothing stored, 'dest' untouched
  virtual bool save(const GuardSettings& src) = 0;
  // True when stored data was found damaged and was ignored.
  virtual bool damagedDataFound() const { return false; }
};

// The content of the guard's record: which parts hold something, then the parts.
// Later versions append further parts (the watched networks, the log of attacks).
const size_t GUARD_CONTENT_SIZE = 2 + GUARD_SETTINGS_BLOB_SIZE;
const size_t GUARD_STORE_WORK_SIZE = 2 * (det::SEALED_HEADER_SIZE + GUARD_CONTENT_SIZE);

class SealedGuardStore : public GuardStore {
public:
  // 'work' must hold GUARD_STORE_WORK_SIZE bytes and stay valid.
  SealedGuardStore(det::BlobFiles& files, uint8_t* work, size_t work_size);

  bool load(GuardSettings& dest) override;
  bool save(const GuardSettings& src) override;
  bool damagedDataFound() const override { return _damaged_found; }

  static const char* const SLOT_PATHS[2];

private:
  bool ensureLoaded();

  det::SealedRecord _record;
  bool _loaded;
  bool _damaged_found;
};

}  // namespace guard
