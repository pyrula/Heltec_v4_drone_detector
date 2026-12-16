#pragma once

#include "../cmd_channel/AlertBudget.h"
#include "../cmd_channel/CommandChannel.h"
#include "../detector/ScanBackend.h"
#include "../detector/StatsStore.h"
#include "../detector/Tracker.h"
#include "../detector/EventLog.h"
#include "GuardFrames.h"
#include "GuardNetworks.h"
#include "GuardStore.h"
#include "GuardTools.h"
#include "GuardWatch.h"

// The "guard" commands of the command channel: watching for attacks on WiFi networks.
//
//   guard                    state and counters
//   guard on | off           start / stop watching (not kept across a reboot)
//   guard autostart on | off whether watching starts by itself after a reboot (stored)
//   guard list               the attacks going on now, and the attack tools nearby
//   guard scan               the networks on the air now (the list comes after 10 s)
//   guard watch              the watched networks
//   guard watch <n>          watch network <n> of the last scan (stored)
//   guard unwatch <n>        stop watching network <n> of the watched ones
//   guard learn <n>          take watched network <n> in anew, as it is on the air now
//   guard stats [reset]      the counters since they were last reset (kept in flash); reset them
//   guard log ...            the log of attacks: answered by the Heltec (evlog::LogCommands), not here
//
// Recognised so far:
//  - floods of frames that disconnect devices from a network (deauthentication,
//    disassociation), per network and spread over many networks;
//  - floods of fake networks: many networks that were not there before, within seconds,
//    or many networks that carry one clock, which means one transmitter behind them all;
//  - one address that announces itself under many network names ("karma": it answers
//    "that is me" to whatever network a device asks for);
//  - known attack tools, by what they leave in their frames (ToolPatterns): a Pwnagotchi
//    or a tool's own network nearby, fake networks too few for a flood, and a hint in
//    the alerts above when the frames look like those of a known tool;
//  - somebody pretending to be a watched network ("evil twin"): its name from a transmitter
//    that is not remembered, with weaker protection, or from a copy of a transmitter's address.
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
const uint32_t GUARD_RESUME_DELAY_MILLIS = 1000;      // from taking the work over from another board; after the detector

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

// Fake networks. After a start the guard first takes in the networks that are there;
// from then on a network counts as new when it has not been heard for ten minutes. In a
// place that stands still few new ones come: a phone sharing its connection, a car
// passing, a far network that gets through now and then. A flood tool brings dozens to
// thousands. (On the move through a town new networks come all the time: there this
// limit can be reached without an attack.)
const uint32_t NETWORK_LEARNING_MILLIS = 30000;   // after a start: the surroundings are taken in, not judged
const uint32_t FLOOD_NEW_NETWORKS = 20;           // new networks within the last 5 to 10 seconds
// A flood from a fixed list brings no new networks once all of its list was heard, but
// its networks stay on the air. It goes on while this much is heard within the last 5 to
// 10 seconds: new networks, plus networks that appeared in the crowd, each at most once in 4 s.
const uint32_t FLOOD_STILL_THERE = 10;
// One transmitter behind many networks: this many different networks with one clock within
// 8 seconds (see NetworkCollector). Needs no knowledge of the surroundings, so it also
// holds during the first 30 s and for a flood that was there before the guard started.
// A router announcing several names from one radio has one clock too: hence not lower.
const uint32_t ONE_CLOCK_NETWORKS = 10;
const uint32_t ONE_CLOCK_STILL_THERE = 5;         // of them within 8 to 16 s, and one heard just now: it goes on
// One address under many names. An access point gives one name; measured on 2026-12-04:
// seven of them answering 185 searches in five minutes, one name each.
const uint32_t MANY_NAMES = 4;                    // different names from one address within a minute
const uint32_t MANY_NAMES_STILL_THERE = 2;        // ... and it changed its name just now: it goes on

