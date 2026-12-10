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

// What the link to a detector unit passes on (unit_link/UnitSetup.cpp): the file system the
// modules keep their stored data in, where this board is and what time it is. Not available
// on platforms without a supported radio.
det::BlobFiles* moduleFiles();
det::PositionSource* nodePosition();
det::TimeSource* nodeClock();
