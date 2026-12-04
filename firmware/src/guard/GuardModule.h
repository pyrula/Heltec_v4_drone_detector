#pragma once

#include "../cmd_channel/AlertBudget.h"
#include "../cmd_channel/CommandChannel.h"
#include "../detector/ScanBackend.h"
#include "GuardFrames.h"
#include "GuardStore.h"

// The "guard" commands of the command channel: watching for attacks on WiFi networks.
//
//   guard                    state and counters
//   guard on | off           start / stop watching (not kept across a reboot)
//   guard autostart on | off whether watching starts by itself after a reboot (stored)
//   guard list               the attacks going on now
//
// Recognised so far: floods of frames that disconnect devices from a network
// (deauthentication, disassociation), per network and spread over many networks.
//
// The module only listens. It shares the radio with the drone detector: the radio
// runs while either of them is switched on.
//
// Alerts are sent when an attack is recognised, at long intervals while it goes on,
// and when it is over.
//
// No hardware dependencies; the radio is behind det::ScanBackend.

namespace guard {

const uint32_t TAKE_INTERVAL_MILLIS = 200;        // how often the counts are fetched from the radio side
const uint32_t GUARD_AUTOSTART_DELAY_MILLIS = 9000;   // after the rest of the firmware, and after the detector

// Frames are counted over the last 5 to 10 seconds. The radio hops through 13 channels
// and hears any one of them only part of the time (channel 6 a third, the others about
// 6 %), so these are frames HEARD, a fraction of what is on the air. An attack tool
// sends tens to hundreds of frames a second; a network on its own sends a handful when
// a device leaves or the access point restarts. Repetitions of a frame that got no answer are
// not counted (see DisconnectCollector): one disconnect sent to a sleeping phone can be
// repeated a dozen times within a tenth of a second.
const uint32_t WINDOW_HALF_MILLIS = 5000;
const uint32_t FLOOD_FRAMES = 10;                 // about one network
const uint32_t FLOOD_FRAMES_TO_EVERYONE = 4;      // ... addressed to all its devices at once: rare in normal operation
const uint32_t FLOOD_FRAMES_MANY_NETWORKS = 30;   // about networks that each stay below their own limit

const uint32_t ATTACK_OVER_MILLIS = 30000;        // silence after which an attack counts as over
const uint32_t REMINDER_MILLIS = 300000;          // an attack that goes on is mentioned again this often
const int INCIDENT_CAPACITY = 8;                  // networks followed at the same time

// A count over the last 5 to 10 seconds, kept in two halves.
struct RecentCount {
  uint32_t half_started;
  uint32_t in_this_half;
  uint32_t in_last_half;

  void add(uint32_t now, uint32_t count);
  uint32_t total(uint32_t now);
};

enum IncidentState : uint8_t {
  INCIDENT_FREE = 0,
  INCIDENT_WATCHED,      // some disconnect frames, not enough to call it an attack
  INCIDENT_ATTACK_NEW,   // an attack; the alert has not gone out yet
  INCIDENT_ATTACK,       // the user has been told
  INCIDENT_OVER,         // gone quiet; the summary has not gone out yet
};

struct Incident {
  uint8_t state;
  bool announced;           // the alert about its beginning has gone out
  uint8_t network[6];
  uint8_t channel;           // where it was heard loudest
  int8_t strongest_rssi;
  RecentCount recent_frames;
  RecentCount recent_to_everyone;
  uint32_t first_frame_at;   // millis
  uint32_t last_frame_at;
  uint32_t last_alert_at;
  uint32_t frames;           // without repetitions: what the limits are measured against
  uint32_t to_everyone;
  uint32_t deauth;
  uint32_t from_network;     // sent in the name of the access point; the rest in the name of devices
  uint32_t repeats;          // repetitions of frames already counted
  uint16_t reason;           // the reason code given; 0 = none readable
  bool reasons_differ;
};

class GuardModule : public cmdch::Module {
public:
  GuardModule(det::ScanBackend& backend, GuardStore& store);

  void begin();   // loads the settings; call once at boot

  // Makes this module count its alerts against a limit it shares with other modules.
  void shareAlertBudget(cmdch::AlertBudget& shared) { _budget = &shared; }

  const char* name() const override { return "guard"; }
  void help(cmdch::Reply& reply) override;
  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override;
  void loop(cmdch::CommandChannel& channel, uint32_t now_millis) override;

  bool isRunning() const { return _running; }
  const GuardSettings& settings() const { return _settings; }
  int attacksNow() const;
  uint32_t alertsSent() const { return _alerts_sent; }
  uint32_t framesCounted() const { return _frames_total; }

private:
  bool start();
  void stop();
  void showStatus(cmdch::Reply& reply);
  void showList(cmdch::Reply& reply);

  void absorb(const DisconnectReport& report);
  void count(Incident& incident, const DisconnectBucket& heard);
  Incident* findIncident(const uint8_t* network);
  Incident* incidentFor(const uint8_t* network);
  void drive(Incident& incident, bool many_networks, cmdch::CommandChannel& channel);
  bool allowAlert();

  det::ScanBackend& _backend;
  GuardStore& _store;
  GuardSettings _settings;
  bool _running;
  bool _first_loop_done;
  bool _autostart_pending;
  uint32_t _autostart_at;
  uint32_t _now;          // time of the latest loop() pass
  uint32_t _started_at;
  uint32_t _taken_at;

  Incident _incidents[INCIDENT_CAPACITY];
  Incident _many;         // frames about networks that are not under attack themselves, taken together

  uint32_t _frames_total;
  uint32_t _to_everyone_total;
  uint32_t _repeats_total;
  uint32_t _alerts_sent;
  cmdch::AlertBudget _own_budget;   // used unless a shared one is set
  cmdch::AlertBudget* _budget;
};

// Texts for the command channel.
void describeAttack(const Incident& incident, bool many_networks, uint32_t now, char* dest, size_t dest_size);
void describeAttackGoingOn(const Incident& incident, bool many_networks, uint32_t now, char* dest, size_t dest_size);
void describeAttackOver(const Incident& incident, bool many_networks, char* dest, size_t dest_size);

}  // namespace guard