// Fake networks too few for the flood rules: this many networks whose running number
// stands still, or names of one list of a tool, within TOOL_RECENT_SECONDS. One such
// name alone may be somebody's real network.
const uint32_t FAKE_NETWORKS = 3;
const uint32_t FAKE_NETWORKS_STILL_THERE = 2;
// A flood of them is reported by the flood rules within seconds, with more to tell:
// this long they are given before fake networks are reported on their own.
const uint32_t FAKE_NETWORKS_WAIT_MILLIS = 5000;
// Announcements carrying a number a known tool writes, within a flood: enough to say what it looks like.
const uint32_t FLOOD_TOOL_FRAMES = 5;

// A tool nearby (a Pwnagotchi, a tool's own network) is not heard all the time: both sides
// hop through the channels. It counts as gone after this much silence, and is mentioned
// again this often while it stays.
const uint32_t TOOL_GONE_MILLIS = 180000;
const uint32_t TOOL_REMINDER_MILLIS = 1800000;
const int TOOL_CAPACITY = 4;                      // tools nearby followed at the same time

// A scan listens long enough for the radio to come by every channel several times.
const uint32_t SCAN_MILLIS = 10000;
// The part of the list that a radio on another board heard is waited for this long after
// that (the board's main loop can stand still for 5 to 7 s); without it there is no list.
const uint32_t SCAN_WAIT_MILLIS = 15000;

const uint32_t ATTACK_OVER_MILLIS = 30000;        // silence after which an attack counts as over
const uint32_t REMINDER_MILLIS = 300000;          // an attack that goes on is mentioned again this often
// Disconnect frames about one network that come in bursts with pauses between them: a router
// that throws a device off again and again, as it pushes it to another band, and the device
// that comes back each time (measured on 2026-12-14: a burst every 50 s for 76 minutes), or an
// attacker who pauses. A burst within this long after the one before is the same attack: no
// new alert, and the summary goes out once it has been quiet this long. The first burst is
// reported at once as before, and so are the reminders while it goes on.
const uint32_t ATTACK_MERGE_MILLIS = 600000;
// A network whose name or channel is not known yet is asked about again after this long.
const uint32_t NAME_ASK_MILLIS = 2000;
// A restart of a watched network is told this long after its first transmitter came back
// (the others usually follow within seconds), and not again for the time after.
const uint32_t RESTART_GATHER_MILLIS = 10000;
const uint32_t RESTART_QUIET_MILLIS = 600000;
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

// What every attack has, whatever its kind: how far we are with telling the user.
struct AttackLife {
  uint8_t state;             // IncidentState
  bool announced;            // the alert about its beginning has gone out
  uint32_t first_frame_at;   // millis
  uint32_t last_frame_at;
  uint32_t last_alert_at;
  uint16_t bursts;           // times it came back after a pause (ATTACK_MERGE_MILLIS); 0 = it went on without one
  bool logged;               // its beginning went to the log (EventLog)
};

// The counters kept across restarts (det::StatsStore), in the order they are stored.
enum GuardTotal {
  GUARD_TOTAL_SINCE = 0,          // when counting began, seconds since 1970; 0 = not known
  GUARD_TOTAL_SECONDS,            // time spent watching
  GUARD_TOTAL_FRAMES,             // disconnect frames, without repetitions
  GUARD_TOTAL_TO_EVERYONE,        // ... of them addressed to all devices of a network
  GUARD_TOTAL_REPEATS,            // repetitions of frames already counted
  GUARD_TOTAL_ATTACKS,            // attacks recognised (tools nearby not counted)
  GUARD_TOTAL_ALERTS,
  GUARD_TOTAL_SINCE_ESTIMATED,    // 1: the start was found out afterwards, from the watching time
  GUARD_TOTAL_COUNT,
};

enum AttackKind : uint8_t {
  ATTACK_ON_NETWORK,         // disconnect frames about one network (an Incident)
  ATTACK_ON_MANY_NETWORKS,   // disconnect frames spread over many networks (an Incident)
  ATTACK_NETWORK_FLOOD,      // fake networks (a NetworkFlood)
  ATTACK_MANY_NAMES,         // one address under many network names (a ManyNames)
  ATTACK_FAKE_NETWORKS,      // a few fake networks that give themselves away (a FakeNetworks)
  ATTACK_EVIL_TWIN,          // somebody pretending to be a watched network (an EvilTwin)
  TOOL_NEARBY,               // a tool that shows itself (a ToolNearby)
};

