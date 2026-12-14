#pragma once

#include <stdint.h>

// The serial line between the Heltec and the detector unit: what both ends must agree on.
// The pins are each board's own business (unit_link/UnitSetup.cpp, unit_c5/src).

namespace unitlink {

// Tried on the wired boards on 2026-12-10 (10 cm of ribbon, 1 kOhm in each line): no error in
// 500 frames each at 921600, 2000000 and 4000000 b/s.
const uint32_t LINK_BAUD = 921600;

}  // namespace unitlink
