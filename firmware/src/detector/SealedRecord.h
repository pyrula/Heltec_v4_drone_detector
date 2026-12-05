#pragma once

#include <stddef.h>
#include <stdint.h>

// A block of data kept in flash so that it survives a power cut at any moment and
// damage is noticed.
//
// The data ("content") is stored with a sequence number and a checksum (CRC-32) in two
// files. A save always overwrites the file that does NOT hold the latest record. So the
// latest complete record is never touched: after a power cut in the middle of a save the
// half-written file fails its checksum and the other one, with the state before that
// save, is used. A read returns either the old or the new content, never something in
// between.
//
// Why not "write a temporary file, then rename it": on the ESP32's file system every
// operation that looks a file up by name takes about 0.4 s, and creating a file about
// 2 s (measured on 2026-12-03); the main loop stands still for that time. This scheme
// needs one such operation per save.
//
// The content is kept in memory after the first read, so reading it costs nothing later.
//
// A record written by earlier firmware with a shorter content is accepted and the rest
// counts as zero, so the content can grow in later versions without losing what is stored.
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

const size_t SEALED_HEADER_SIZE = 12;   // magic (2), version, spare, sequence (4), CRC-32 (4)

// CRC-32 as used by Ethernet, zip and many others (polynomial 0xEDB88320).
// To checksum data in pieces, pass the previous result as 'previous'.
uint32_t crc32(const uint8_t* data, size_t len, uint32_t previous = 0);

// Checks a file as read from storage: known format, checksum correct, and a content of
// at least one and at most 'max_content' bytes. 'sequence' then tells which of two valid
// records is the later one.
bool sealedRecordValid(const uint8_t* record, size_t len, size_t max_content, uint32_t& sequence);

enum SealedLoad {
  SEALED_LOADED,    // a valid record was found; content() holds it
  SEALED_NOTHING,   // no files: a first start
  SEALED_DAMAGED,   // files were there, none of them valid
};

class SealedRecord {
public:
  // Memory needed for a content of the given size: the record, and room to read a file
  // for comparison.
  static size_t workSize(size_t content_size) { return 2 * (SEALED_HEADER_SIZE + content_size); }

  // 'work' must hold workSize(content_size) bytes and stay valid; on the ESP32 it lives
  // in external RAM. With too little memory the record is unusable: nothing is read or written.
  SealedRecord(BlobFiles& files, const char* path_a, const char* path_b, uint8_t* work, size_t work_size,
               size_t content_size);

  bool usable() const { return _usable; }

  // Reads the files, once; later calls return the same answer. After SEALED_NOTHING and
  // SEALED_DAMAGED the content is all zero.
  SealedLoad load();

  // The content, 'content_size' bytes. Change it, then commit(). NULL when unusable.
  uint8_t* content();

  // Writes the content to the file that does not hold the latest record, and reads it back.
  bool commit();

  // The files may have been changed by someone else: the next load() reads them anew.
  void forget();

  // Spare memory of record size, free for the owner between calls of this class.
  uint8_t* scratch() { return _usable ? _work + _record_size : NULL; }
  size_t scratchSize() const { return _usable ? _record_size : 0; }

  BlobFiles& files() { return _files; }

private:
  BlobFiles& _files;
  const char* _paths[2];
  uint8_t* _work;
  size_t _record_size;
  bool _usable;        // the work memory is large enough
  bool _loaded;
  SealedLoad _load_result;
  int _current_slot;   // which file holds the latest record; -1 = none yet
};

}  // namespace det
