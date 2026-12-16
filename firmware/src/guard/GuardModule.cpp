#include "GuardModule.h"

#include <stdio.h>
#include <string.h>

#include "../detector/TimeText.h"
#include "../detector/TimeZone.h"
#include "../detector/Tracker.h"   // formatDuration(), appendText()

namespace guard {

/* ------------------------------------ counting ------------------------------------ */

// Moves on to the current half; counts older than the two halves are dropped.
static void roll(RecentCount& recent, uint32_t now) {
  uint32_t age = now - recent.half_started;
  if (age >= 2 * WINDOW_HALF_MILLIS) {
    recent.in_last_half = 0;
    recent.in_this_half = 0;
    recent.half_started = now;
  } else if (age >= WINDOW_HALF_MILLIS) {
    recent.in_last_half = recent.in_this_half;
    recent.in_this_half = 0;
    recent.half_started += WINDOW_HALF_MILLIS;
  }
}

void RecentCount::add(uint32_t now, uint32_t count) {
  roll(*this, now);
  in_this_half += count;
}

uint32_t RecentCount::total(uint32_t now) {
  roll(*this, now);
  return in_this_half + in_last_half;
}

/* -------------------------------------- texts -------------------------------------- */

// Every alert text must fit one message of the command channel (154 bytes after the sender's name).
static const size_t ONE_MESSAGE_LEN = 150;

// A channel worth saying in an alert: 1..13 in the 2.4 GHz band, 32..177 in the 5 GHz band
// (heard by a detector unit). 0 and anything else: not known.
static bool channelKnown(uint8_t channel) {
  return (channel >= 1 && channel <= NETWORK_CHANNEL_COUNT) || (channel >= 32 && channel <= 177);
}

static void formatAddress(const uint8_t* address, char* dest, size_t dest_size) {
  snprintf(dest, dest_size, "%02X:%02X:%02X:%02X:%02X:%02X", address[0], address[1], address[2], address[3],
           address[4], address[5]);
}

// "deauth flood" when most frames are deauthentications, as attack tools send them.
static const char* floodName(const Incident& incident, bool many_networks) {
  if (many_networks) {
    return "disconnect flood";
  }
  return incident.deauth * 2 >= incident.frames ? "deauth flood" : "disassociation flood";
}

// A network's name in an alert is shortened to this many characters (".." added).
static const size_t NAME_IN_ALERT = 24;

// '"Home WiFi" AA:BB:CC:DD:EE:FF ch 6', or "many networks". The channel is the one the
// network announces, else the one its frames were heard loudest on. 'with_name': the name
// too, when it is known.
static void formatTarget(const Incident& incident, bool many_networks, bool with_name, char* dest,
                         size_t dest_size) {
  if (many_networks) {
    snprintf(dest, dest_size, "many networks");
    return;
  }
  char address[18];
  formatAddress(incident.network, address, sizeof(address));
  unsigned channel = incident.network_channel != 0 ? incident.network_channel : incident.channel;
  if (!with_name || incident.name[0] == 0) {
    snprintf(dest, dest_size, "%s ch %u", address, channel);
    return;
  }
  size_t name_len = strlen(incident.name);
  bool shortened = name_len > NAME_IN_ALERT;
  snprintf(dest, dest_size, "\"%.*s%s\" %s ch %u", (int)(shortened ? NAME_IN_ALERT : name_len), incident.name,
           shortened ? ".." : "", address, channel);
}

// What tells an attack tool from a network's own housekeeping, as far as the frames show it:
// ", both ways, reason 7". Tools usually send in the name of the access point AND of the
// device, and give reason 7; an access point speaks for itself only.
// The tool the frames of an attack look like; TOOL_NONE when like none in particular.
static uint8_t toolOf(const Incident& incident) {
  DisconnectTraits traits;
  traits.reason = incident.reasons_differ ? 0 : incident.reason;
  traits.number_stands = incident.frames >= 3 && !incident.sequences_differ;
  traits.sequence = incident.sequence;
  traits.deauth = incident.deauth > 0;
  traits.disassoc = incident.deauth < incident.frames;
  traits.from_network = incident.from_network > 0;
  traits.from_devices = incident.from_network < incident.frames;
  traits.to_everyone = incident.to_everyone * 2 >= incident.frames;
  return toolOfDisconnects(traits);
}

// ', both ways, reason 7, like aireplay-ng'. 'with_tool': say which known tool the frames look like.
static void formatClues(const Incident& incident, bool many_networks, bool with_tool, char* dest, size_t dest_size) {
  dest[0] = 0;
  if (many_networks) {
    return;
  }
  size_t used = 0;
  if (incident.from_network == incident.frames) {
    used = det::appendText(dest, dest_size, used, ", from the network");
  } else if (incident.from_network == 0) {
    used = det::appendText(dest, dest_size, used, ", from devices");
  } else {
    used = det::appendText(dest, dest_size, used, ", both ways");
  }
  if (incident.reasons_differ) {
    used = det::appendText(dest, dest_size, used, ", reasons vary");
  } else if (incident.reason != 0) {
    used = det::appendText(dest, dest_size, used, ", reason %u", (unsigned)incident.reason);
  }
  uint8_t tool = with_tool ? toolOf(incident) : (uint8_t)TOOL_NONE;
  if (tool != TOOL_NONE) {
    det::appendText(dest, dest_size, used, ", like %s", toolName(tool));
  }
}

// "1h 15m" becomes "1h 15m in 92 bursts" when it came in bursts with pauses (ATTACK_MERGE_MILLIS).
// Part of the duration: it stays when the clues have to go.
static void formatBursts(const AttackLife& attack, char* duration, size_t size) {
  if (attack.bursts == 0) {
    return;
  }
  size_t len = strlen(duration);
  snprintf(duration + len, size - len, " in %u bursts", (unsigned)attack.bursts + 1);
}

// " (+31 repeats)", or nothing
static void formatRepeats(const Incident& incident, char* dest, size_t dest_size) {
  dest[0] = 0;
  if (incident.repeats > 0) {
    snprintf(dest, dest_size, " (+%u repeats)", (unsigned)incident.repeats);
  }
}

void describeAttack(const Incident& incident, bool many_networks, uint32_t now, char* dest, size_t dest_size) {
  char target[72];

  // "14 frames in 8 s": what was heard since the first frame, at most the counting window
  Incident copy = incident;
  uint32_t recent = copy.recent_frames.total(now);
  uint32_t seconds = (now - incident.first_frame_at + 999) / 1000;
  uint32_t window_seconds = 2 * WINDOW_HALF_MILLIS / 1000;
  if (seconds > window_seconds) {
    seconds = window_seconds;
  }
  if (seconds == 0) {
    seconds = 1;
  }
  bool mostly_to_everyone = !many_networks && incident.to_everyone * 2 >= incident.frames;
  char clues[88];
  // the message stays in one piece: what does not fit goes, the tool first, then the clues,
  // then the network's name
  for (int attempt = 0; attempt < 4; attempt++) {
    formatTarget(incident, many_networks, attempt < 3, target, sizeof(target));
    formatClues(incident, many_networks, attempt == 0, clues, sizeof(clues));
    if (attempt >= 2) {
      clues[0] = 0;
    }
    int len = snprintf(dest, dest_size, "WIFI ATTACK: %s on %s, %u frames in %u s%s%s, rssi %d",
                       floodName(incident, many_networks), target, (unsigned)recent, (unsigned)seconds,
                       mostly_to_everyone ? " (to all devices)" : "", clues, (int)incident.strongest_rssi);
    if (len <= (int)ONE_MESSAGE_LEN) {
      break;
    }
  }
}

void describeAttackGoingOn(const Incident& incident, bool many_networks, uint32_t now, char* dest, size_t dest_size) {
  char target[72];
  char going_for[32];
  det::formatDuration((now - incident.first_frame_at) / 1000, going_for, sizeof(going_for));
  formatBursts(incident, going_for, sizeof(going_for));
  char clues[88];
  char repeats[24];
  formatRepeats(incident, repeats, sizeof(repeats));
  for (int attempt = 0; attempt < 4; attempt++) {
    formatTarget(incident, many_networks, attempt < 3, target, sizeof(target));
    if (attempt < 2) {
      formatClues(incident, many_networks, attempt == 0, clues, sizeof(clues));
    }
    int len = snprintf(dest, dest_size, "WIFI ATTACK goes on: %s on %s, %s, %u frames%s%s, strongest rssi %d",
                       floodName(incident, many_networks), target, going_for, (unsigned)incident.frames, repeats,
                       clues, (int)incident.strongest_rssi);
    if (len <= (int)ONE_MESSAGE_LEN) {
      break;
    }
    if (attempt == 1) {
      repeats[0] = 0;   // absurdly large numbers: the extras go, the message stays in one piece
      clues[0] = 0;
    }
  }
}

void describeAttackOver(const Incident& incident, bool many_networks, char* dest, size_t dest_size) {
  char target[72];
  char lasted[32];
  det::formatDuration((incident.last_frame_at - incident.first_frame_at) / 1000, lasted, sizeof(lasted));
  formatBursts(incident, lasted, sizeof(lasted));
  char clues[88];
  char repeats[24];
  formatRepeats(incident, repeats, sizeof(repeats));
  for (int attempt = 0; attempt < 4; attempt++) {
    formatTarget(incident, many_networks, attempt < 3, target, sizeof(target));
    if (attempt < 2) {
      formatClues(incident, many_networks, attempt == 0, clues, sizeof(clues));
    }
    int len = snprintf(dest, dest_size, "WIFI ATTACK over: %s on %s, lasted %s, %u frames%s%s, strongest rssi %d",
                       floodName(incident, many_networks), target, lasted, (unsigned)incident.frames, repeats, clues,
                       (int)incident.strongest_rssi);
    if (len <= (int)ONE_MESSAGE_LEN) {
      break;
    }
    if (attempt == 1) {
      repeats[0] = 0;
      clues[0] = 0;
    }
  }
}

/* ---------------------------------- flood of networks ---------------------------------- */

// ", mostly ch 6" when at least half of the networks were heard on one channel (the
// radio also hears, weaker, what is sent on the channels next to the one it is on).
static void formatFloodChannel(const NetworkFlood& flood, char* dest, size_t dest_size) {
  uint32_t total = 0;
  uint32_t most = 0;
  int most_channel = 0;
  for (int i = 0; i < NETWORK_CHANNEL_COUNT; i++) {
    total += flood.per_channel[i];
    if (flood.per_channel[i] > most) {
      most = flood.per_channel[i];
      most_channel = i + 1;
    }
  }
  if (total == 0) {
    dest[0] = 0;
  } else if (most >= total - most) {
    snprintf(dest, dest_size, ", mostly ch %d", most_channel);
  } else {
    snprintf(dest, dest_size, ", on several channels");
  }
}

// ", ch 6" for networks of one transmitter (where it was heard loudest), else as above.
static void formatFloodWhere(const NetworkFlood& flood, char* dest, size_t dest_size) {
  if (flood.one_transmitter && channelKnown(flood.clock_channel)) {
    snprintf(dest, dest_size, ", ch %u", (unsigned)flood.clock_channel);
  } else {
    formatFloodChannel(flood, dest, dest_size);
  }
}

static int floodRssi(const NetworkFlood& flood) {
  return flood.one_transmitter && flood.clock_rssi > flood.strongest_rssi ? flood.clock_rssi : flood.strongest_rssi;
}

// "60 networks from one transmitter" when their clocks gave that away, else "60 networks".
static void formatFloodSize(const NetworkFlood& flood, char* dest, size_t dest_size) {
  if (flood.one_transmitter) {
    snprintf(dest, dest_size, "%u networks from one transmitter", (unsigned)flood.clock_networks);
  } else {
    snprintf(dest, dest_size, "%u networks", (unsigned)flood.networks);
  }
}

// ', like ESP32 Marauder ("rick roll" list)', or nothing: what the frames of fake networks
// look like, when they look like those of a known tool.
static void formatLike(uint8_t tool, uint8_t list, char* dest, size_t dest_size) {
  dest[0] = 0;
  if (tool == TOOL_NONE) {
    return;
  }
  if (list != LIST_NONE) {
    snprintf(dest, dest_size, ", like %s (\"%s\" list)", toolName(tool), listName(list));
  } else {
    snprintf(dest, dest_size, ", like %s", toolName(tool));
  }
}

// Adds ', e.g. "name"' when the message stays in one piece with it.
static void appendExample(char* dest, size_t dest_size, size_t used, const char* example) {
  if (example[0] != 0 && used + strlen(example) + 9 <= ONE_MESSAGE_LEN) {
    det::appendText(dest, dest_size, used, ", e.g. \"%s\"", example);
  }
}

void describeFlood(const NetworkFlood& flood, uint32_t now, char* dest, size_t dest_size) {
  char where[28];
  char like[64];
  formatFloodWhere(flood, where, sizeof(where));
  formatLike(flood.tool, flood.list, like, sizeof(like));
  if (flood.one_transmitter) {
    char size[48];
    formatFloodSize(flood, size, sizeof(size));
    size_t used = det::appendText(dest, dest_size, 0, "WIFI ATTACK: network flood, %s%s%s, rssi %d", size, like, where,
                                  floodRssi(flood));
    appendExample(dest, dest_size, used, flood.example);
    return;
  }
  NetworkFlood copy = flood;
  uint32_t recent = copy.recent_new.total(now);
  uint32_t seconds = (now - flood.first_frame_at + 999) / 1000;
  uint32_t window_seconds = 2 * WINDOW_HALF_MILLIS / 1000;
  if (seconds > window_seconds) {
    seconds = window_seconds;
  }
  if (seconds == 0) {
    seconds = 1;
  }
  size_t used = det::appendText(dest, dest_size, 0, "WIFI ATTACK: network flood, %u new networks in %u s%s%s, rssi %d",
                                (unsigned)recent, (unsigned)seconds, like, where, (int)flood.strongest_rssi);
  appendExample(dest, dest_size, used, flood.example);
}

void describeFloodGoingOn(const NetworkFlood& flood, uint32_t now, char* dest, size_t dest_size) {
  char going_for[16];
  char where[28];
  char size[48];
  char like[64];
  det::formatDuration((now - flood.first_frame_at) / 1000, going_for, sizeof(going_for));
  formatFloodWhere(flood, where, sizeof(where));
  formatFloodSize(flood, size, sizeof(size));
  formatLike(flood.tool, flood.list, like, sizeof(like));
  for (int attempt = 0; attempt < 2; attempt++) {
    int len = snprintf(dest, dest_size, "WIFI ATTACK goes on: network flood, %s, %s%s%s, strongest rssi %d", going_for,
                       size, like, where, floodRssi(flood));
    if (len <= (int)ONE_MESSAGE_LEN) {
      break;
    }
    like[0] = 0;   // absurdly large numbers: the extra goes, the message stays in one piece
  }
}

void describeFloodOver(const NetworkFlood& flood, char* dest, size_t dest_size) {
  char lasted[16];
  char where[28];
  char size[48];
  char like[64];
  det::formatDuration((flood.last_frame_at - flood.first_frame_at) / 1000, lasted, sizeof(lasted));
  formatFloodWhere(flood, where, sizeof(where));
  formatFloodSize(flood, size, sizeof(size));
  formatLike(flood.tool, flood.list, like, sizeof(like));
  for (int attempt = 0; attempt < 2; attempt++) {
    int len = snprintf(dest, dest_size, "WIFI ATTACK over: network flood, lasted %s, %s%s%s, strongest rssi %d", lasted,
                       size, like, where, floodRssi(flood));
    if (len <= (int)ONE_MESSAGE_LEN) {
      break;
    }
    like[0] = 0;
  }
}

/* ---------------------------------- one address, many names ---------------------------------- */

// "karma" is the name this attack goes by.
static void formatNamesChannel(const ManyNames& names, char* dest, size_t dest_size) {
  dest[0] = 0;
  if (channelKnown(names.channel)) {
    snprintf(dest, dest_size, ", ch %u", (unsigned)names.channel);
  }
}

void describeNames(const ManyNames& names, char* dest, size_t dest_size) {
  char address[18];
  char where[12];
  formatAddress(names.address, address, sizeof(address));
  formatNamesChannel(names, where, sizeof(where));
  size_t used = det::appendText(dest, dest_size, 0, "WIFI ATTACK: karma, %s gives %u network names%s, rssi %d", address,
                                (unsigned)names.names, where, (int)names.strongest_rssi);
  if (names.examples[0][0] != 0) {
    used = det::appendText(dest, dest_size, used, ", e.g. \"%s\"", names.examples[0]);
    // a second example only when the message stays in one piece
    if (names.examples[1][0] != 0 && used + strlen(names.examples[1]) + 4 <= ONE_MESSAGE_LEN) {
      det::appendText(dest, dest_size, used, ", \"%s\"", names.examples[1]);
    }
  }
}

void describeNamesGoingOn(const ManyNames& names, uint32_t now, char* dest, size_t dest_size) {
  char address[18];
  char where[12];
  char going_for[16];
  formatAddress(names.address, address, sizeof(address));
  formatNamesChannel(names, where, sizeof(where));
  det::formatDuration((now - names.first_frame_at) / 1000, going_for, sizeof(going_for));
  snprintf(dest, dest_size, "WIFI ATTACK goes on: karma, %s, %s, %u network names%s, strongest rssi %d", address,
           going_for, (unsigned)names.names, where, (int)names.strongest_rssi);
}

void describeNamesOver(const ManyNames& names, char* dest, size_t dest_size) {
  char address[18];
  char where[12];
  char lasted[16];
  formatAddress(names.address, address, sizeof(address));
  formatNamesChannel(names, where, sizeof(where));
  det::formatDuration((names.last_frame_at - names.first_frame_at) / 1000, lasted, sizeof(lasted));
  snprintf(dest, dest_size, "WIFI ATTACK over: karma, %s, lasted %s, %u network names%s, strongest rssi %d", address,
           lasted, (unsigned)names.names, where, (int)names.strongest_rssi);
}

/* ------------------------------- a few fake networks ------------------------------- */

// ', like ESP32 Marauder ("rick roll" list)', or ' from a tool (frames numbered alike)'
// when the running number gave them away and it is not a known tool's.
static void formatFakesSource(const FakeNetworks& fakes, char* dest, size_t dest_size) {
  if (fakes.tool == TOOL_NONE) {
    snprintf(dest, dest_size, " from a tool (frames numbered alike)");
  } else {
    formatLike(fakes.tool, fakes.list, dest, dest_size);
  }
}

static void formatFakesChannel(const FakeNetworks& fakes, char* dest, size_t dest_size) {
  dest[0] = 0;
  if (channelKnown(fakes.channel)) {
    snprintf(dest, dest_size, ", ch %u", (unsigned)fakes.channel);
  }
}

void describeFakes(const FakeNetworks& fakes, char* dest, size_t dest_size) {
  char source[64];
  char where[12];
  formatFakesSource(fakes, source, sizeof(source));
  formatFakesChannel(fakes, where, sizeof(where));
  size_t used = det::appendText(dest, dest_size, 0, "WIFI ATTACK: fake networks%s, %u networks%s, rssi %d", source,
                                (unsigned)fakes.networks, where, (int)fakes.strongest_rssi);
  appendExample(dest, dest_size, used, fakes.example);
}

void describeFakesGoingOn(const FakeNetworks& fakes, uint32_t now, char* dest, size_t dest_size) {
  char source[64];
  char where[12];
  char going_for[16];
  formatFakesSource(fakes, source, sizeof(source));
  formatFakesChannel(fakes, where, sizeof(where));
  det::formatDuration((now - fakes.first_frame_at) / 1000, going_for, sizeof(going_for));
  snprintf(dest, dest_size, "WIFI ATTACK goes on: fake networks%s, %s, %u networks%s, strongest rssi %d", source,
           going_for, (unsigned)fakes.networks, where, (int)fakes.strongest_rssi);
}

void describeFakesOver(const FakeNetworks& fakes, char* dest, size_t dest_size) {
  char source[64];
  char where[12];
  char lasted[16];
  formatFakesSource(fakes, source, sizeof(source));
  formatFakesChannel(fakes, where, sizeof(where));
  det::formatDuration((fakes.last_frame_at - fakes.first_frame_at) / 1000, lasted, sizeof(lasted));
  snprintf(dest, dest_size, "WIFI ATTACK over: fake networks%s, lasted %s, %u networks%s, strongest rssi %d", source,
           lasted, (unsigned)fakes.networks, where, (int)fakes.strongest_rssi);
}

/* ------------------------------------ an evil twin ------------------------------------ */

static void formatTwinChannel(const EvilTwin& twin, char* dest, size_t dest_size) {
  dest[0] = 0;
  if (channelKnown(twin.channel)) {
    snprintf(dest, dest_size, " ch %u", (unsigned)twin.channel);
  }
}

void describeTwin(const EvilTwin& twin, char* dest, size_t dest_size) {
  char address[18];
  char where[12];
  formatAddress(twin.address, address, sizeof(address));
  formatTwinChannel(twin, where, sizeof(where));
  size_t used = det::appendText(dest, dest_size, 0, "WIFI ATTACK: evil twin of \"%s\": ", twin.name);
  if (twin.sign == TWIN_STRANGER) {
    used = det::appendText(dest, dest_size, used, "unknown transmitter %s%s, rssi %d", address, where,
                           (int)twin.strongest_rssi);
    if (twin.security == twin.expected_security) {
      det::appendText(dest, dest_size, used, ", %s like yours", securityName(twin.security));
    } else {
      det::appendText(dest, dest_size, used, ", %s (yours: %s)", securityName(twin.security),
                      securityName(twin.expected_security));
    }
  } else if (twin.sign == TWIN_WEAKER) {
    det::appendText(dest, dest_size, used, "its transmitter %s%s, rssi %d, is now %s instead of %s", address, where,
                    (int)twin.strongest_rssi, securityName(twin.security), securityName(twin.expected_security));
  } else {
    det::appendText(dest, dest_size, used, "copy of its transmitter %s%s (two clocks), rssi %d", address, where,
                    (int)twin.strongest_rssi);
  }
}

// 'unknown transmitter AA:BB:CC:DD:EE:FF ch 6'
static void formatTwinWho(const EvilTwin& twin, char* dest, size_t dest_size) {
  char address[18];
  char where[12];
  formatAddress(twin.address, address, sizeof(address));
  formatTwinChannel(twin, where, sizeof(where));
  const char* what = twin.sign == TWIN_STRANGER ? "unknown transmitter"
                     : twin.sign == TWIN_WEAKER ? "weaker protection from"
                                                : "copy of transmitter";
  snprintf(dest, dest_size, "%s %s%s", what, address, where);
}

void describeTwinGoingOn(const EvilTwin& twin, uint32_t now, char* dest, size_t dest_size) {
  char who[64];
  char going_for[16];
  formatTwinWho(twin, who, sizeof(who));
  det::formatDuration((now - twin.first_frame_at) / 1000, going_for, sizeof(going_for));
  snprintf(dest, dest_size, "WIFI ATTACK goes on: evil twin of \"%s\", %s, %s, strongest rssi %d", twin.name, going_for,
           who, (int)twin.strongest_rssi);
}

void describeTwinOver(const EvilTwin& twin, char* dest, size_t dest_size) {
  char who[64];
  char lasted[16];
  formatTwinWho(twin, who, sizeof(who));
  det::formatDuration((twin.last_frame_at - twin.first_frame_at) / 1000, lasted, sizeof(lasted));
  snprintf(dest, dest_size, "WIFI ATTACK over: evil twin of \"%s\", lasted %s, %s, strongest rssi %d", twin.name, lasted,
           who, (int)twin.strongest_rssi);
}

/* ---------------------------------- a tool nearby ---------------------------------- */

static void formatToolChannel(const ToolNearby& tool, char* dest, size_t dest_size) {
  dest[0] = 0;
  if (channelKnown(tool.channel)) {
    snprintf(dest, dest_size, ", ch %u", (unsigned)tool.channel);
  }
}

void describeTool(const ToolNearby& tool, char* dest, size_t dest_size) {
  char where[12];
  formatToolChannel(tool, where, sizeof(where));
  if (tool.own_network) {
    char address[18];
    formatAddress(tool.address, address, sizeof(address));
    snprintf(dest, dest_size, "WIFI TOOL: network \"%s\" %s%s, rssi %d, the default name of %s", tool.name, address,
             where[0] != 0 ? where + 1 : "", (int)tool.strongest_rssi, toolName(tool.tool));
    return;
  }
  size_t used = det::appendText(dest, dest_size, 0, "WIFI TOOL: %s nearby", toolName(tool.tool));
  if (tool.name[0] != 0) {
    used = det::appendText(dest, dest_size, used, ", name \"%s\"", tool.name);
  }
  det::appendText(dest, dest_size, used, "%s, rssi %d", where, (int)tool.strongest_rssi);
}

// 'network "pwned" (ESP8266 Deauther)', or 'Pwnagotchi "pwny"'
static void formatToolWho(const ToolNearby& tool, char* dest, size_t dest_size) {
  if (tool.own_network) {
    snprintf(dest, dest_size, "network \"%s\" (%s)", tool.name, toolName(tool.tool));
  } else if (tool.name[0] != 0) {
    snprintf(dest, dest_size, "%s \"%s\"", toolName(tool.tool), tool.name);
  } else {
    snprintf(dest, dest_size, "%s", toolName(tool.tool));
  }
}

void describeToolStillHere(const ToolNearby& tool, uint32_t now, char* dest, size_t dest_size) {
  char who[80];
  char where[12];
  char here_for[16];
  formatToolWho(tool, who, sizeof(who));
  formatToolChannel(tool, where, sizeof(where));
  det::formatDuration((now - tool.first_frame_at) / 1000, here_for, sizeof(here_for));
  snprintf(dest, dest_size, "WIFI TOOL still here: %s, %s%s, strongest rssi %d", who, here_for, where,
           (int)tool.strongest_rssi);
}

void describeToolGone(const ToolNearby& tool, char* dest, size_t dest_size) {
  char who[80];
  char seen_for[16];
  formatToolWho(tool, who, sizeof(who));
  det::formatDuration((tool.last_frame_at - tool.first_frame_at) / 1000, seen_for, sizeof(seen_for));
  snprintf(dest, dest_size, "WIFI TOOL gone: %s, seen for %s, strongest rssi %d", who, seen_for,
           (int)tool.strongest_rssi);
}

enum AttackText : uint8_t {
  TEXT_BEGINS,
  TEXT_GOES_ON,
  TEXT_OVER,
};

// The text for an attack of any kind. 'attack' is the Incident, NetworkFlood or ManyNames that 'kind' says.
static void describe(const AttackLife& attack, AttackKind kind, AttackText which, uint32_t now, char* dest,
                     size_t dest_size) {
  if (kind == ATTACK_EVIL_TWIN) {
    const EvilTwin& twin = static_cast<const EvilTwin&>(attack);
    if (which == TEXT_BEGINS) {
      describeTwin(twin, dest, dest_size);
    } else if (which == TEXT_GOES_ON) {
      describeTwinGoingOn(twin, now, dest, dest_size);
    } else {
      describeTwinOver(twin, dest, dest_size);
    }
    return;
  }
  if (kind == TOOL_NEARBY) {
    const ToolNearby& tool = static_cast<const ToolNearby&>(attack);
    if (which == TEXT_BEGINS) {
      describeTool(tool, dest, dest_size);
    } else if (which == TEXT_GOES_ON) {
      describeToolStillHere(tool, now, dest, dest_size);
    } else {
      describeToolGone(tool, dest, dest_size);
    }
    return;
  }
  if (kind == ATTACK_FAKE_NETWORKS) {
    const FakeNetworks& fakes = static_cast<const FakeNetworks&>(attack);
    if (which == TEXT_BEGINS) {
      describeFakes(fakes, dest, dest_size);
    } else if (which == TEXT_GOES_ON) {
      describeFakesGoingOn(fakes, now, dest, dest_size);
    } else {
      describeFakesOver(fakes, dest, dest_size);
    }
    return;
  }
  if (kind == ATTACK_MANY_NAMES) {
    const ManyNames& names = static_cast<const ManyNames&>(attack);
    if (which == TEXT_BEGINS) {
      describeNames(names, dest, dest_size);
    } else if (which == TEXT_GOES_ON) {
      describeNamesGoingOn(names, now, dest, dest_size);
    } else {
      describeNamesOver(names, dest, dest_size);
    }
    return;
  }
  if (kind == ATTACK_NETWORK_FLOOD) {
    const NetworkFlood& flood = static_cast<const NetworkFlood&>(attack);
    if (which == TEXT_BEGINS) {
      describeFlood(flood, now, dest, dest_size);
    } else if (which == TEXT_GOES_ON) {
      describeFloodGoingOn(flood, now, dest, dest_size);
    } else {
      describeFloodOver(flood, dest, dest_size);
    }
    return;
  }
  const Incident& incident = static_cast<const Incident&>(attack);
  bool many_networks = kind == ATTACK_ON_MANY_NETWORKS;
  if (which == TEXT_BEGINS) {
    describeAttack(incident, many_networks, now, dest, dest_size);
  } else if (which == TEXT_GOES_ON) {
    describeAttackGoingOn(incident, many_networks, now, dest, dest_size);
  } else {
    describeAttackOver(incident, many_networks, dest, dest_size);
  }
}

static bool isAttack(const AttackLife& attack) {
  return attack.state == INCIDENT_ATTACK_NEW || attack.state == INCIDENT_ATTACK;
}

// Frames again for an attack that had gone quiet and whose summary has not gone out yet:
// it goes on, counted as one more burst.
static void comesBack(AttackLife& attack) {
  if (attack.state != INCIDENT_OVER) {
    return;
  }
  attack.state = attack.announced ? INCIDENT_ATTACK : INCIDENT_ATTACK_NEW;
  if (attack.bursts < 0xFFFF) {
    attack.bursts++;
  }
}

// ', 12 bursts' at the end of a text that has room for it.
static void appendBursts(const AttackLife& attack, char* dest, size_t dest_size) {
  if (attack.bursts == 0) {
    return;
  }
  char extra[24];
  int extra_len = snprintf(extra, sizeof(extra), ", %u bursts", (unsigned)attack.bursts + 1);
  size_t len = strlen(dest);
  if (len + (size_t)extra_len <= ONE_MESSAGE_LEN && len + (size_t)extra_len < dest_size) {
    memcpy(dest + len, extra, (size_t)extra_len + 1);
  }
}

/* ----------------------------------- GuardModule ----------------------------------- */

static const char STORAGE_DAMAGED_NOTE[] = "storage: a damaged file was ignored";

GuardModule::GuardModule(det::ScanBackend& backend, GuardStore& store)
    : _backend(backend), _store(store), _running(false), _first_loop_done(false), _autostart_pending(false),
      _autostart_at(0), _now(0), _started_at(0), _taken_at(0), _learning(false), _learning_since(0),
      _scan_valid(false), _scanning(false),
      _scan_started(0), _learn_index(-1), _networks_total(0), _one_clock_now(0), _alerts_sent(0), _stats(NULL),
      _clock(NULL), _stats_save_millis(det::STATS_SAVE_MILLIS), _totals_changed(false), _totals_saved_at(0),
      _totals_save_failed(false), _counted_at(0), _counted_millis(0), _events(NULL), _budget(&_own_budget),
      _wanted(false), _paused(false), _resumed(false), _start_delay(GUARD_AUTOSTART_DELAY_MILLIS) {
  memset(_totals, 0, sizeof(_totals));
  _since.begin(0, 0);
  memset(&_watched, 0, sizeof(_watched));
  memset(_twins, 0, sizeof(_twins));
  memset(_restarts, 0, sizeof(_restarts));
  memset(&_scan, 0, sizeof(_scan));
  memset(_incidents, 0, sizeof(_incidents));
  memset(&_many, 0, sizeof(_many));
  memset(&_flood, 0, sizeof(_flood));
  memset(&_names, 0, sizeof(_names));
  memset(&_fakes, 0, sizeof(_fakes));
  memset(_tools, 0, sizeof(_tools));
}

void GuardModule::begin() {
  _store.load(_settings);   // defaults stay when nothing valid is stored
  _store.loadWatchList(_watched);   // empty when nothing valid is stored
  _autostart_pending = _settings.autostart;
  _wanted = _settings.autostart;
  loadTotals();
}

void GuardModule::pause() {
  if (_paused) {
    return;
  }
  _autostart_pending = false;
  if (_running) {
    stop("the work moved to the other board");
  }
  if (_totals_changed) {
    saveTotals();   // (stop() has written them when it ran: this is for a reset while off)
  }
  _paused = true;
}

void GuardModule::resume(bool work) {
  if (_running) {
    stop("guard restarted");   // (not paused before: start afresh all the same)
  }
  _paused = false;

  // Everything that came from the files is read again: the other board may have changed it.
  _store.reopen();
  if (_stats != NULL) {
    _stats->reopen();
  }
  _settings = GuardSettings();
  begin();

  _wanted = work;
  _autostart_pending = work;
  _resumed = true;
  _start_delay = GUARD_RESUME_DELAY_MILLIS;
  _first_loop_done = false;   // the delay counts from the next loop() pass
}

bool GuardModule::describeState(char* text, size_t size) const {
  if (_paused) {
    return false;   // the work is on the detector unit, which tells its state itself
  }
  snprintf(text, size, "guard %s", _running ? "ON" : "OFF");
  return true;
}

void GuardModule::help(cmdch::Reply& reply) {
  reply.line("guard - WiFi attack watch; guard on|off");
  reply.line("guard list - attacks going on now, attack tools nearby");
  reply.line("guard autostart on|off; guard stats [reset] - counters since the last reset");
  reply.line("guard log [n|day|clear] - log of attacks, kept in flash");
  reply.line("guard scan - networks on the air; guard watch [n] | unwatch n | learn n - watched networks");
}

// The reports of the radio side are large (together about 1 kB). They live in functions of
// their own, which the compiler must not merge into their callers: start() goes on into the
// start of the WiFi driver and loop() into the sending of alerts, both deep in the stack.
#if defined(__GNUC__)
#define GUARD_OWN_STACK_FRAME __attribute__((noinline))
#else
#define GUARD_OWN_STACK_FRAME
#endif

// Nothing counted before this moment is ours.
GUARD_OWN_STACK_FRAME void GuardModule::dropWhatTheRadioCounted() {
  {
    DisconnectReport stale;
    _backend.takeDisconnects(stale);
  }
  {
    NetworkReport stale_networks;
    _backend.takeNetworks(stale_networks, _now);
  }
  {
    ToolReport stale_tools;
    _backend.takeTools(stale_tools, _now);
  }
  {
    WatchReport stale_watch;
    _backend.takeWatch(stale_watch);
  }
}

// What the radio side counted since the last visit goes into the attacks followed here.
GUARD_OWN_STACK_FRAME void GuardModule::takeFromRadio() {
  {
    DisconnectReport report;
    if (_backend.takeDisconnects(report)) {
      absorb(report);
    }
  }
  {
    NetworkReport networks;
    if (_backend.takeNetworks(networks, _now)) {
      absorbNetworks(networks);
    }
  }
  {
    ToolReport tools;   // after the networks: a flood found there takes the fake networks found here
    if (_backend.takeTools(tools, _now)) {
      absorbTools(tools);
    }
  }
  {
    WatchReport watch;
    if (_watched.count > 0 && _backend.takeWatch(watch)) {
      absorbWatch(watch);
    }
  }
}

bool GuardModule::start() {
  if (!_backend.startWifi()) {
    return false;
  }
  _backend.setGuardListening(true);
  _backend.setWatchList(_watched);
  dropWhatTheRadioCounted();
  _one_clock_now = 0;
  _learning = true;
  _learning_since = _now;
  _running = true;
  _started_at = _now;
  _taken_at = _now;
  _counted_at = _now;
  _counted_millis = 0;
  return true;
}

void GuardModule::stop(const char* reason) {
  if (_running) {
    // What is going on is not followed further: the log gets what is known of it.
    for (int i = 0; i < INCIDENT_CAPACITY; i++) {
      logStopped(_incidents[i], ATTACK_ON_NETWORK, reason);
    }
    logStopped(_many, ATTACK_ON_MANY_NETWORKS, reason);
    logStopped(_flood, ATTACK_NETWORK_FLOOD, reason);
    logStopped(_names, ATTACK_MANY_NAMES, reason);
    logStopped(_fakes, ATTACK_FAKE_NETWORKS, reason);
    for (int i = 0; i < WATCH_CAPACITY * TWIN_SIGN_COUNT; i++) {
      logStopped(_twins[i], ATTACK_EVIL_TWIN, reason);
    }
    for (int i = 0; i < TOOL_CAPACITY; i++) {
      logStopped(_tools[i], TOOL_NEARBY, reason);
    }
    for (uint8_t i = 0; i < _watched.count && i < WATCH_CAPACITY; i++) {
      if (_restarts[i].pending) {
        char text[cmdch::MAX_MESSAGE_LEN];
        restartText(i, text, sizeof(text));
        logEvent(evlog::EVENT_RESTART, text, _now - _restarts[i].first_at);
      }
    }
    addWatchingTime();
    saveTotals();   // the other board, or the next start, goes on from here
  }
  _backend.setGuardListening(false);
  _backend.stopWifi();
  _running = false;
  memset(_incidents, 0, sizeof(_incidents));   // no summaries: we stopped listening ourselves
  memset(&_many, 0, sizeof(_many));
  memset(&_flood, 0, sizeof(_flood));
  memset(&_names, 0, sizeof(_names));
  memset(&_fakes, 0, sizeof(_fakes));
  memset(_tools, 0, sizeof(_tools));
  memset(_twins, 0, sizeof(_twins));
  memset(_restarts, 0, sizeof(_restarts));
  _scanning = false;   // a scan that was running gives no list
  _scan_valid = false;
  _learn_index = -1;
  _one_clock_now = 0;
}

int GuardModule::attacksNow() const {
  int count = 0;
  for (int i = 0; i < INCIDENT_CAPACITY; i++) {
    if (isAttack(_incidents[i])) {
      count++;
    }
  }
  if (isAttack(_many)) {
    count++;
  }
  if (isAttack(_flood)) {
    count++;
  }
  if (isAttack(_names)) {
    count++;
  }
  if (isAttack(_fakes)) {
    count++;
  }
  for (int i = 0; i < WATCH_CAPACITY * TWIN_SIGN_COUNT; i++) {
    if (isAttack(_twins[i])) {
      count++;
    }
  }
  return count;
}

int GuardModule::toolsNearby() const {
  int count = 0;
  for (int i = 0; i < TOOL_CAPACITY; i++) {
    if (isAttack(_tools[i])) {
      count++;
    }
  }
  return count;
}

void GuardModule::showStatus(cmdch::Reply& reply) {
  const char* autostart = _settings.autostart ? "on" : "off";
  if (!_running) {
    reply.printf("guard OFF, autostart %s", autostart);
    if (_store.damagedDataFound()) {
      reply.line(STORAGE_DAMAGED_NOTE);
    }
    return;
  }
  char running_for[16];
  det::formatDuration((_now - _started_at) / 1000, running_for, sizeof(running_for));
  reply.printf("guard ON, autostart %s, running %s", autostart, running_for);
  // The counts are those since the last 'guard stats reset', over restarts and both boards.
  addWatchingTime();
  char counting[96];
  describeCounting(counting, sizeof(counting));
  reply.line(counting);
  reply.printf("disconnect frames: %u (%u to all devices), repeats: %u", (unsigned)_totals[GUARD_TOTAL_FRAMES],
               (unsigned)_totals[GUARD_TOTAL_TO_EVERYONE], (unsigned)_totals[GUARD_TOTAL_REPEATS]);
  if (_one_clock_now >= 2) {   // normal up to a handful: a router that announces several names
    reply.printf("networks heard: %u%s, most sharing a clock: %u", (unsigned)_networks_total,
                 _learning ? " (learning)" : "", (unsigned)_one_clock_now);
  } else {
    reply.printf("networks heard: %u%s", (unsigned)_networks_total, _learning ? " (learning)" : "");
  }
  if (toolsNearby() > 0) {
    reply.printf("attacks now: %d | tools nearby: %d | alerts: %u", attacksNow(), toolsNearby(),
                 (unsigned)_totals[GUARD_TOTAL_ALERTS]);
  } else {
    reply.printf("attacks now: %d | alerts: %u", attacksNow(), (unsigned)_totals[GUARD_TOTAL_ALERTS]);
  }
  if (_watched.count > 0) {
    reply.printf("watched networks: %u", (unsigned)_watched.count);
  }
  if (_totals_save_failed) {
    reply.line("counters NOT saved: storage error");
  }
  if (_store.damagedDataFound()) {
    reply.line(STORAGE_DAMAGED_NOTE);
  }
}

/* ------------------------------ counters kept in flash ------------------------------ */

void GuardModule::loadTotals() {
  uint32_t now_epoch = _clock != NULL ? _clock->epochSeconds() : 0;
  bool stored = _stats != NULL && _stats->load(det::STATS_PART_GUARD, _totals, GUARD_TOTAL_COUNT);
  if (stored) {
    _since.epoch = _totals[GUARD_TOTAL_SINCE];   // 0: began while the clock was not set; estimated once it is
    _since.pending = false;
    _totals_changed = false;
  } else {
    memset(_totals, 0, sizeof(_totals));
    _since.begin(_now, now_epoch);
    _totals[GUARD_TOTAL_SINCE] = _since.epoch;
    _totals_changed = _stats != NULL;
  }
  _totals_saved_at = _now;
  _totals_save_failed = false;
}

void GuardModule::addWatchingTime() {
  if (!_running) {
    return;
  }
  uint32_t elapsed = _now - _counted_at + _counted_millis;
  if (elapsed >= 1000) {
    _totals[GUARD_TOTAL_SECONDS] += elapsed / 1000;
    _totals_changed = true;
  }
  _counted_millis = elapsed % 1000;
  _counted_at = _now;
}

bool GuardModule::saveTotals() {
  _totals_changed = false;
  _totals_saved_at = _now;
  if (_stats == NULL) {
    return true;
  }
  _totals[GUARD_TOTAL_SINCE] = _since.epoch;
  _totals_save_failed = !_stats->save(det::STATS_PART_GUARD, _totals, GUARD_TOTAL_COUNT);
  return !_totals_save_failed;
}

void GuardModule::saveTotalsWhenDue() {
  if (_stats != NULL && _totals_changed && _now - _totals_saved_at >= _stats_save_millis) {
    addWatchingTime();
    saveTotals();
  }
}

// A count that began while the clock was not set gets its start once the clock is set.
void GuardModule::settleSince() {
  if (_since.epoch != 0 || _clock == NULL) {
    return;
  }
  uint32_t epoch_now = _clock->epochSeconds();
  if (_since.settle(_now, epoch_now)) {
    _totals_changed = true;
  } else if (epoch_now != 0 && !_since.pending) {
    // begun in an earlier run: it is at least as old as the time spent watching since
    addWatchingTime();
    uint32_t watched_for = _totals[GUARD_TOTAL_SECONDS];
    _since.epoch = epoch_now > watched_for ? epoch_now - watched_for : 1;
    _totals[GUARD_TOTAL_SINCE_ESTIMATED] = 1;
    _totals_changed = true;
  }
}

// "counting since 2026-12-16 21:04 UTC, watching 3d 04h"
void GuardModule::describeCounting(char* dest, size_t dest_size) {
  char watching[16];
  det::formatDuration(_totals[GUARD_TOTAL_SECONDS], watching, sizeof(watching));
  if (_since.epoch != 0) {
    char when[24];
    char zone[16];
    det::formatDateTime(det::localTime(_since.epoch), true, when, sizeof(when));
    det::formatZoneAt(_since.epoch, zone, sizeof(zone));
    snprintf(dest, dest_size, "counting since %s%s %s, watching %s, attacks %u",
             _totals[GUARD_TOTAL_SINCE_ESTIMATED] != 0 ? "before " : "", when, zone, watching,
             (unsigned)_totals[GUARD_TOTAL_ATTACKS]);
  } else if (_since.pending) {
    char counting_for[16];
    det::formatDuration((_now - _since.began_millis) / 1000, counting_for, sizeof(counting_for));
    snprintf(dest, dest_size, "counting for %s (clock not set), watching %s, attacks %u", counting_for, watching,
             (unsigned)_totals[GUARD_TOTAL_ATTACKS]);
  } else {
    snprintf(dest, dest_size, "counting since: not known (clock not set), watching %s, attacks %u", watching,
             (unsigned)_totals[GUARD_TOTAL_ATTACKS]);
  }
}

void GuardModule::showTotals(cmdch::Reply& reply) {
  char counting[96];
  describeCounting(counting, sizeof(counting));
  reply.line(counting);
  reply.printf("totals: disconnect frames %u (%u to all devices), repeats %u, alerts %u",
               (unsigned)_totals[GUARD_TOTAL_FRAMES], (unsigned)_totals[GUARD_TOTAL_TO_EVERYONE],
               (unsigned)_totals[GUARD_TOTAL_REPEATS], (unsigned)_totals[GUARD_TOTAL_ALERTS]);
}

void GuardModule::statsCommand(const char* value, cmdch::Reply& reply) {
  if (value[0] == 0) {
    addWatchingTime();
    showTotals(reply);
    return;
  }
  if (strcmp(value, "reset") != 0) {
    reply.line("Usage: guard stats [reset]");
    return;
  }
  memset(_totals, 0, sizeof(_totals));
  _since.begin(_now, _clock != NULL ? _clock->epochSeconds() : 0);
  _counted_at = _now;
  _counted_millis = 0;
  _totals_changed = true;
  reply.printf("Guard counters reset%s", saveTotals() ? "" : " (NOT saved: storage error)");
}

/* ---------------------------------------- the log ---------------------------------------- */

void GuardModule::logEvent(uint8_t kind, const char* text, uint32_t age_millis) {
  if (_events != NULL) {
    _events->record(kind, text, age_millis);
  }
}

// The beginning of an attack, once: when its alert goes out, or when it is over before that
// could happen (the limit on alerts held it back). Dated to its first frame.
void GuardModule::logBegin(AttackLife& attack, AttackKind kind) {
  if (attack.logged) {
    return;
  }
  attack.logged = true;
  if (kind != TOOL_NEARBY) {
    _totals[GUARD_TOTAL_ATTACKS]++;
    _totals_changed = true;
  }
  char text[cmdch::MAX_MESSAGE_LEN];
  describe(attack, kind, TEXT_BEGINS, _now, text, sizeof(text));
  logEvent(evlog::EVENT_BEGINS, text, _now - attack.first_frame_at);
}

// An attack the guard stops following: one that was over has its summary logged, one that
// went on is logged as not followed further, with what was known of it.
void GuardModule::logStopped(AttackLife& attack, AttackKind kind, const char* reason) {
  if (attack.state != INCIDENT_ATTACK_NEW && attack.state != INCIDENT_ATTACK && attack.state != INCIDENT_OVER) {
    return;
  }
  logBegin(attack, kind);
  char text[cmdch::MAX_MESSAGE_LEN];
  if (attack.state == INCIDENT_OVER) {
    describe(attack, kind, TEXT_OVER, _now, text, sizeof(text));
    appendBursts(attack, text, sizeof(text));
    logEvent(evlog::EVENT_OVER, text, _now - attack.last_frame_at);
    return;
  }
  char going_on[cmdch::MAX_MESSAGE_LEN];
  describe(attack, kind, TEXT_GOES_ON, _now, going_on, sizeof(going_on));
  const char* body = strstr(going_on, ": ");
  snprintf(text, sizeof(text), "%s not followed further (%s): %s", kind == TOOL_NEARBY ? "WIFI TOOL" : "WIFI ATTACK",
           reason, body != NULL ? body + 2 : going_on);
  logEvent(evlog::EVENT_INTERRUPTED, text, 0);
}

void GuardModule::showList(cmdch::Reply& reply) {
  int shown = 0;
  char text[cmdch::MAX_MESSAGE_LEN];
  for (int i = 0; i < INCIDENT_CAPACITY + 4 + TOOL_CAPACITY + WATCH_CAPACITY * TWIN_SIGN_COUNT; i++) {
    AttackKind kind;
    const AttackLife* entry;
    if (i < INCIDENT_CAPACITY) {
      kind = ATTACK_ON_NETWORK;
      entry = &_incidents[i];
    } else if (i == INCIDENT_CAPACITY) {
      kind = ATTACK_ON_MANY_NETWORKS;
      entry = &_many;
    } else if (i == INCIDENT_CAPACITY + 1) {
      kind = ATTACK_NETWORK_FLOOD;
      entry = &_flood;
    } else if (i == INCIDENT_CAPACITY + 2) {
      kind = ATTACK_MANY_NAMES;
      entry = &_names;
    } else if (i == INCIDENT_CAPACITY + 3) {
      kind = ATTACK_FAKE_NETWORKS;
      entry = &_fakes;
    } else if (i < INCIDENT_CAPACITY + 4 + TOOL_CAPACITY) {
      kind = TOOL_NEARBY;
      entry = &_tools[i - INCIDENT_CAPACITY - 4];
    } else {
      kind = ATTACK_EVIL_TWIN;
      entry = &_twins[i - INCIDENT_CAPACITY - 4 - TOOL_CAPACITY];
    }
    const AttackLife& attack = *entry;
    if (!isAttack(attack)) {
      continue;
    }
    // the same wording as the reminder, without its heading
    describe(attack, kind, TEXT_GOES_ON, _now, text, sizeof(text));
    const char* body = strstr(text, ": ");
    reply.printf("%d. %s", ++shown, body != NULL ? body + 2 : text);
  }
  if (shown == 0) {
    reply.line(_running ? "No attacks now" : "No attacks: guard is OFF");
  }
}

static unsigned chosenNumber(const char* value, unsigned count);

// Copies the next word of 'text' in lower case and returns what follows it.
static const char* nextWord(const char* text, char* dest, size_t dest_size) {
  while (*text == ' ' || *text == '\t') {
    text++;
  }
  size_t len = 0;
  while (*text != 0 && *text != ' ' && *text != '\t') {
    if (len < dest_size - 1) {
      dest[len++] = *text >= 'A' && *text <= 'Z' ? (char)(*text + ('a' - 'A')) : *text;
    }
    text++;
  }
  dest[len] = 0;
  return text;
}

bool GuardModule::handleCommand(const char* command, const char* args, cmdch::Reply& reply) {
  if (strcmp(command, "guard") != 0) {
    return false;
  }
  // the first two words of the arguments, lower case
  char sub[16];
  char value[16];
  const char* rest = nextWord(args, sub, sizeof(sub));
  nextWord(rest, value, sizeof(value));

  if (_paused) {   // (the commands go to the other board then: this is not expected to show)
    reply.line("Guard is paused: the detector unit has taken over");
  } else if (sub[0] == 0) {
    showStatus(reply);
  } else if (strcmp(sub, "on") == 0) {
    _wanted = true;   // also when the radio refuses: another board may be able to
    _autostart_pending = false;
    if (_running) {
      reply.line("Guard is already ON");
    } else if (start()) {
      reply.line("Guard ON: watching WiFi for attacks");
      logEvent(evlog::EVENT_NOTE, "Guard ON", 0);
    } else {
      reply.printf("Guard NOT started: wifi unavailable (%s)", _backend.wifiError());
    }
  } else if (strcmp(sub, "off") == 0) {
    _wanted = false;
    _autostart_pending = false;
    if (_running) {
      stop("guard off");
      logEvent(evlog::EVENT_NOTE, "Guard OFF", 0);
      reply.line("Guard OFF");
    } else {
      reply.line("Guard is already OFF");
    }
  } else if (strcmp(sub, "list") == 0) {
    showList(reply);
  } else if (strcmp(sub, "stats") == 0) {
    statsCommand(value, reply);
  } else if (strcmp(sub, "scan") == 0) {
    startScan(reply, -1);
  } else if (strcmp(sub, "watch") == 0) {
    if (value[0] == 0) {
      showWatched(reply);
    } else {
      watchFromScan(value, reply);
    }
  } else if (strcmp(sub, "unwatch") == 0) {
    unwatch(value, reply);
  } else if (strcmp(sub, "learn") == 0) {
    unsigned number = chosenNumber(value, _watched.count);
    if (number == 0) {
      reply.line("Usage: guard learn <number of the watched network>");
    } else {
      startScan(reply, (int)number - 1);
    }
  } else if (strcmp(sub, "autostart") == 0) {
    bool on = strcmp(value, "on") == 0;
    if (!on && strcmp(value, "off") != 0) {
      reply.line("Usage: guard autostart on|off");
    } else {
      _settings.autostart = on;
      reply.printf("Guard autostart %s%s", on ? "on" : "off",
                   _store.save(_settings) ? "" : " (NOT saved: storage error)");
    }
  } else {
    reply.line("Usage: guard [on|off|list|scan|stats|log] | guard watch [n] | guard unwatch n | guard learn n | "
               "guard autostart on|off");
  }
  return true;
}

bool GuardModule::allowAlert() {
  if (!_budget->allow(_now)) {
    return false;
  }
  _alerts_sent++;
  _totals[GUARD_TOTAL_ALERTS]++;
  _totals_changed = true;
  return true;
}

// The name and the channel the network announces, as soon as the radio side knows them
// (with a detector unit, the board whose radio heard the network tells them a moment later).
void GuardModule::askNetworkName(Incident& incident) {
  if (incident.name[0] != 0 && incident.network_channel != 0) {
    return;
  }
  if (incident.name_asked && _now - incident.name_asked_at < NAME_ASK_MILLIS) {
    return;
  }
  incident.name_asked = true;
  incident.name_asked_at = _now;
  NetworkName known;
  if (!_backend.findNetworkName(incident.network, known)) {
    return;
  }
  if (known.name[0] != 0) {
    memcpy(incident.name, known.name, sizeof(incident.name));
    incident.name[sizeof(incident.name) - 1] = 0;
  }
  if (known.channel != 0) {
    incident.network_channel = known.channel;
  }
}

Incident* GuardModule::findIncident(const uint8_t* network) {
  for (int i = 0; i < INCIDENT_CAPACITY; i++) {
    if (_incidents[i].state != INCIDENT_FREE && memcmp(_incidents[i].network, network, 6) == 0) {
      return &_incidents[i];
    }
  }
  return NULL;
}

// The entry of a network: its own, or a new one in a free place, or in the place of the
// network that has been quiet the longest without being under attack. NULL when every
// place is taken by an attack or a network heard just now.
Incident* GuardModule::incidentFor(const uint8_t* network) {
  Incident* free_place = NULL;
  Incident* quietest = NULL;
  for (int i = 0; i < INCIDENT_CAPACITY; i++) {
    Incident& incident = _incidents[i];
    if (incident.state == INCIDENT_FREE) {
      if (free_place == NULL) {
        free_place = &incident;
      }
      continue;
    }
    if (memcmp(incident.network, network, 6) == 0) {
      return &incident;
    }
    if (incident.state == INCIDENT_WATCHED && incident.last_frame_at != _now &&
        (quietest == NULL || _now - incident.last_frame_at > _now - quietest->last_frame_at)) {
      quietest = &incident;
    }
  }
  Incident* place = free_place != NULL ? free_place : quietest;
  if (place == NULL) {
    return NULL;
  }
  memset(place, 0, sizeof(*place));
  memcpy(place->network, network, 6);
  place->state = INCIDENT_WATCHED;
  place->first_frame_at = _now;
  place->strongest_rssi = -128;
  return place;
}

void GuardModule::count(Incident& incident, const DisconnectBucket& heard) {
  if (incident.state == INCIDENT_FREE) {   // (the entry for "many networks" starts here)
    memset(&incident, 0, sizeof(incident));
    incident.state = INCIDENT_WATCHED;
    incident.first_frame_at = _now;
    incident.strongest_rssi = -128;
  }
  incident.last_frame_at = _now;
  if (heard.frames > 0) {   // do all its frames carry one running number?
    if (incident.frames == 0) {
      incident.sequence = heard.sequence;
      incident.sequences_differ = heard.sequences_differ;
    } else if (heard.sequences_differ || heard.sequence != incident.sequence) {
      incident.sequences_differ = true;
    }
  }
  incident.frames += heard.frames;
  incident.to_everyone += heard.to_everyone;
  incident.deauth += heard.deauth;
  incident.from_network += heard.from_network;
  incident.repeats += heard.repeats;
  if (heard.reason != 0) {
    if (incident.reason != 0 && incident.reason != heard.reason) {
      incident.reasons_differ = true;
    }
    incident.reason = heard.reason;
  }
  if (heard.reasons_differ) {
    incident.reasons_differ = true;
  }
  if (heard.strongest_rssi > incident.strongest_rssi) {
    incident.strongest_rssi = heard.strongest_rssi;
  }
  incident.recent_frames.add(_now, heard.frames);
  incident.recent_to_everyone.add(_now, heard.to_everyone);
  comesBack(incident);   // it is back before we said it was over
}

void GuardModule::absorb(const DisconnectReport& report) {
  for (int i = 0; i < report.count; i++) {
    const DisconnectBucket& bucket = report.buckets[i];
    _totals[GUARD_TOTAL_FRAMES] += bucket.frames;
    _totals[GUARD_TOTAL_TO_EVERYONE] += bucket.to_everyone;
    _totals[GUARD_TOTAL_REPEATS] += bucket.repeats;
    _totals_changed = true;

    if (bucket.frames == 0) {
      // nothing but repetitions of frames counted before: they belong to an entry that
      // exists, and open no new one
      Incident* known = findIncident(bucket.network);
      if (known != NULL) {
        known->repeats += bucket.repeats;
      }
      continue;
    }

    Incident* incident = incidentFor(bucket.network);
    if (incident != NULL) {
      if (bucket.strongest_rssi >= incident->strongest_rssi) {
        incident->channel = bucket.channel;   // the loudest reception tells the real channel
      }
      askNetworkName(*incident);
      count(*incident, bucket);
      if (incident->state == INCIDENT_WATCHED &&
          (incident->recent_frames.total(_now) >= FLOOD_FRAMES ||
           incident->recent_to_everyone.total(_now) >= FLOOD_FRAMES_TO_EVERYONE)) {
        incident->state = INCIDENT_ATTACK_NEW;
      }
    }
    // Frames about a network that is not under attack by itself also count towards
    // "many networks": an attacker can spread the frames thinly over a lot of them.
    bool own_attack = incident != NULL && incident->state != INCIDENT_WATCHED;
    if (!own_attack) {
      count(_many, bucket);
    }
  }
  if (report.other_frames > 0) {
    _totals[GUARD_TOTAL_FRAMES] += report.other_frames;
    _totals_changed = true;
    DisconnectBucket others;   // the frames about networks beyond the table, as one lot
    memset(&others, 0, sizeof(others));
    others.frames = report.other_frames > 0xFFFF ? 0xFFFF : (uint16_t)report.other_frames;
    others.deauth = others.frames;
    others.strongest_rssi = report.other_strongest_rssi;
    count(_many, others);
  }
  if (_many.state == INCIDENT_WATCHED && _many.recent_frames.total(_now) >= FLOOD_FRAMES_MANY_NETWORKS) {
    _many.state = INCIDENT_ATTACK_NEW;
  }
}

// One address under many network names.
void GuardModule::absorbNames(const NetworkReport& report) {
  // (heard just now: names given within the last minute stay "recent" after it has stopped)
  if (report.names_recent >= MANY_NAMES && report.names_heard > 0 && _names.state == INCIDENT_FREE) {
    memset(&_names, 0, sizeof(_names));
    _names.state = INCIDENT_ATTACK_NEW;
    _names.first_frame_at = _now;
    _names.last_frame_at = _now;
    _names.id = report.names_id;
    memcpy(_names.address, report.names_address, sizeof(_names.address));
    _names.strongest_rssi = -128;
  }
  if (_names.state == INCIDENT_FREE || report.names_id != _names.id) {
    return;   // (a second such address at the same time is reported once the first is over)
  }
  if (report.names_total > _names.names) {
    _names.names = report.names_total;
  }
  if (report.names_rssi >= _names.strongest_rssi) {
    _names.strongest_rssi = report.names_rssi;
    _names.channel = report.names_channel;
  }
  if (report.names_examples[0][0] != 0) {
    memcpy(_names.examples, report.names_examples, sizeof(_names.examples));
    _names.examples[0][NETWORK_NAME_SIZE - 1] = 0;
    _names.examples[1][NETWORK_NAME_SIZE - 1] = 0;
  }
  if (report.names_heard > 0 && report.names_recent >= MANY_NAMES_STILL_THERE) {
    _names.last_frame_at = _now;
    comesBack(_names);   // it is back before we said it was over
  }
}

// Many networks with one clock: one transmitter stands behind them all.
void GuardModule::absorbOneClock(const NetworkReport& report) {
  _one_clock_now = report.one_clock_recent;

  if (report.one_clock_now >= ONE_CLOCK_NETWORKS) {
    if (_flood.state == INCIDENT_FREE) {
      memset(&_flood, 0, sizeof(_flood));
      _flood.state = INCIDENT_WATCHED;
      _flood.first_frame_at = _now;
      _flood.strongest_rssi = -128;
    }
    if (_flood.state == INCIDENT_WATCHED) {
      _flood.state = INCIDENT_ATTACK_NEW;
      if (_now - _flood.first_frame_at > 2 * WINDOW_HALF_MILLIS) {
        _flood.first_frame_at = _now - 2 * WINDOW_HALF_MILLIS;   // it began with what was counted, not before
      }
    }
    if (!_flood.one_transmitter) {
      _flood.one_transmitter = true;
      _flood.clock_networks = 0;
      _flood.clock_rssi = -128;
      _flood.clock_channel = 0;
    }
    _flood.clock_id = report.one_clock_id;
  }

  if (_flood.state == INCIDENT_FREE || !_flood.one_transmitter || report.one_clock_id != _flood.clock_id) {
    return;
  }
  // what is known about the transmitter's networks, and whether they are still on the air
  if (report.one_clock_total > _flood.clock_networks) {
    _flood.clock_networks = report.one_clock_total;
  }
  if (report.one_clock_rssi >= _flood.clock_rssi) {
    _flood.clock_rssi = report.one_clock_rssi;
    _flood.clock_channel = report.one_clock_channel;
  }
  if (report.one_clock_name[0] != 0) {
    memcpy(_flood.example, report.one_clock_name, sizeof(_flood.example));
    _flood.example[sizeof(_flood.example) - 1] = 0;
  }
  if (report.one_clock_heard > 0 && report.one_clock_recent >= ONE_CLOCK_STILL_THERE) {
    _flood.last_frame_at = _now;
    comesBack(_flood);   // it is back before we said it was over
  }
}

// New networks, and networks of a flood heard again.
void GuardModule::absorbNetworks(const NetworkReport& report) {
  _networks_total += report.new_networks;
  absorbOneClock(report);   // judged from the first second on: they need no knowledge of the surroundings
  absorbNames(report);
  if (_learning) {
    return;   // the surroundings as they are when we start: nothing to judge yet
  }
  bool attack = _flood.state != INCIDENT_FREE && _flood.state != INCIDENT_WATCHED;
  if (report.new_networks == 0 && !(attack && report.crowd_heard > 0)) {
    return;
  }

  if (_flood.state == INCIDENT_FREE) {
    memset(&_flood, 0, sizeof(_flood));
    _flood.state = INCIDENT_WATCHED;
    _flood.first_frame_at = _now;
    _flood.strongest_rssi = -128;
  } else if (_flood.state == INCIDENT_WATCHED && _now - _flood.first_frame_at >= 4 * WINDOW_HALF_MILLIS) {
    // New networks keep coming one by one, as they do in a busy place. Should a flood
    // follow, it is described by what came recently and not by all of that.
    _flood.networks = 0;
    memset(_flood.per_channel, 0, sizeof(_flood.per_channel));
    _flood.strongest_rssi = -128;
    _flood.example[0] = 0;
    _flood.first_frame_at = _now;
    _flood.tool = TOOL_NONE;
    _flood.list = LIST_NONE;
    _flood.tool_frames = 0;
  }

  _flood.recent_new.add(_now, report.new_networks);
  _flood.recent_crowd.add(_now, report.crowd_heard);
  _flood.networks += report.new_networks;
  for (int i = 0; i < NETWORK_CHANNEL_COUNT; i++) {
    _flood.per_channel[i] += report.new_per_channel[i];
  }
  if (report.new_networks > 0 && report.strongest_rssi > _flood.strongest_rssi) {
    _flood.strongest_rssi = report.strongest_rssi;
  }
  if (report.latest_name[0] != 0) {
    memcpy(_flood.example, report.latest_name, sizeof(_flood.example));
    _flood.example[sizeof(_flood.example) - 1] = 0;
  }

  if (_flood.state == INCIDENT_WATCHED) {
    _flood.last_frame_at = _now;
    if (_flood.recent_new.total(_now) >= FLOOD_NEW_NETWORKS) {
      _flood.state = INCIDENT_ATTACK_NEW;
      if (_now - _flood.first_frame_at > 2 * WINDOW_HALF_MILLIS) {
        _flood.first_frame_at = _now - 2 * WINDOW_HALF_MILLIS;   // it began with what was counted, not before
      }
    }
    return;
  }
  // An attack: it goes on while enough of it is heard.
  if (_flood.recent_new.total(_now) + _flood.recent_crowd.total(_now) >= FLOOD_STILL_THERE) {
    _flood.last_frame_at = _now;
    comesBack(_flood);   // it is back before we said it was over
  }
}

/* --------------------------------- watched networks --------------------------------- */

// "WPA2, 2 transmitters"
static void formatProtection(uint8_t security, unsigned transmitters, char* dest, size_t dest_size) {
  snprintf(dest, dest_size, "%s, %u transmitter%s", securityName(security), transmitters, transmitters == 1 ? "" : "s");
}

bool GuardModule::storeWatched() {
  memset(_twins, 0, sizeof(_twins));   // they were counted against the list as it was
  bool stored = _store.saveWatchList(_watched);
  if (_running) {
    _backend.setWatchList(_watched);
  }
  return stored;
}

void GuardModule::showWatched(cmdch::Reply& reply) {
  if (_watched.count == 0) {
    reply.line("No watched networks: guard scan, then guard watch <number>");
    return;
  }
  for (uint8_t i = 0; i < _watched.count; i++) {
    char protection[40];
    formatProtection(_watched.networks[i].security, _watched.networks[i].transmitter_count, protection,
                     sizeof(protection));
    reply.printf("%u. \"%s\" %s", (unsigned)(i + 1), _watched.networks[i].name, protection);
  }
  if (!_running) {
    reply.line("(guard is OFF: nothing is watched now)");
  }
}

// A number from 1 to 'count' as the user typed it; 0 when it is not one.
static unsigned chosenNumber(const char* value, unsigned count) {
  if (value[0] == 0) {
    return 0;
  }
  unsigned number = 0;
  for (const char* c = value; *c != 0; c++) {
    if (*c < '0' || *c > '9' || number > 1000) {
      return 0;
    }
    number = number * 10 + (unsigned)(*c - '0');
  }
  return number >= 1 && number <= count ? number : 0;
}

void GuardModule::startScan(cmdch::Reply& reply, int learn_index) {
  if (!_running) {
    reply.line("Guard is OFF: guard on first");
    return;
  }
  if (_scanning) {
    reply.line("A scan is running: its result comes in a moment");
    return;
  }
  if (!_backend.startNetworkScan()) {
    reply.line("Scan not available: no memory for it");
    return;
  }
  _scanning = true;
  _scan_started = _now;
  _scan_valid = false;
  _learn_index = learn_index;
  if (learn_index >= 0) {
    reply.printf("Learning \"%s\" anew: listening for %u s", _watched.networks[learn_index].name,
                 (unsigned)(SCAN_MILLIS / 1000));
  } else {
    reply.printf("Scanning for %u s: the list follows", (unsigned)(SCAN_MILLIS / 1000));
  }
}

// The scan is over: its list goes out, or the watched network it was for is taken in anew.
void GuardModule::finishScan(cmdch::CommandChannel& channel) {
  _scanning = false;
  _backend.finishNetworkScan(_scan);
  cmdch::Reply out(channel.sink(), channel.maxMessageLen());   // an answer, late: not an alert

  if (_learn_index >= 0) {
    int index = _learn_index;
    _learn_index = -1;
    if (index >= _watched.count) {
      return;   // (removed from the list while the scan ran)
    }
    WatchedNetwork& watched = _watched.networks[index];
    const ScanNetwork* heard = NULL;
    for (uint8_t i = 0; i < _scan.count; i++) {
      if (strcmp(_scan.networks[i].name, watched.name) == 0) {
        heard = &_scan.networks[i];
        break;
      }
    }
    if (heard == NULL) {
      out.printf("\"%s\" was not heard: left as it was", watched.name);
      return;
    }
    watched.security = heard->security;
    watched.transmitter_count = heard->transmitter_count <= WATCH_TRANSMITTERS ? heard->transmitter_count
                                                                               : (uint8_t)WATCH_TRANSMITTERS;
    memcpy(watched.transmitters, heard->transmitters, sizeof(watched.transmitters));
    char protection[40];
    formatProtection(watched.security, watched.transmitter_count, protection, sizeof(protection));
    out.printf("Learned \"%s\": %s%s", watched.name, protection, storeWatched() ? "" : " (NOT saved: storage error)");
    return;
  }

  _scan_valid = true;
  if (_scan.count == 0) {
    out.line("Scan: no network heard");
    return;
  }
  for (uint8_t i = 0; i < _scan.count; i++) {
    const ScanNetwork& network = _scan.networks[i];
    if (network.transmitter_count > 1) {
      out.printf("%u. \"%s\" ch %u, %d, %s, %u transmitters", (unsigned)(i + 1), network.name,
                 (unsigned)network.channel, (int)network.rssi, securityName(network.security),
                 (unsigned)network.transmitter_count);
    } else {
      out.printf("%u. \"%s\" ch %u, %d, %s", (unsigned)(i + 1), network.name, (unsigned)network.channel,
                 (int)network.rssi, securityName(network.security));
    }
  }
  out.line("guard watch <number> to watch one");
}

// A part of the list did not arrive: no list rather than half of one. (Learning a watched
// network anew from half a list would drop its transmitters in the band that is missing,
// and they would be reported as strangers from then on.)
void GuardModule::giveScanUp(cmdch::CommandChannel& channel) {
  _scanning = false;
  _backend.finishNetworkScan(_scan);   // ends it on the radio side
  _scan.count = 0;
  _scan_valid = false;
  bool learning = _learn_index >= 0;
  _learn_index = -1;
  cmdch::Reply out(channel.sink(), channel.maxMessageLen());
  out.line(learning ? "Learning FAILED: the second radio did not answer, nothing was changed; try again"
                    : "Scan FAILED: the second radio did not answer; try again");
}

void GuardModule::watchFromScan(const char* value, cmdch::Reply& reply) {
  unsigned number = _scan_valid ? chosenNumber(value, _scan.count) : 0;
  if (number == 0) {
    reply.line(_scan_valid ? "No such number in the last scan" : "No scan to choose from: guard scan first");
    return;
  }
  const ScanNetwork& chosen = _scan.networks[number - 1];
  WatchedNetwork* place = NULL;
  for (uint8_t i = 0; i < _watched.count; i++) {
    if (strcmp(_watched.networks[i].name, chosen.name) == 0) {
      place = &_watched.networks[i];   // watched already: taken in anew
    }
  }
  if (place == NULL) {
    if (_watched.count >= WATCH_CAPACITY) {
      reply.printf("The watch list is full (%d): guard unwatch <number> first", WATCH_CAPACITY);
      return;
    }
    place = &_watched.networks[_watched.count++];
  }
  memset(place, 0, sizeof(*place));
  memcpy(place->name, chosen.name, sizeof(place->name));
  place->name[sizeof(place->name) - 1] = 0;
  place->security = chosen.security;
  place->transmitter_count = chosen.transmitter_count <= WATCH_TRANSMITTERS ? chosen.transmitter_count
                                                                           : (uint8_t)WATCH_TRANSMITTERS;
  memcpy(place->transmitters, chosen.transmitters, sizeof(place->transmitters));

  char protection[40];
  formatProtection(place->security, place->transmitter_count, protection, sizeof(protection));
  reply.printf("Watching \"%s\": %s%s", place->name, protection, storeWatched() ? "" : " (NOT saved: storage error)");
  if (chosen.transmitter_count > WATCH_TRANSMITTERS) {
    reply.printf("It has %u transmitters: the %d loudest are remembered, the others will raise alerts",
                 (unsigned)chosen.transmitter_count, WATCH_TRANSMITTERS);
  }
}

void GuardModule::unwatch(const char* value, cmdch::Reply& reply) {
  unsigned number = chosenNumber(value, _watched.count);
  if (number == 0) {
    reply.line("Usage: guard unwatch <number of the watched network>");
    return;
  }
  char name[NETWORK_NAME_SIZE];
  memcpy(name, _watched.networks[number - 1].name, sizeof(name));
  for (unsigned i = number; i < _watched.count; i++) {
    _watched.networks[i - 1] = _watched.networks[i];
  }
  _watched.count--;
  memset(&_watched.networks[_watched.count], 0, sizeof(WatchedNetwork));
  reply.printf("No longer watching \"%s\"%s", name, storeWatched() ? "" : " (NOT saved: storage error)");
}

// Somebody pretending to be a watched network.
void GuardModule::absorbWatch(const WatchReport& report) {
  for (uint8_t i = 0; i < _watched.count; i++) {
    const WatchFinding* const findings[TWIN_SIGN_COUNT] = { &report.stranger[i], &report.weaker[i], &report.copied[i] };
    for (uint8_t sign = 0; sign < TWIN_SIGN_COUNT; sign++) {
      const WatchFinding& finding = *findings[sign];
      if (finding.heard == 0) {
        continue;
      }
      EvilTwin& twin = _twins[i * TWIN_SIGN_COUNT + sign];
      if (twin.state == INCIDENT_FREE) {
        memset(&twin, 0, sizeof(twin));
        twin.state = INCIDENT_ATTACK_NEW;   // told from the first frame on
        twin.first_frame_at = _now;
        twin.sign = sign;
        memcpy(twin.name, _watched.networks[i].name, sizeof(twin.name));
        twin.expected_security = _watched.networks[i].security;
        memcpy(twin.address, finding.address, 6);
        twin.strongest_rssi = -128;
      }
      twin.last_frame_at = _now;
      twin.frames += finding.heard;
      if (memcmp(twin.address, finding.address, 6) != 0) {   // another transmitter now: the latest is told
        memcpy(twin.address, finding.address, 6);
        twin.strongest_rssi = -128;
      }
      twin.security = finding.security;
      if (finding.rssi >= twin.strongest_rssi) {
        twin.strongest_rssi = finding.rssi;
        twin.channel = finding.channel;
      }
      comesBack(twin);   // it is back before we said it was over
    }

    const WatchFinding& restarted = report.restarted[i];
    if (restarted.heard > 0) {
      RestartNote& note = _restarts[i];
      if (!note.pending && (!note.told || _now - note.told_at >= RESTART_QUIET_MILLIS)) {
        memset(&note, 0, sizeof(note));
        note.pending = true;
        note.first_at = _now;
        note.rssi = -128;
      }
      if (note.pending) {
        note.transmitters = (uint16_t)(note.transmitters + restarted.heard);
        if (restarted.rssi >= note.rssi) {
          note.rssi = restarted.rssi;
          memcpy(note.address, restarted.address, 6);
          note.channel = restarted.channel;
        }
      }
    }
  }
}

// 'WIFI: watched network "Home" restarted (its transmitter AA:BB:CC:DD:EE:FF ch 6 started anew)'
void GuardModule::restartText(int index, char* dest, size_t dest_size) const {
  const RestartNote& note = _restarts[index];
  char address[18];
  char where[12] = "";
  formatAddress(note.address, address, sizeof(address));
  if (channelKnown(note.channel)) {
    snprintf(where, sizeof(where), " ch %u", (unsigned)note.channel);
  }
  if (note.transmitters <= 1) {
    snprintf(dest, dest_size, "WIFI: watched network \"%s\" restarted (its transmitter %s%s started anew)",
             _watched.networks[index].name, address, where);
  } else {
    snprintf(dest, dest_size, "WIFI: watched network \"%s\" restarted (%u transmitters started anew, %s%s among them)",
             _watched.networks[index].name, (unsigned)note.transmitters, address, where);
  }
}

void GuardModule::tellRestarts(cmdch::CommandChannel& channel) {
  for (uint8_t i = 0; i < _watched.count && i < WATCH_CAPACITY; i++) {
    RestartNote& note = _restarts[i];
    if (!note.pending || _now - note.first_at < RESTART_GATHER_MILLIS) {
      continue;
    }
    char text[cmdch::MAX_MESSAGE_LEN];
    restartText(i, text, sizeof(text));
    cmdch::Reply message(channel.sink(), channel.maxMessageLen(), false);   // news, not an attack
    message.line(text);
    logEvent(evlog::EVENT_RESTART, text, _now - note.first_at);
    note.pending = false;
    note.told = true;
    note.told_at = _now;
  }
}

// A tool that shows itself: a new one is told at once.
void GuardModule::noteToolNearby(uint8_t tool, bool own_network, const uint8_t* address, const char* name,
                                 int8_t rssi, uint8_t channel) {
  ToolNearby* entry = NULL;
  ToolNearby* free_place = NULL;
  for (int i = 0; i < TOOL_CAPACITY; i++) {
    ToolNearby& candidate = _tools[i];
    if (candidate.state == INCIDENT_FREE) {
      if (free_place == NULL) {
        free_place = &candidate;
      }
    } else if (candidate.tool == tool && candidate.own_network == own_network &&
               memcmp(candidate.address, address, 6) == 0) {
      entry = &candidate;
      break;
    }
  }
  if (entry == NULL) {
    if (free_place == NULL) {
      return;   // more of them at once than are followed: the next look may find a place
    }
    entry = free_place;
    memset(entry, 0, sizeof(*entry));
    entry->state = INCIDENT_ATTACK_NEW;
    entry->first_frame_at = _now;
    entry->tool = tool;
    entry->own_network = own_network;
    memcpy(entry->address, address, 6);
    entry->strongest_rssi = -128;
  }
  entry->last_frame_at = _now;
  if (name[0] != 0) {
    memcpy(entry->name, name, sizeof(entry->name));
    entry->name[sizeof(entry->name) - 1] = 0;
  }
  if (rssi >= entry->strongest_rssi) {
    entry->strongest_rssi = rssi;
    entry->channel = channel;
  }
  comesBack(*entry);   // it is back before we said it was gone
}

// The traces of known attack tools.
void GuardModule::absorbTools(const ToolReport& report) {
  if (report.pwnagotchi_heard > 0) {
    noteToolNearby(TOOL_PWNAGOTCHI, false, report.pwnagotchi_unit, report.pwnagotchi_name, report.pwnagotchi_rssi,
                   report.pwnagotchi_channel);
  }
  if (report.own_heard > 0) {
    noteToolNearby(report.own_tool, true, report.own_address, report.own_name, report.own_rssi, report.own_channel);
  }

  bool by_number = report.standing_now >= FAKE_NETWORKS && report.standing_heard > 0;
  bool by_list = report.listed_now >= FAKE_NETWORKS && report.listed_heard > 0;

  // What a flood of networks looks like, should there be one (or one in the making).
  if (_flood.state != INCIDENT_FREE) {
    if (report.numbered_heard > 0) {
      _flood.tool_frames += report.numbered_heard;
      if (_flood.tool_frames >= FLOOD_TOOL_FRAMES && _flood.tool == TOOL_NONE) {
        _flood.tool = report.numbered_tool;
      }
    }
    if (by_number && report.standing_tool != TOOL_NONE) {
      _flood.tool = report.standing_tool;
    }
    if (by_list) {
      _flood.tool = report.listed_tool;
      _flood.list = report.listed_list;
    }
  }
  if (isAttack(_flood) || _flood.state == INCIDENT_OVER) {
    // The flood rules tell about these networks, with more to say (how many, one
    // transmitter): what was found here is their hint, not a second attack.
    if (_fakes.logged && _fakes.state != INCIDENT_FREE) {
      char text[cmdch::MAX_MESSAGE_LEN];
      describe(_fakes, ATTACK_FAKE_NETWORKS, TEXT_OVER, _now, text, sizeof(text));
      det::appendText(text, sizeof(text), strlen(text), " (followed further as a network flood)");
      logEvent(evlog::EVENT_OVER, text, 0);
    }
    memset(&_fakes, 0, sizeof(_fakes));
    return;
  }

  if (by_number || by_list) {
    if (_fakes.state == INCIDENT_FREE) {
      memset(&_fakes, 0, sizeof(_fakes));
      _fakes.state = INCIDENT_WATCHED;
      _fakes.first_frame_at = _now;
      _fakes.strongest_rssi = -128;
    }
    _fakes.last_frame_at = _now;
    uint32_t networks = report.standing_now > report.listed_now ? report.standing_now : report.listed_now;
    if (networks > _fakes.networks) {
      _fakes.networks = networks;
    }
    int8_t rssi;
    uint8_t channel;
    const char* example;
    if (by_list) {
      _fakes.tool = report.listed_tool;
      _fakes.list = report.listed_list;
      rssi = report.listed_rssi;
      channel = report.listed_channel;
      example = report.listed_name;
    } else {
      if (report.standing_tool != TOOL_NONE) {
        _fakes.tool = report.standing_tool;
      }
      rssi = report.standing_rssi;
      channel = report.standing_channel;
      example = report.standing_name;
    }
    if (rssi >= _fakes.strongest_rssi) {
      _fakes.strongest_rssi = rssi;
      _fakes.channel = channel;
    }
    if (example[0] != 0) {
      memcpy(_fakes.example, example, sizeof(_fakes.example));
      _fakes.example[sizeof(_fakes.example) - 1] = 0;
    }
    if (_fakes.state == INCIDENT_WATCHED && _now - _fakes.first_frame_at >= FAKE_NETWORKS_WAIT_MILLIS) {
      _fakes.state = INCIDENT_ATTACK_NEW;
    } else comesBack(_fakes);   // they are back before we said it was over
    return;
  }
  // An attack goes on while two of them are still heard.
  bool still_there = (report.standing_now >= FAKE_NETWORKS_STILL_THERE && report.standing_heard > 0) ||
                     (report.listed_now >= FAKE_NETWORKS_STILL_THERE && report.listed_heard > 0);
  if (still_there && (isAttack(_fakes) || _fakes.state == INCIDENT_OVER)) {
    _fakes.last_frame_at = _now;
    comesBack(_fakes);
  }
}

// Sends what is due for one attack (or one tool nearby) and moves it on.
void GuardModule::drive(AttackLife& attack, AttackKind kind, cmdch::CommandChannel& channel) {
  char text[cmdch::MAX_MESSAGE_LEN];
  uint32_t silent_for = _now - attack.last_frame_at;
  uint32_t over_after = kind == TOOL_NEARBY ? TOOL_GONE_MILLIS : ATTACK_OVER_MILLIS;
  uint32_t remind_after = kind == TOOL_NEARBY ? TOOL_REMINDER_MILLIS : REMINDER_MILLIS;
  // the summary of disconnect frames waits for bursts that may follow; an attack that was
  // never announced (the alert limit held it back) gets its summary at once, its only message
  bool bursts_merge = (kind == ATTACK_ON_NETWORK || kind == ATTACK_ON_MANY_NETWORKS) && attack.announced;
  uint32_t summary_after = bursts_merge ? ATTACK_MERGE_MILLIS : over_after;

  switch (attack.state) {
    case INCIDENT_WATCHED:
      if (silent_for >= 2 * WINDOW_HALF_MILLIS) {
        attack.state = INCIDENT_FREE;   // a little and nothing more: normal life
      }
      break;

    case INCIDENT_ATTACK_NEW:
      if (silent_for >= over_after) {
        attack.state = INCIDENT_OVER;   // over before we could say it began: the summary tells it all
        logBegin(attack, kind);
      } else if (allowAlert()) {
        describe(attack, kind, TEXT_BEGINS, _now, text, sizeof(text));
        channel.alert("%s", text);
        attack.state = INCIDENT_ATTACK;
        attack.announced = true;
        attack.last_alert_at = _now;
        logBegin(attack, kind);
      }
      break;

    case INCIDENT_ATTACK:
      if (silent_for >= over_after) {
        attack.state = INCIDENT_OVER;
      } else if (_now - attack.last_alert_at >= remind_after && allowAlert()) {
        describe(attack, kind, TEXT_GOES_ON, _now, text, sizeof(text));
        if (!bursts_merge) {
          appendBursts(attack, text, sizeof(text));
        }
        channel.alert("%s", text);
        attack.last_alert_at = _now;
      }
      break;

    default:
      break;
  }

  if (attack.state == INCIDENT_OVER && silent_for >= summary_after && allowAlert()) {
    describe(attack, kind, TEXT_OVER, _now, text, sizeof(text));
    if (!bursts_merge) {
      appendBursts(attack, text, sizeof(text));
    }
    channel.alert("%s", text);
    logBegin(attack, kind);   // (logged already, unless it went over in a way not seen above)
    logEvent(evlog::EVENT_OVER, text, silent_for);
    attack.state = INCIDENT_FREE;
  }
}

void GuardModule::loop(cmdch::CommandChannel& channel, uint32_t now_millis) {
  _now = now_millis;
  if (_paused) {
    return;
  }

  if (!_first_loop_done) {
    _first_loop_done = true;
    _autostart_at = now_millis + _start_delay;
    // (begin() runs before the first pass, at a time the module may not know: on the unit the
    // modules stand still while paused) the counters' clocks start from here
    _totals_saved_at = now_millis;
    if (_since.pending) {
      _since.began_millis = now_millis;
    }
  }
  // (int32_t) difference stays correct when millis() wraps around
  if (_autostart_pending && (int32_t)(now_millis - _autostart_at) >= 0) {
    _autostart_pending = false;
    if (!_running) {
      if (start()) {
        channel.alert(_resumed ? "Guard started" : "Guard started after reboot");
      } else if (_resumed) {
        channel.alert("Guard start FAILED: wifi unavailable (%s)", _backend.wifiError());
      } else {
        channel.alert("Guard autostart FAILED: wifi unavailable (%s)", _backend.wifiError());
      }
    }
  }

  settleSince();
  saveTotalsWhenDue();

  if (!_running) {
    return;
  }
  if (now_millis - _taken_at >= TAKE_INTERVAL_MILLIS) {
    _taken_at = now_millis;
    takeFromRadio();
    addWatchingTime();
    if (_scanning && now_millis - _scan_started >= SCAN_MILLIS) {
      if (_backend.closeNetworkScan()) {
        finishScan(channel);
      } else if (now_millis - _scan_started >= SCAN_MILLIS + SCAN_WAIT_MILLIS) {
        giveScanUp(channel);
      }
    }
    if (_backend.surroundingsChanged()) {
      // A second radio took a band over or gave it back: the radio that listens there now
      // finds all its networks for the first time. They are taken in, as at the start.
      _learning = true;
      _learning_since = now_millis;
    }
    // After the networks counted so far: what the radio collected while the main loop
    // stood still still belongs to the time before.
    if (_learning && now_millis - _learning_since >= NETWORK_LEARNING_MILLIS) {
      _learning = false;
      _backend.newNetworkCrowd(false);   // the networks found at the start are the surroundings, not a flood
    }
  }
  for (int i = 0; i < INCIDENT_CAPACITY; i++) {
    drive(_incidents[i], ATTACK_ON_NETWORK, channel);
  }
  drive(_many, ATTACK_ON_MANY_NETWORKS, channel);

  drive(_names, ATTACK_MANY_NAMES, channel);
  drive(_fakes, ATTACK_FAKE_NETWORKS, channel);
  for (int i = 0; i < WATCH_CAPACITY * TWIN_SIGN_COUNT; i++) {
    drive(_twins[i], ATTACK_EVIL_TWIN, channel);
  }
  tellRestarts(channel);
  for (int i = 0; i < TOOL_CAPACITY; i++) {
    drive(_tools[i], TOOL_NEARBY, channel);
  }

  uint8_t flood_was = _flood.state;
  drive(_flood, ATTACK_NETWORK_FLOOD, channel);
  if (flood_was != INCIDENT_FREE && _flood.state == INCIDENT_FREE) {
    // Whatever appeared together until now is dealt with. The networks of a flood that is
    // over are forgotten: a flood that comes back with the same ones is a new flood.
    _backend.newNetworkCrowd(flood_was != INCIDENT_WATCHED);
  }
}

}  // namespace guard