// Disconnect frames about one network, or about many taken together.
struct Incident : AttackLife {
  uint8_t network[6];
  uint8_t channel;           // where it was heard loudest
  int8_t strongest_rssi;
  RecentCount recent_frames;
  RecentCount recent_to_everyone;
  uint32_t frames;           // without repetitions: what the limits are measured against
  uint32_t to_everyone;
  uint32_t deauth;
  uint32_t from_network;     // sent in the name of the access point; the rest in the name of devices
  uint32_t repeats;          // repetitions of frames already counted
  uint16_t reason;           // the reason code given; 0 = none readable
  bool reasons_differ;
  uint16_t sequence;         // the running number of the first frame
  bool sequences_differ;     // not all frames carried that number
  // what the network announces about itself, when it was heard (ScanBackend::findNetworkName)
  char name[NETWORK_NAME_SIZE];   // "" = hidden or not known (yet)
  uint8_t network_channel;        // its own channel; 0 = not known: 'channel' is said instead
  bool name_asked;                // asked for at least once
  uint32_t name_asked_at;
};

// Networks that were not there before, appearing in numbers.
struct NetworkFlood : AttackLife {
  RecentCount recent_new;     // new networks
  RecentCount recent_crowd;   // networks of the flood heard again
  uint32_t networks;          // new networks counted since it began
  uint32_t per_channel[NETWORK_CHANNEL_COUNT];   // where they were heard
  int8_t strongest_rssi;
  char example[NETWORK_NAME_SIZE];   // the name of one of them; "" when none showed a name

  // set once enough of its networks were found to carry one clock
  bool one_transmitter;
  uint8_t clock_id;           // the group of networks with that clock (NetworkReport::one_clock_id)
  uint32_t clock_networks;    // different networks that carried it
  int8_t clock_rssi;
  uint8_t clock_channel;

  // what its frames look like, when they look like those of a known tool
  uint8_t tool;               // Tool; TOOL_NONE = nothing known
  uint8_t list;               // NameList, when its names are from a tool's list
  uint32_t tool_frames;       // announcements with a number a known tool writes
};

// One address that announces itself under many network names.
struct ManyNames : AttackLife {
  uint8_t id;                 // NetworkReport::names_id
  uint8_t address[6];
  uint32_t names;             // different names counted
  int8_t strongest_rssi;
  uint8_t channel;
  char examples[2][NETWORK_NAME_SIZE];
};

// A few fake networks, found by what gives them away: a running number that stands
// still, or names from a tool's list.
struct FakeNetworks : AttackLife {
  uint8_t tool;               // Tool; TOOL_NONE = a tool, but no known one
  uint8_t list;               // NameList; LIST_NONE = found by their running number
  uint32_t networks;          // the most heard at one time
  int8_t strongest_rssi;
  uint8_t channel;
  char example[NETWORK_NAME_SIZE];
};

// A tool that shows itself: a Pwnagotchi announcing itself, or a network under the name
// a tool gives the network it sets up for its own use.
struct ToolNearby : AttackLife {
  uint8_t tool;               // Tool
  bool own_network;           // found by its network's name (else: it announces itself)
  uint8_t address[6];
  char name[NETWORK_NAME_SIZE];   // of the network, or the name the unit gives itself; "" = none read
  int8_t strongest_rssi;
  uint8_t channel;
};

// What gave a twin away. Each sign is followed and told by itself: one twin may show
// several, and one sign may stop while another goes on.
enum TwinSign : uint8_t {
  TWIN_STRANGER = 0,   // the name from a transmitter that is not remembered
  TWIN_WEAKER,         // a remembered transmitter with weaker protection
  TWIN_COPIED,         // a remembered transmitter heard with two clocks: its address is copied
  TWIN_SIGN_COUNT,
};

