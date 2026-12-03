#pragma once

#include "../cmd_channel/CommandChannel.h"

// Creates the detector for this board, loads its settings and returns it as a command
// channel module. Returns NULL on platforms without a supported radio.
cmdch::Module* setupDetectorModule();

// The WiFi guard ("guard" commands), which shares the detector's radio. NULL on platforms
// without a supported radio.
cmdch::Module* setupGuardModule();
