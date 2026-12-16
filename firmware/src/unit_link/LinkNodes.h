#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../cmd_channel/CommandChannel.h"
#include "LinkEvents.h"
#include "LinkFiles.h"
#include "LinkRadio.h"
#include "LinkSession.h"

// What travels in a session between the Heltec and the detector unit, and the two ends
// that deal with it.
//
// The unit runs a command channel of its own with the detection modules in it. A command
// the user types reaches the Heltec, which hands its text on; the unit's channel carries it
// out as if it had been typed there; every message the unit's modules produce - answers and
// alerts alike - comes back as text and goes to the user the way the Heltec's own messages
// do. The same module code thus gives the same answers on either board.
//
// Who works. Both boards have the same detection modules; at any time those of one board
// work and those of the other are paused (see cmdch::Module). When a session begins the
// Heltec pauses its own and tells the unit which of them were at work: the unit's start in
// that state. The unit reports the state of its modules every second, so that the Heltec's
// can go on from there when the unit is lost. Whether a module works thus does not change
// when the work moves, in either direction.
// No hardware dependencies.

namespace unitlink {

const uint8_t MSG_COMMAND = RELIABLE_FLAG | 0x20;   // host -> unit: a command line
const uint8_t MSG_TEXT = RELIABLE_FLAG | 0x21;      // unit -> host: flags (1 byte), then a message for the user
const uint8_t TEXT_FLAG_ALERT = 0x01;               // nobody asked for it: also goes to the screen
const uint8_t MSG_MODULES = RELIABLE_FLAG | 0x22;   // host -> unit, first in a session: number of modules, who is to work (bits)
const uint8_t MSG_UNIT_STATE = 0x23;                // unit -> host, sent once: which modules want to work (bits),
                                                    // alerts raised in this session (4 bytes)

const uint8_t MSG_UNIT_REPORT = RELIABLE_FLAG | 0x24;   // unit -> host, when it is ready: what its self-test found
const uint8_t MSG_REST = RELIABLE_FLAG | 0x25;          // host -> unit: nothing to do, the power is about to be cut:
                                                        // store what is not stored yet
const uint8_t MSG_REST_READY = RELIABLE_FLAG | 0x26;    // unit -> host: all of it is stored and on its way

const size_t UNIT_STATE_SIZE = 5;
const int MAX_SWITCHED_MODULES = 8;                 // one bit each
const uint32_t UNIT_STATE_MILLIS = 1000;            // the unit reports this often, and at once after a change

enum NodeEvent {
  NODE_NOTHING = 0,
  NODE_CONNECTED,
  NODE_LOST,
  NODE_INCOMPATIBLE,   // (host only) a unit answered that cannot be used: another version of the link,
                       // or another program than the one expected (HostNode::unitHasOtherProgram())
  NODE_REPORT,         // (host only) the unit's self-test report has arrived, see HostNode::unitReport()
  NODE_REST_READY,     // (host only) the unit has stored everything: its power can be cut, see HostNode::rest()
};

// What the unit found when it tested itself at its start, before it answered the Heltec.
enum UnitResetReason : uint8_t {
  UNIT_RESET_UNKNOWN = 0,
  UNIT_RESET_POWER_ON,    // power, or its enable pin
  UNIT_RESET_SOFTWARE,    // its program asked for it
  UNIT_RESET_PANIC,       // its program crashed
  UNIT_RESET_WATCHDOG,    // its program hung
  UNIT_RESET_BROWNOUT,    // its supply gave way
};

const uint8_t UNIT_FAULT_MEMORY = 0x01;    // the external RAM is missing or too small
const uint8_t UNIT_FAULT_WIFI_24 = 0x02;   // WiFi does not start in the 2.4 GHz band
const uint8_t UNIT_FAULT_WIFI_5 = 0x04;    // ... in the 5 GHz band
const uint8_t UNIT_FAULT_BLE = 0x08;       // Bluetooth does not start

struct UnitReport {
  uint8_t reset_reason;   // UnitResetReason: why the unit last started
  uint8_t faults;         // UNIT_FAULT_...
  uint16_t psram_kb;      // external RAM found
};
const size_t UNIT_REPORT_SIZE = 4;

// A report the user has to hear about: something does not work, or the unit restarted for a
// reason that should not happen.
bool unitReportAbnormal(const UnitReport& report);
// "self-test OK, last restart: power on, psram 8192 k" /
// "self-test FAILED: wifi 5 GHz, bluetooth; last restart: brownout"
void describeUnitReport(const UnitReport& report, char* dest, size_t dest_size);

// The Heltec's end.
class HostNode {
public:
  // 'sink': where the messages of the unit go - the same place the Heltec's own go.
  // The other arguments: see HostSession.
  HostNode(Port& port, uint8_t* queue, size_t queue_size, const char* own_version, uint16_t max_message_len,
           uint8_t first_session, cmdch::Sink& sink);

