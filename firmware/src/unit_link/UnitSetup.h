#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../cmd_channel/CommandChannel.h"

// The Heltec's end of the link to a detector unit, as the firmware builds it: the serial port,
// the unit's enable pin, what is remembered about the unit, and the switch that hands the
// detection commands over while a unit works.

// 'detector' and 'guard': this board's own modules, which the unit stands in for. 'sink' and
// 'max_message_len': where the command channel's messages go and how long one may be.
// Returns the module to add to the command channel BEFORE those two, or NULL when the link
// cannot be set up (a module is missing, no memory): the board then works alone, as without
// this file.
cmdch::Module* setupUnitSwitch(cmdch::Module* detector, cmdch::Module* guard, cmdch::Sink& sink,
                               uint16_t max_message_len);

// The line about the unit for 'status' ("unit: 0.7.0, connected 2h 10m"). False on a board
// that has no unit and never had one: 'status' then says nothing of it.
bool describeUnit(char* dest, size_t dest_size);