// Somebody pretending to be a watched network.
struct EvilTwin : AttackLife {
  char name[NETWORK_NAME_SIZE];   // of the watched network
  uint8_t sign;                   // TwinSign
  uint8_t address[6];             // the transmitter that gave it away
  uint8_t security;               // as that one announces the network
  uint8_t expected_security;      // as the network is remembered
  int8_t strongest_rssi;
  uint8_t channel;
  uint32_t frames;
};

class GuardModule : public cmdch::Module {
public:
  GuardModule(det::ScanBackend& backend, GuardStore& store);

  void begin();   // loads the settings; call once at boot

  // Keeps the counters across restarts in 'store', written this often while watching (and
  // when watching stops); 'clock' says when counting began. Without it they count from the
  // start of the board.
  void attachStats(det::StatsStore& store, det::TimeSource& clock, uint32_t save_millis = det::STATS_SAVE_MILLIS) {
    _stats = &store;
    _clock = &clock;
    _stats_save_millis = save_millis;
  }
  // Where the beginnings and ends of attacks go ("guard log").
  void attachEventLog(evlog::EventSink& log) { _events = &log; }

  // The work moves to the detector unit and back, see cmdch::Module.
  bool wantsToWork() const override { return _wanted; }
  void pause() override;
  void resume(bool work) override;
  bool isPaused() const { return _paused; }

  // Makes this module count its alerts against a limit it shares with other modules.
  void shareAlertBudget(cmdch::AlertBudget& shared) { _budget = &shared; }

  const char* name() const override { return "guard"; }
  void help(cmdch::Reply& reply) override;
  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override;
  void loop(cmdch::CommandChannel& channel, uint32_t now_millis) override;

  bool isRunning() const { return _running; }
  const GuardSettings& settings() const { return _settings; }
  int attacksNow() const;
  int toolsNearby() const;
  const WatchList& watched() const { return _watched; }
  uint32_t alertsSent() const { return _alerts_sent; }
  uint32_t alertCount() const override { return _alerts_sent; }
  bool describeState(char* text, size_t size) const override;
  uint32_t framesCounted() const { return _totals[GUARD_TOTAL_FRAMES]; }
  uint32_t networksHeard() const { return _networks_total; }
  uint32_t total(GuardTotal which) const { return _totals[which]; }

private:
  bool start();
  void stop(const char* reason);   // 'reason': for the log, why attacks going on are not followed further
  void loadTotals();
  void addWatchingTime();
  bool saveTotals();
  void saveTotalsWhenDue();
  void settleSince();
  void describeCounting(char* dest, size_t dest_size);
  void showTotals(cmdch::Reply& reply);
  void statsCommand(const char* value, cmdch::Reply& reply);
  void logBegin(AttackLife& attack, AttackKind kind);
  void logStopped(AttackLife& attack, AttackKind kind, const char* reason);
  void logEvent(uint8_t kind, const char* text, uint32_t age_millis);
  void restartText(int index, char* dest, size_t dest_size) const;
  void dropWhatTheRadioCounted();
  void takeFromRadio();
  void showStatus(cmdch::Reply& reply);
  void showList(cmdch::Reply& reply);

  void absorb(const DisconnectReport& report);
  void askNetworkName(Incident& incident);
  void count(Incident& incident, const DisconnectBucket& heard);
  Incident* findIncident(const uint8_t* network);
  Incident* incidentFor(const uint8_t* network);
  void absorbNetworks(const NetworkReport& report);
  void absorbOneClock(const NetworkReport& report);
  void absorbNames(const NetworkReport& report);
  void absorbTools(const ToolReport& report);
  void absorbWatch(const WatchReport& report);
  void startScan(cmdch::Reply& reply, int learn_index);
  void finishScan(cmdch::CommandChannel& channel);
  void giveScanUp(cmdch::CommandChannel& channel);
  void showWatched(cmdch::Reply& reply);
  void watchFromScan(const char* value, cmdch::Reply& reply);
  void unwatch(const char* value, cmdch::Reply& reply);
  bool storeWatched();   // stores the list and hands it to the radio side
  void noteToolNearby(uint8_t tool, bool own_network, const uint8_t* address, const char* name, int8_t rssi,
                      uint8_t channel);
  void drive(AttackLife& attack, AttackKind kind, cmdch::CommandChannel& channel);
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
  bool _learning;         // just started: the networks around are taken in, not judged
  uint32_t _learning_since;