  // The modules' stored files, which the unit gets a copy of and writes back to.
  void attachFiles(MirrorHost& files) { _files = &files; }
  // Where the events of the unit's guard go: the log this board keeps.
  void attachEvents(EventIntake& events) { _events = &events; }
  // Where this board is and what time it is, passed on every few seconds.
  void attachContext(det::PositionSource& position, det::TimeSource& clock) {
    _position = &position;
    _clock = &clock;
  }
  // The modules of this board whose work the unit takes over. The unit has the same ones in
  // the same order. The array must stay valid; at most MAX_SWITCHED_MODULES.
  void attachModules(cmdch::Module* const* modules, int count);
  // This board's radio, lent to the unit while the modules here are paused (LinkRadio.h).
  void attachRadio(RadioServer& radio) {
    _radio = &radio;
    radio.attach(_line);
  }
  // One line for 'unit' about that radio: "this board's radio: listens for the unit (WiFi 2.4 GHz)".
  // False: this board lends none.
  bool describeRadio(char* dest, size_t dest_size) const;

  // Call on every pass of the main loop, again while it does not return NODE_NOTHING.
  // Messages of the unit are delivered from inside this call. With NODE_CONNECTED the
  // attached modules have been paused (they do not write their files any more: the unit has
  // taken over), with NODE_LOST they have been resumed.
  NodeEvent loop(uint32_t now_millis);

  bool connected() const { return _session.connected(); }

  // After NODE_LOST: take no unit for this long, see HostSession::holdOff().
  void holdOff(uint32_t now_millis, uint32_t millis) { _session.holdOff(now_millis, millis); }
  bool holdingOff() const { return _session.holdingOff(); }

  // Hands a command over. False: no unit, or its queue is full (the command is not sent).
  bool sendCommand(const char* command, const char* args);

  // A unit with nothing to do is switched off, in three steps. askToRest(): the unit stores
  // what it has not stored yet and answers; NODE_REST_READY arrives behind the last piece of
  // its files (false: no session, or the queue is full). rest(): the session is ended from
  // this side and nobody is called; the modules of this board stay paused - there is nothing
  // to do - and its radio stays off. wake(): the unit is called again, and the session that
  // follows begins with nobody at work, as the last one ended. giveUpRest(): the unit did
  // not come back, the modules of this board take over (not at work).
  bool askToRest();
  void rest(uint32_t now_millis);
  void wake(uint32_t now_millis);
  void giveUpRest();
  bool resting() const { return _resting; }

  // Take only a unit that runs this build of its program (BUILD_ID_SIZE bytes); NULL: any.
  void expectBuild(const uint8_t* build) { _session.expectBuild(build); }

  const char* unitVersion() const { return _session.unitVersion(); }
  uint8_t unitLinkVersion() const { return _session.unitLinkVersion(); }
  bool unitHasOtherProgram() const { return _session.unitHasOtherProgram(); }
  // The self-test report of the unit of this session, once NODE_REPORT was returned.
  bool unitReported() const { return _reported; }
  // Is the module at this place of the attached list at work on the unit, as it last said?
  bool unitWorks(int index) const { return ((_unit_work >> index) & 1) != 0; }
  const UnitReport& unitReport() const { return _report; }
  // Alerts the unit's modules raised about what they watch for (as cmdch::Module::alertCount()
  // counts them), since this firmware started.
  uint32_t alertsFromUnit() const { return _alerts + _session_alerts; }

private:
  class SessionLine : public RadioLine {
  public:
    explicit SessionLine(HostSession& session) : _session(session) { }
    bool send(uint8_t type, const uint8_t* payload, size_t len) override {
      return _session.send(type, payload, len);
    }

