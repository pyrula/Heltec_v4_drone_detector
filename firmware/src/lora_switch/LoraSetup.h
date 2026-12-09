#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../cmd_channel/CommandChannel.h"

// Creates the "lora" module of the command channel and connects it to MeshCore's radio.
// NULL when the firmware was built without the switch.
cmdch::Module* setupLoraModule();

// The app sent a command frame: true when it must be refused because LoRa is switched off.
bool loraRefuses(uint8_t command, size_t frame_len, bool to_command_channel);