  Incident _incidents[INCIDENT_CAPACITY];
  Incident _many;         // frames about networks that are not under attack themselves, taken together
  NetworkFlood _flood;
  ManyNames _names;
  FakeNetworks _fakes;
  ToolNearby _tools[TOOL_CAPACITY];

  WatchList _watched;
  EvilTwin _twins[WATCH_CAPACITY * TWIN_SIGN_COUNT];   // for each watched network, one for each sign
  // A watched network that restarted: its transmitters came back with new clocks starting
  // near zero. Told once, as a plain message (no alert), after the others had a moment to follow.
  struct RestartNote {
    bool pending;
    bool told;
    uint32_t first_at;
    uint32_t told_at;
    uint16_t transmitters;
    uint8_t address[6];   // the loudest of them
    uint8_t channel;
    int8_t rssi;
  };
  RestartNote _restarts[WATCH_CAPACITY];
  void tellRestarts(cmdch::CommandChannel& channel);
  ScanList _scan;                    // the last scan, for "guard watch <n>"
  bool _scan_valid;
  bool _scanning;
  uint32_t _scan_started;
  int _learn_index;                  // the watched network a running scan is for; -1: a plain scan

  uint32_t _networks_total;
  uint16_t _one_clock_now;   // the most networks with one clock, as of the latest look
  uint32_t _alerts_sent;

  // the counters kept across restarts
  det::StatsStore* _stats;
  det::TimeSource* _clock;
  uint32_t _stats_save_millis;
  uint32_t _totals[GUARD_TOTAL_COUNT];
  det::CountingStart _since;
  bool _totals_changed;
  uint32_t _totals_saved_at;
  bool _totals_save_failed;
  uint32_t _counted_at;        // watching time up to here is in the totals
  uint32_t _counted_millis;    // ... and this much of less than a second

  evlog::EventSink* _events;
  cmdch::AlertBudget _own_budget;   // used unless a shared one is set
  cmdch::AlertBudget* _budget;

  bool _wanted;            // watching, or to start by itself: what the user last asked for
  bool _paused;            // another board does the work
  bool _resumed;           // the pending start is not the one after a reboot
  uint32_t _start_delay;   // from the first loop() pass to the start that is pending
};

// Texts for the command channel.
void describeAttack(const Incident& incident, bool many_networks, uint32_t now, char* dest, size_t dest_size);
void describeAttackGoingOn(const Incident& incident, bool many_networks, uint32_t now, char* dest, size_t dest_size);
void describeAttackOver(const Incident& incident, bool many_networks, char* dest, size_t dest_size);
void describeFlood(const NetworkFlood& flood, uint32_t now, char* dest, size_t dest_size);
void describeFloodGoingOn(const NetworkFlood& flood, uint32_t now, char* dest, size_t dest_size);
void describeFloodOver(const NetworkFlood& flood, char* dest, size_t dest_size);
void describeNames(const ManyNames& names, char* dest, size_t dest_size);
void describeNamesGoingOn(const ManyNames& names, uint32_t now, char* dest, size_t dest_size);
void describeNamesOver(const ManyNames& names, char* dest, size_t dest_size);
void describeFakes(const FakeNetworks& fakes, char* dest, size_t dest_size);
void describeFakesGoingOn(const FakeNetworks& fakes, uint32_t now, char* dest, size_t dest_size);
void describeFakesOver(const FakeNetworks& fakes, char* dest, size_t dest_size);
void describeTwin(const EvilTwin& twin, char* dest, size_t dest_size);
void describeTwinGoingOn(const EvilTwin& twin, uint32_t now, char* dest, size_t dest_size);
void describeTwinOver(const EvilTwin& twin, char* dest, size_t dest_size);
void describeTool(const ToolNearby& tool, char* dest, size_t dest_size);
void describeToolStillHere(const ToolNearby& tool, uint32_t now, char* dest, size_t dest_size);
void describeToolGone(const ToolNearby& tool, char* dest, size_t dest_size);

}  // namespace guard