  private:
    HostSession& _session;
  };

  void sendContext(uint32_t now_millis);

  HostSession _session;
  SessionLine _line;
  RadioServer* _radio;
  cmdch::Sink& _sink;
  EventIntake* _events;
  uint32_t _alerts;           // of the sessions that have ended
  uint32_t _session_alerts;   // of this one, as the unit last said
  MirrorHost* _files;
  det::PositionSource* _position;
  det::TimeSource* _clock;
  bool _context_sent;
  uint32_t _context_at;
  cmdch::Module* const* _modules;
  int _module_count;
  uint8_t _unit_work;   // which modules work on the unit, as it last said
  bool _reported;
  UnitReport _report;
  bool _resting;        // the session was ended by rest(): the modules here are paused, with nothing to do
};

// A module for the Heltec's command channel: while a unit is connected it takes the
// commands of the detection and hands them over. Without a unit it takes none, and the
// modules after it in the channel answer them. Add it BEFORE the modules it stands in for.
class RemoteCommands : public cmdch::Module {
public:
  // 'commands': the command words to hand over ("det", "guard"); the array must stay valid.
  RemoteCommands(HostNode& node, const char* const* commands, int command_count);

  const char* name() const override { return "unit"; }
  void help(cmdch::Reply&) override { }   // the modules it stands in for list their commands
  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override;
  uint32_t alertCount() const override { return _node.alertsFromUnit(); }

protected:
  bool handsOver(const char* command) const;   // is it one of the command words?

