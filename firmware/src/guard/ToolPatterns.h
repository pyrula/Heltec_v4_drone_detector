#pragma once

#include <stddef.h>
#include <stdint.h>

// What known attack tools leave in the frames they send. Everything a pattern needs is
// in ToolPatterns.cpp, next to where it was taken from: to teach the guard a new tool or
// a new version of one, that file is the place.
//
// The patterns come from the tools' published source code (read on 2026-12-04). A tool
// in another version, or changed by its user, may send differently: a pattern that does
// not fit only costs the hint. Recognising the attack itself does not depend on them.
//
// No hardware dependencies.

namespace guard {

enum Tool : uint8_t {
  TOOL_NONE = 0,
  TOOL_PWNAGOTCHI,
  TOOL_MARAUDER,
  TOOL_DEAUTHER,
  TOOL_AIREPLAY,
  TOOL_BETTERCAP,
  TOOL_PENTEST_ESP32,
  TOOL_GHOST_ESP,
  TOOL_BRUCE,
  TOOL_NEMO,
  TOOL_COUNT,
};

// "ESP32 Marauder"; "" for TOOL_NONE and unknown numbers.
const char* toolName(uint8_t tool);

/* A tool that announces itself: the Pwnagotchi tells others of its kind that it is there. */

bool isPwnagotchiSender(const uint8_t* sender);
// The elements its announcement is made of.
bool isPwnagotchiElement(uint8_t element_type);
const uint8_t PWNAGOTCHI_DESCRIPTION_ELEMENT = 222;   // its description of itself, as JSON text
const uint8_t PWNAGOTCHI_COMPRESSED_ELEMENT = 223;    // present: the description is compressed

/* The running number of a frame. A transmitter counts it up with every frame it sends;
   tools that send a prepared frame leave in it whatever the template holds. */

// The tool that writes this number (with its fragment part, as it is in the frame) into
// the announcements of its fake networks; TOOL_NONE when no known one does.
uint8_t toolOfBeaconNumber(uint16_t sequence);

/* Frames that disconnect devices. */

struct DisconnectTraits {
  uint16_t reason;       // the reason code given; 0 = none readable, or several
  bool number_stands;    // at least three frames, all with one running number
  uint16_t sequence;     // that number
  bool deauth;           // deauthentications among them
  bool disassoc;         // disassociations among them
  bool from_network;     // frames in the name of the access point among them
  bool from_devices;     // frames in the name of devices among them
  bool to_everyone;      // most of them addressed to all devices at once
};

// The tool such frames look like; TOOL_NONE when they look like none in particular.
uint8_t toolOfDisconnects(const DisconnectTraits& traits);

/* Lists of network names that tools bring along. */

enum NameList : uint8_t {
  LIST_NONE = 0,
  LIST_RICK_ROLL,
  LIST_FUNNY,
  LIST_COUNT,
};
const int LIST_MAX_NAMES = 12;

struct ListedName {
  uint8_t tool;
  uint8_t list;    // NameList
  uint8_t index;   // which name of the list, from 0
};

bool findListedName(const char* name, ListedName& dest);
const char* listName(uint8_t list);   // "rick roll"; "" for LIST_NONE
uint8_t toolOfList(uint8_t list);     // the tool that brings the list along

/* The networks tools set up for their own use (to be controlled from a phone, or as bait),
   under the name they come with. People rarely change it. */

uint8_t toolOfOwnNetwork(const char* name);

}  // namespace guard
