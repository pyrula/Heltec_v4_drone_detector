#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../cmd_channel/CommandChannel.h"
#include "LinkFiles.h"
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

const size_t UNIT_STATE_SIZE = 5;
const int MAX_SWITCHED_MODULES = 8;                 // one bit each
const uint32_t UNIT_STATE_MILLIS = 1000;            // the unit reports this often, and at once after a change

enum NodeEvent {
  NODE_NOTHING = 0,
  NODE_CONNECTED,
  NODE_LOST,
  NODE_INCOMPATIBLE,   // (host only) a unit with another version of the link answered
};

// The Heltec's end.
class HostNode {
public:
  // 'sink': where the messages of the unit go - the same place the Heltec's own go.
  // The other arguments: see HostSession.
  HostNode(Port& port, uint8_t* queue, size_t queue_size, const char* own_version, uint16_t max_message_len,
           uint8_t first_session, cmdch::Sink& sink);

  // The modules' stored files, which the unit gets a copy of and writes back to.
  void attachFiles(MirrorHost& files) { _files = &files; }
  // Where this board is and what time it is, passed on every few seconds.
  void attachContext(det::PositionSource& position, det::TimeSource& clock) {
    _position = &position;
    _clock = &clock;
  }
  // The modules of this board whose work the unit takes over. The unit has the same ones in
  // the same order. The array must stay valid; at most MAX_SWITCHED_MODULES.
  void attachModules(cmdch::Module* const* modules, int count);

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

  const char* unitVersion() const { return _session.unitVersion(); }
  uint8_t unitLinkVersion() const { return _session.unitLinkVersion(); }
  // Alerts the unit's modules raised about what they watch for (as cmdch::Module::alertCount()
  // counts them), since this firmware started.
  uint32_t alertsFromUnit() const { return _alerts + _session_alerts; }

private:
  void sendContext(uint32_t now_millis);

  HostSession _session;
  cmdch::Sink& _sink;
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
  HostNode& _node;

private:
  const char* const* _commands;
  int _command_count;
};

// A unit that keeps coming and going (a loose wire, a supply that gives way when its radio
// starts) would move the work back and forth every few seconds and flood the user with
// notices. So: a session shorter than UNIT_STABLE_MILLIS counts as a failed one; after the
// second failed one in a row the Heltec keeps the work for a while before it takes a unit
// again, and for twice as long after each further one.
const uint32_t UNIT_STABLE_MILLIS = 5 * 60 * 1000;
const uint32_t UNIT_FIRST_HOLD_MILLIS = 30 * 1000;
const uint32_t UNIT_MAX_HOLD_MILLIS = 5 * 60 * 1000;

// RemoteCommands that also runs the link: add this one to the Heltec's command channel
// (before the modules it stands in for) and nothing else has to call HostNode::loop().
// It tells the user when a unit takes over, when it is lost and when it cannot be used.
class UnitSwitch : public RemoteCommands {
public:
  UnitSwitch(HostNode& node, const char* const* commands, int command_count);

  void loop(cmdch::CommandChannel& channel, uint32_t now_millis) override;

  // One line for 'status', e.g. "unit: 0.6.0, connected 2h 10m" or "unit: lost 12s ago, losses: 1".
  void describe(char* dest, size_t dest_size) const;

  uint32_t connections() const { return _connections; }
  uint32_t losses() const { return _losses; }

private:
  enum State : uint8_t {
    UNIT_NEVER_SEEN = 0,
    UNIT_CONNECTED,
    UNIT_LOST,
    UNIT_INCOMPATIBLE,
  };

  State _state;
  uint32_t _now;
  uint32_t _since;          // when _state began
  uint32_t _connections;
  uint32_t _losses;
  uint8_t _failed_in_a_row;
  uint32_t _hold_millis;    // the wait that began with the last loss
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
  void attachContext(UnitContext& context) { _context = &context; }
  // The detection modules, the same ones in the same order as on the Heltec. They are paused
  // here and now, resumed when a session is ready and paused again when it is lost. The
  // array must stay valid; at most MAX_SWITCHED_MODULES. Do not call their begin().
  void attachModules(cmdch::Module* const* modules, int count);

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

  uint8_t workBits() const;
  void reportState(uint32_t now_millis);

  UnitSession _session;
  LinkSink _sink;
  cmdch::CommandChannel* _channel;
  MirrorUnit* _files;
  UnitContext* _context;
  bool _ready;   // session on, files here: NODE_CONNECTED was told
  cmdch::Module* const* _modules;
  int _module_count;
  bool _work_told;      // the Heltec has said who is to work in this session
  uint8_t _work;
  uint32_t _alerts_at_ready;   // what the modules had counted when this session became ready
  bool _state_reported;
  uint8_t _state_work;
  uint32_t _state_alerts;
  uint32_t _state_at;
};

}  // namespace unitlink