  HostNode& _node;
  const char* const* _commands;
  int _command_count;
};

// The unit's enable pin and the line to it, in the Heltec's hands. Implemented by the firmware glue.
class UnitPower {
public:
  virtual ~UnitPower() { }
  virtual void enable(bool on) = 0;   // off holds the unit in reset
  // The line to the unit is not used again until this board restarts (it has no unit, or the
  // unit was given up): the serial driver can be shut down, which gives its buffers back to
  // a board that now has to detect by itself.
  virtual void lineNotNeeded() { }
};

// What the Heltec keeps across its restarts about the unit. Implemented by the firmware glue.
class UnitMemory {
public:
  virtual ~UnitMemory() { }
  virtual bool unitExpected() = 0;                // a unit has worked with this board
  virtual void rememberUnit(bool expected) = 0;
};

// The unit's program, in the Heltec's hands: a Heltec that carries it writes it into a unit
// that holds none or another one. Implemented by UnitFlasher.
enum ProgramStep : uint8_t {
  PROGRAM_IDLE = 0,
  PROGRAM_CALLING,     // the unit's bootloader is called; nothing has answered yet
  PROGRAM_WRITING,     // it answered: the program is being written
  PROGRAM_DONE,        // written, checked, and the unit restarted into it
  PROGRAM_NO_ANSWER,   // no bootloader answered: no unit there, or not wired for this
  PROGRAM_FAILED,      // see failure()
};

class UnitProgrammer {
public:
  virtual ~UnitProgrammer() { }
  virtual const uint8_t* build() const = 0;   // of the program it writes, BUILD_ID_SIZE bytes
  // Begins to write; 'attempt' counts from 1. False: it cannot (see failure()).
  virtual bool start(uint32_t now_millis, int attempt) = 0;
  // Call on every pass of the main loop while at work; does a little each time.
  virtual ProgramStep loop(uint32_t now_millis) = 0;
  virtual uint8_t percent() const = 0;        // how much has been written
  virtual const char* failure() const = 0;
};

const uint8_t PROGRAM_TRIES = 3;   // per run of the Heltec

// How the Heltec deals with its unit.
//
// A unit that is soldered in (UNIT_FIXED) is there or it is not. The Heltec looks for it
// for a while after its own start; a board that never had a unit then stops looking and
// works alone until its next restart. Such a board looks only briefly (a unit with its
// program answers within a few seconds): the search is over, and the line's memory given
// back, before the board's own detection starts. A board that did have one (UnitMemory) tells the user
// when the unit does not answer. A unit that falls silent while working has hung or
// restarted: it gets a moment to come back by itself (it then tells why it restarted), after
// that it is restarted by its enable pin (UnitPower). A session shorter than
// UNIT_STABLE_MILLIS, and a restart the unit does not come back from, count as failures:
// after 'give_up_after' of them in a row the unit is switched off until the Heltec restarts.
//
// A unit with nothing to do is switched off (UnitPolicy::rest_after_millis, and only with a
// UnitPower): when none of its modules is at work or about to start, and no command for them
// has come for that long, the Heltec has it store everything, ends the session and holds its
// enable pin low. The unit draws next to nothing then. The modules of the Heltec stay paused
// meanwhile, with nothing to do either. The next command for the modules lets go of the pin
// and is kept until the unit is back, a few seconds later, and carried out there: the
// answers are the unit's, as always. Nothing of this is told to the user; 'unit' and 'status'
// show it. A unit that does not come back within UNIT_WAKE_MILLIS is a lost unit: the
// Heltec's modules take over and the kept commands are carried out here.
//
// A Heltec that carries the unit's program (UnitProgrammer) takes only a unit that runs
// exactly that build. One that answers with another build, or with another version of the
// link, gets the program written into it; so does - once the time to look for a unit has
// passed without an answer - whatever answers as a bootloader on the programming wires:
// a unit that holds no program yet. Meanwhile the Heltec works alone. At most
// PROGRAM_TRIES times per run; when no bootloader answers, everything is as without this.
//
// A unit in a socket (UNIT_PLUGGABLE) can come and go at any time: the Heltec looks for it
// always. One that keeps coming and going (a loose contact) would move the work back and
// forth every few seconds: after the second short session in a row the Heltec keeps the work
// for UNIT_FIRST_HOLD_MILLIS before it takes a unit again, and for twice as long after each
// further one, up to UNIT_MAX_HOLD_MILLIS.
struct UnitPolicy {
  uint32_t search_millis;   // how long a unit is looked for after the start and after a restart of it; 0: always
  uint8_t give_up_after;    // failures in a row that end it; 0: never, the unit is held off instead
  uint32_t first_search_millis;   // the same on a board that never had a unit (0: as search_millis)
  uint32_t rest_after_millis;     // a unit with nothing to do for this long is switched off; 0: never
};
// (5 s, one call of the unit's bootloader of 1.6 s: over before the modules' own start 8 s after the board's)
const UnitPolicy UNIT_FIXED = { 15000, 3, 5000, 30000 };
const UnitPolicy UNIT_PLUGGABLE = { 0, 0, 0, 0 };

const uint32_t UNIT_STABLE_MILLIS = 5 * 60 * 1000;
const uint32_t UNIT_GRACE_MILLIS = 2000;    // a silent unit may come back by itself for this long
const uint32_t UNIT_RESET_MILLIS = 100;     // how long its enable pin is held low
const uint32_t UNIT_FIRST_HOLD_MILLIS = 30 * 1000;
const uint32_t UNIT_MAX_HOLD_MILLIS = 5 * 60 * 1000;
const uint32_t UNIT_REST_ANSWER_MILLIS = 5000;   // a unit asked to store everything answers within this
const uint32_t UNIT_WAKE_MILLIS = 10000;         // a unit that was switched off is back within this
const int UNIT_HELD_COMMANDS = 2;                // commands kept for a unit that is waking up

// RemoteCommands that also runs the link: add this one to the Heltec's command channel
// (before the modules it stands in for) and nothing else has to call HostNode::loop().
// It tells the user when a unit takes over, when it is lost, when it cannot be used and
// when its self-test found something, and answers:
//
//   unit           where the unit is, and what its self-test found
//   unit forget    the unit was removed for good: do not miss it at the next start
class UnitSwitch : public RemoteCommands {
public:
  UnitSwitch(HostNode& node, const char* const* commands, int command_count,
             const UnitPolicy& policy = UNIT_FIXED);

