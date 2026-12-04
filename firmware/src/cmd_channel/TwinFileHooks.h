#pragma once

#include <stdint.h>

// The joint between MeshCore's DataStore and cmdch::TwinFile.
//
// DataStore asks here which file to read and which to write when it loads and saves the
// contacts ("/contacts3") and the channels ("/channels2"), and says when a write is over.
// Any other name comes back unchanged. Why and how: TwinFile.h.

const char* twinFileToRead(const char* path);
const char* twinFileToWrite(const char* path);
void twinFileWritten(const char* path, bool complete);

// For the 'status' command and for the alert after an interrupted save.
struct TwinFileReport {
  const char* name;            // "contacts", "channels"
  int copy;                    // the current copy: 0 MeshCore's own file, 1 the twin
  uint32_t saves;              // completed since the start
  uint32_t failed_saves;
  uint32_t last_save_millis;   // how long the last save took, all of it
  bool interrupted;            // the last save before this start did not finish, and that was not told yet
  bool unprotected;            // the state could not be written: saves go into the current copy itself
};

int twinFileCount();
bool twinFileReport(int index, TwinFileReport& dest);
void twinFileInterruptionTold(int index);
