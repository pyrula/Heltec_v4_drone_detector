#pragma once

#include "../cmd_channel/CommandChannel.h"
#include "SealedRecord.h"   // det::BlobFiles
#include "Tracker.h"        // det::PositionSource, det::TimeSource

// Creates the detector for this board, loads its settings and returns it as a command
// channel module. Returns NULL on platforms without a supported radio.
cmdch::Module* setupDetectorModule();

// The WiFi guard ("guard" commands), which shares the detector's radio. NULL on platforms
// without a supported radio.
cmdch::Module* setupGuardModule();

namespace evlog {
class FileLog;
}

// The logs of the detector and of the WiFi guard and their commands ("det log", "guard log"),
// kept on this board for the modules of either board. Call after setupDetectorModule() and
// setupGuardModule(), add it to the command channel before the link to a detector unit. NULL on
// platforms without a supported radio, or without memory for it.
cmdch::Module* setupLogCommands();
// The time zone of the times shown ("time zone"), stored on this board and passed on to a unit.
// Call before the other setup functions. NULL on platforms without a supported radio.
cmdch::Module* setupTimeZoneModule();
evlog::FileLog* detectorLog();   // for the link to a detector unit; NULL when there is none
evlog::FileLog* guardLog();

// What the link to a detector unit passes on (unit_link/UnitSetup.cpp): the file system the
// modules keep their stored data in, where this board is and what time it is. Not available
// on platforms without a supported radio.
det::BlobFiles* moduleFiles();
det::PositionSource* nodePosition();
det::TimeSource* nodeClock();

// This board's radio for a detector unit that puts it to use while the modules here are
// paused (unit_link/LinkRadio.h): two further users of the radio the modules share, one
// that fetches frames and one that does not. NULL on platforms without a supported radio.
det::ScanBackend* lentRadio(bool with_frames);