  void attachPower(UnitPower& power) { _power = &power; }
  void attachMemory(UnitMemory& memory) { _memory = &memory; }
  // This board carries the unit's program: only a unit that runs it is taken, others get it.
  void attachProgrammer(UnitProgrammer& programmer) {
    _programmer = &programmer;
    _node.expectBuild(programmer.build());
  }

  void help(cmdch::Reply& reply) override;
  bool handleCommand(const char* command, const char* args, cmdch::Reply& reply) override;
  void loop(cmdch::CommandChannel& channel, uint32_t now_millis) override;
  // While a unit works: the states of the modules it stands in for, as they are on the unit
  // ("det ON, guard OFF"); the paused modules of this board say nothing of themselves then.
  // Takes the command words for the modules' names: they must be in the order of the modules
  // attached to the node.
  bool describeState(char* text, size_t size) const override;

  // One line for 'status', e.g. "unit: 0.6.0, connected 2h 10m" or "unit: lost 12s ago, losses: 1".
  void describe(char* dest, size_t dest_size) const;

  uint32_t connections() const { return _connections; }
  uint32_t losses() const { return _losses; }
  uint32_t restarts() const { return _restarts; }   // of the unit, by its enable pin
  uint32_t rests() const { return _rests; }         // times the unit was switched off with nothing to do
  bool asleep() const { return _state == UNIT_ASLEEP; }
  bool programming() const { return _state == UNIT_PROGRAMMING; }
  bool lookingForUnit() const { return _state == UNIT_AWAITED || _state == UNIT_LOST; }

private:
  enum State : uint8_t {
    UNIT_AWAITED = 0,     // looked for, not seen since this board started
    UNIT_ABSENT,          // this board has none
    UNIT_CONNECTED,
    UNIT_LOST,            // was connected; expected back
    UNIT_GIVEN_UP,        // does not answer, or failed too often: left alone until a restart
    UNIT_INCOMPATIBLE,
    UNIT_PROGRAMMING,     // its program is being written into it
    UNIT_ASLEEP,          // switched off with nothing to do
    UNIT_WAKING,          // let go of again for a command; not yet back
  };

  void restLoop(uint32_t now_millis);
  void fallAsleep(uint32_t now_millis);
  void holdCommand(const char* command, const char* args, cmdch::Reply& reply);
  void wakeFailed(cmdch::CommandChannel& channel, uint32_t now_millis);
  bool startProgramming(uint32_t now_millis, bool unit_answered);
  void programLoop(cmdch::CommandChannel& channel, uint32_t now_millis);
  void tellIncompatible(cmdch::CommandChannel& channel, uint32_t now_millis);
  void unitLost(cmdch::CommandChannel& channel, uint32_t now_millis);
  void attemptFailed(cmdch::CommandChannel& channel, uint32_t now_millis);
  void restartUnit(uint32_t now_millis);
  void giveUp(cmdch::CommandChannel& channel, uint32_t now_millis);
  void endTheSearch(State state, uint32_t now_millis);

  UnitPolicy _policy;
  UnitPower* _power;
  UnitMemory* _memory;
  State _state;
  bool _started;
  bool _expected;           // this board has (had) a unit
  uint32_t _now;
  uint32_t _since;          // when _state began
  uint32_t _attempt_at;     // since when the unit is being waited for
  bool _restart_due;        // the unit gets its moment, then its enable pin
  bool _in_reset;
  uint32_t _reset_at;
  uint32_t _connections;
  uint32_t _losses;
  uint32_t _restarts;
  uint8_t _failed_in_a_row;
  uint32_t _hold_millis;    // (pluggable) the wait that began with the last loss
  UnitProgrammer* _programmer;
  uint8_t _program_tries;        // in this run
  bool _program_for_answerer;    // a unit answered on the link with another program (else: nothing answered)
  bool _program_told;            // the user was told that it is being written
  bool _no_bootloader;           // no bootloader answered: not tried again in this run
  bool _program_failed;          // given up after PROGRAM_TRIES
  uint32_t _quiet_since;         // since when the unit has had nothing to do and no command came
  bool _rest_asked;              // the unit was asked to store everything; its answer is awaited
  uint32_t _rest_asked_at;
  bool _rest_refused;            // it did not answer that: left on for the rest of this session
  uint32_t _rests;
  int _held_count;               // commands kept for the unit that is waking up
  char _held[UNIT_HELD_COMMANDS][cmdch::MAX_COMMAND_LEN + 1];
};

// The unit's end.
class UnitNode {
public:
  UnitNode(Port& port, uint8_t* queue, size_t queue_size, const char* own_version);

