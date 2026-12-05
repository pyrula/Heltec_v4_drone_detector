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
// No hardware dependencies.

namespace unitlink {

const uint8_t MSG_COMMAND = RELIABLE_FLAG | 0x20;   // host -> unit: a command line
const uint8_t MSG_TEXT = RELIABLE_FLAG | 0x21;      // unit -> host: flags (1 byte), then a message for the user
const uint8_t TEXT_FLAG_ALERT = 0x01;               // nobody asked for it: also goes to the screen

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

  // Call on every pass of the main loop, again while it does not return NODE_NOTHING.
  // Messages of the unit are delivered from inside this call. After NODE_CONNECTED the
  // modules on this board must not write their files any more: the unit has taken over.
  NodeEvent loop(uint32_t now_millis);

  bool connected() const { return _session.connected(); }

  // Hands a command over. False: no unit, or its queue is full (the command is not sent).
  bool sendCommand(const char* command, const char* args);

  const char* unitVersion() const { return _session.unitVersion(); }
  uint8_t unitLinkVersion() const { return _session.unitLinkVersion(); }
  uint32_t alertsFromUnit() const { return _alerts; }   // since this firmware started

private:
  void sendContext(uint32_t now_millis);

  HostSession _session;
  cmdch::Sink& _sink;
  uint32_t _alerts;
  MirrorHost* _files;
  det::PositionSource* _position;
  det::TimeSource* _clock;
  bool _context_sent;
  uint32_t _context_at;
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

private:
  HostNode& _node;
  const char* const* _commands;
  int _command_count;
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

  // Call on every pass of the main loop, again while it does not return NODE_NOTHING.
  // NODE_CONNECTED comes when the session is on AND the files have arrived: the modules can
  // read their settings and start. From then until NODE_LOST the last call of a pass (the
  // one that returns NODE_NOTHING) also runs the command channel: commands are carried out
  // and the modules do their work there.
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

  UnitSession _session;
  LinkSink _sink;
  cmdch::CommandChannel* _channel;
  MirrorUnit* _files;
  UnitContext* _context;
  bool _ready;   // session on, files here: NODE_CONNECTED was told
};

}  // namespace unitlink
