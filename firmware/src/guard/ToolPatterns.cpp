#include "ToolPatterns.h"

#include <string.h>

namespace guard {

/* --------------------------------------- names --------------------------------------- */

static const char* const TOOL_NAMES[TOOL_COUNT] = {
  "",
  "Pwnagotchi",
  "ESP32 Marauder",
  "ESP8266 Deauther",
  "aireplay-ng",
  "bettercap",
  "ESP32 Wi-Fi Penetration Tool",
  "Ghost ESP",
  "Bruce",
  "M5 NEMO",
};

const char* toolName(uint8_t tool) {
  return tool < TOOL_COUNT ? TOOL_NAMES[tool] : "";
}

/* ------------------------------------- Pwnagotchi -------------------------------------
   A Pwnagotchi collects the logins of the networks around it, disconnecting their devices
   to get them. To others of its kind it announces itself all the time with beacons sent
   from one fixed address, without a network name, carrying a description of itself.

   Source: github.com/evilsocket/pwngrid, wifi/defines.go and wifi/pack.go
     SignatureAddr = de:ad:be:ef:de:ad            (the frame's second address)
     IDWhisperPayload = 222, IDWhisperCompression = 223, IDWhisperIdentity = 224,
     IDWhisperSignature = 225, IDWhisperStreamHeader = 226 */

static const uint8_t PWNAGOTCHI_SENDER[6] = { 0xDE, 0xAD, 0xBE, 0xEF, 0xDE, 0xAD };

bool isPwnagotchiSender(const uint8_t* sender) {
  return memcmp(sender, PWNAGOTCHI_SENDER, 6) == 0;
}

bool isPwnagotchiElement(uint8_t element_type) {
  return element_type >= 222 && element_type <= 226;
}

/* ----------------------------------- running numbers -----------------------------------
   ESP32 Marauder (also what a Flipper Zero's WiFi board runs).
   Source: github.com/justcallmekoko/ESP32Marauder, esp32_marauder/WiFiScan.h
     packet[] (beacon template), bytes 22-23:  0xc0, 0x6c
     deauth_frame_default[], bytes 22-25:      0xf0, 0xff, 0x02, 0x00   (number, reason 2)
   and WiFiScan.cpp sends them with esp_wifi_80211_tx(..., false): the number stays as it is. */

static const uint16_t MARAUDER_BEACON_NUMBER = 0x6CC0;
static const uint16_t MARAUDER_DISCONNECT_NUMBER = 0xFFF0;

uint8_t toolOfBeaconNumber(uint16_t sequence) {
  return sequence == MARAUDER_BEACON_NUMBER ? TOOL_MARAUDER : TOOL_NONE;
}

/* ------------------------------------ disconnects ------------------------------------
   ESP8266 Deauther. Source: github.com/SpacehuhnTech/esp8266_deauther (branch v2),
   Attack.h/.cpp and A_config.h: every deauthentication is followed by a disassociation,
   DEAUTH_REASON = 1.
   aireplay-ng (also behind airgeddon and wifite). Source: github.com/aircrack-ng/aircrack-ng,
   src/aireplay-ng/aireplay-ng.c: deauthentications only, opt.deauth_rc = 7; to one device
   they go in the name of the access point and of the device in turn.
   bettercap (the engine inside a Pwnagotchi). Source: github.com/bettercap/bettercap,
   packets/dot11.go: deauthentications with Dot11ReasonClass2FromNonAuth (6).

   A reason code alone says little: access points use 6 and 7 themselves. So the direction
   is asked for as well: an access point speaks for itself and to one device. */

uint8_t toolOfDisconnects(const DisconnectTraits& traits) {
  if (traits.number_stands && traits.sequence == MARAUDER_DISCONNECT_NUMBER) {
    return TOOL_MARAUDER;
  }
  if (traits.reason == 1 && traits.deauth && traits.disassoc) {
    return TOOL_DEAUTHER;
  }
  bool as_a_tool_sends = (traits.from_network && traits.from_devices) || traits.to_everyone;
  if (traits.deauth && !traits.disassoc && as_a_tool_sends) {
    if (traits.reason == 7) {
      return TOOL_AIREPLAY;
    }
    if (traits.reason == 6) {
      return TOOL_BETTERCAP;
    }
  }
  return TOOL_NONE;
}

/* ------------------------------------ lists of names ------------------------------------
   ESP32 Marauder, WiFiScan.h: rick_roll[8] and funny_beacon[12].
   The "funny" names are also popular as real network names: one of them alone is no sign. */

struct NameListEntry {
  uint8_t tool;
  uint8_t list;
  const char* names[LIST_MAX_NAMES];
};

static const NameListEntry NAME_LISTS[] = {
  { TOOL_MARAUDER,
    LIST_RICK_ROLL,
    { "01 Never gonna give you up", "02 Never gonna let you down", "03 Never gonna run around", "04 and desert you",
      "05 Never gonna make you cry", "06 Never gonna say goodbye", "07 Never gonna tell a lie", "08 and hurt you",
      NULL, NULL, NULL, NULL } },
  { TOOL_MARAUDER,
    LIST_FUNNY,
    { "Abraham Linksys", "Benjamin FrankLAN", "Dora the Internet Explorer", "FBI Surveillance Van 4",
      "Get Off My LAN", "Loading...", "Martin Router King", "404 Wi-Fi Unavailable", "Test Wi-Fi Please Ignore",
      "This LAN is My LAN", "Titanic Syncing", "Winternet is Coming" } },
};

bool findListedName(const char* name, ListedName& dest) {
  if (name[0] == 0) {
    return false;
  }
  for (size_t list = 0; list < sizeof(NAME_LISTS) / sizeof(NAME_LISTS[0]); list++) {
    for (int index = 0; index < LIST_MAX_NAMES; index++) {
      const char* listed = NAME_LISTS[list].names[index];
      if (listed != NULL && strcmp(listed, name) == 0) {
        dest.tool = NAME_LISTS[list].tool;
        dest.list = NAME_LISTS[list].list;
        dest.index = (uint8_t)index;
        return true;
      }
    }
  }
  return false;
}

uint8_t toolOfList(uint8_t list) {
  for (size_t i = 0; i < sizeof(NAME_LISTS) / sizeof(NAME_LISTS[0]); i++) {
    if (NAME_LISTS[i].list == list) {
      return NAME_LISTS[i].tool;
    }
  }
  return TOOL_NONE;
}

const char* listName(uint8_t list) {
  switch (list) {
    case LIST_RICK_ROLL:
      return "rick roll";
    case LIST_FUNNY:
      return "funny";
    default:
      return "";
  }
}

/* --------------------------------- the tools' own networks ---------------------------------
   "pwned"           ESP8266 Deauther, A_config.h: AP_SSID (password "deauther")
   "MarauderOTA"     ESP32 Marauder, MarauderOTA/MarauderOTA.ino: ssid
   "ManagementAP"    github.com/risinek/esp32-wifi-penetration-tool,
                     components/wifi_controller/Kconfig: MGMT_AP_SSID
   "GhostNet"        github.com/Spooks4576/Ghost_ESP, main/managers/settings_manager.c: ap_ssid
   "BruceNet"        github.com/pr3y/Bruce, src/core/config.h: wifiAp
   "NEMO Free WiFi"  github.com/n0xa/m5stick-nemo, portal.h: DEFAULT_AP_SSID_NAME (a bait network) */

struct OwnNetwork {
  const char* name;
  uint8_t tool;
};

static const OwnNetwork OWN_NETWORKS[] = {
  { "pwned", TOOL_DEAUTHER },        { "MarauderOTA", TOOL_MARAUDER }, { "ManagementAP", TOOL_PENTEST_ESP32 },
  { "GhostNet", TOOL_GHOST_ESP },    { "BruceNet", TOOL_BRUCE },       { "NEMO Free WiFi", TOOL_NEMO },
};

uint8_t toolOfOwnNetwork(const char* name) {
  for (size_t i = 0; i < sizeof(OWN_NETWORKS) / sizeof(OWN_NETWORKS[0]); i++) {
    if (strcmp(OWN_NETWORKS[i].name, name) == 0) {
      return OWN_NETWORKS[i].tool;
    }
  }
  return TOOL_NONE;
}

}  // namespace guard