  // The unit's command channel is built with this sink, then attached.
  cmdch::Sink& sink() { return _sink; }
  void attach(cmdch::CommandChannel& channel) { _channel = &channel; }
  // The copy of the modules' files, and where and when the unit is.
  void attachFiles(MirrorUnit& files) { _files = &files; }
  // The events of the guard here, for the log the Heltec keeps.
  void attachEvents(EventRelay& events) { _events = &events; }
  void attachContext(UnitContext& context) { _context = &context; }
  // The detection modules, the same ones in the same order as on the Heltec. They are paused
  // here and now, resumed when a session is ready and paused again when it is lost. The
  // array must stay valid; at most MAX_SWITCHED_MODULES. Do not call their begin().
  void attachModules(cmdch::Module* const* modules, int count);
  // The Heltec's radio, which this unit puts to use beside its own (LinkRadio.h).
  void attachRadio(RemoteRadio& radio) {
    _radio = &radio;
    radio.attach(_line);
  }
  // The build of this program, told to every Heltec that calls (BUILD_ID_SIZE bytes).
  void setBuild(const uint8_t* build) { _session.setBuild(build); }
  // What the self-test at the start found: sent to the Heltec whenever a session is ready.
  void setReport(const UnitReport& report) {
    _report = report;
    _report_set = true;
  }

  // Call on every pass of the main loop, again while it does not return NODE_NOTHING.
  // NODE_CONNECTED comes when the session is on AND the files have arrived AND the Heltec
  // has said who is to work: the modules have read their settings and start. From then
  // until NODE_LOST the last call of a pass (the one that returns NODE_NOTHING) also runs
  // the command channel: commands are carried out and the modules do their work there.
  NodeEvent loop(uint32_t now_millis);

  bool connected() const { return _ready; }
  const char* hostVersion() const { return _session.hostVersion(); }
  uint16_t hostMaxMessageLen() const { return _session.maxMessageLen(); }
  uint32_t textsDropped() const { return _sink.dropped; }   // messages that found no room in the queue

private:
  class LinkSink : public cmdch::Sink {
  public:
    explicit LinkSink(UnitSession& session) : dropped(0), _session(session) { }
    void deliver(const char* text, bool is_alert) override;
    uint32_t dropped;

  private:
    UnitSession& _session;
  };

  class SessionLine : public RadioLine {
  public:
    explicit SessionLine(UnitSession& session) : _session(session) { }
    bool send(uint8_t type, const uint8_t* payload, size_t len) override {
      return _session.send(type, payload, len);
    }

  private:
    UnitSession& _session;
  };

  uint8_t workBits() const;
  void reportState(uint32_t now_millis);

  UnitSession _session;
  LinkSink _sink;
  SessionLine _line;
  RemoteRadio* _radio;
  cmdch::CommandChannel* _channel;
  MirrorUnit* _files;
  EventRelay* _events;
  UnitContext* _context;
  bool _ready;   // session on, files here: NODE_CONNECTED was told
  cmdch::Module* const* _modules;
  int _module_count;
  bool _work_told;      // the Heltec has said who is to work in this session
  uint8_t _work;
  bool _report_set;
  UnitReport _report;
  uint32_t _alerts_at_ready;   // what the modules had counted when this session became ready
  bool _resting;        // the Heltec is about to cut the power: the modules are paused, their data stored
  bool _rest_told;      // ... and the Heltec was told that all of it is on its way
  bool _state_reported;
  uint8_t _state_work;
  uint32_t _state_alerts;
  uint32_t _state_at;
};

}  // namespace unitlink
