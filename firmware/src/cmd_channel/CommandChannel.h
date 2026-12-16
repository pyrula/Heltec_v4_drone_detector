#pragma once

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

// Local command channel for the companion firmware.
//
// The phone app sends plain chat messages on one dedicated channel. Instead of being
// transmitted over LoRa they are handed to this class, which parses them as commands,
// lets the registered modules answer, and delivers the answers (and unsolicited alerts)
// back as ordinary messages on the same channel.
//
// This file has no Arduino or MeshCore dependencies, so it can be unit tested on a PC.
//
// Threading: everything here runs in the main loop(). A module that collects data in
// another task (WiFi or BLE callbacks) must hand it over to its own loop() first.

namespace cmdch {

const size_t MAX_COMMAND_LEN = 160;   // longest command line accepted from the app
const size_t MAX_MESSAGE_LEN = 160;   // upper bound of one outgoing message
const int MAX_PENDING_COMMANDS = 4;   // commands waiting for the next loop()
const int MAX_MODULES = 10;

// Where outgoing messages go. Implemented by the firmware glue (and by tests).
class Sink {
public:
  virtual ~Sink() { }
  // Delivers one complete message. 'is_alert' is true for messages nobody asked for.
  virtual void deliver(const char* text, bool is_alert) = 0;
};

// Collects the lines of one answer and packs them into as few messages as possible.
// Lines are joined with '\n'. A message is sent when the next line would not fit,
// and whatever is left is sent when the Reply goes out of scope.
class Reply {
public:
  Reply(Sink& sink, size_t max_message_len, bool is_alert = false);
  ~Reply();

  void line(const char* text);
  void printf(const char* format, ...) __attribute__((format(printf, 2, 3)));
  void vprintf(const char* format, va_list args);
  void flush();

  int messageCount() const { return _message_count; }

private:
  Reply(const Reply&);
  Reply& operator=(const Reply&);

  void sendChunk(const char* text, size_t len);

  Sink& _sink;
  size_t _max_len;
  size_t _len;
  int _message_count;
  bool _is_alert;
  char _buffer[MAX_MESSAGE_LEN + 1];
};

class CommandChannel;

// A group of related commands. Add new firmware features by writing a Module.
class Module {
public:
  virtual ~Module() { }
  virtual const char* name() const = 0;

  // Adds one line per command, e.g. "status - battery, radio, counters".
  virtual void help(Reply& reply) = 0;

  // 'command' is lower case, 'args' is the rest of the line ("" when there is none).
  // Returns false when the command belongs to another module.
  virtual bool handleCommand(const char* command, const char* args, Reply& reply) = 0;

  // Called on every main loop pass. Raise alerts with channel.alert().
  virtual void loop(CommandChannel& channel, uint32_t now_millis) { }

  // How many alerts about what it watches for (not notices about itself) this module has
  // raised since the start.
  virtual uint32_t alertCount() const { return 0; }

  // What 'status' says of this module, in a word or two: "det ON". False when it has
  // nothing to say.
  virtual bool describeState(char* text, size_t size) const { return false; }

  // The three below are for modules whose work can move to another board (the detector
  // unit) and back. Other modules leave them as they are.
  //
  // Is the module at work, or is it to start by itself? This state moves with the work.
  virtual bool wantsToWork() const { return false; }
  // Another board takes over: stop, store what is not stored yet, and until resume() use
  // neither the radio nor the stored files.
  virtual void pause() { }
  // The work is here (again): read the stored files anew, the other board may have changed
  // them, and go to work when 'work' says so, whatever the stored settings say.
  virtual void resume(bool work) { (void)work; }
};

class CommandChannel {
public:
  CommandChannel(Sink& sink, size_t max_message_len);

  bool addModule(Module* module);

  // Queues a command line typed by the user. Executed on the next loop().
  // Returns false when the queue is full; the user is told about it.
  bool submit(const char* text, size_t len);

  void loop(uint32_t now_millis);

  // Sends an unsolicited message right away.
  void alert(const char* format, ...) __attribute__((format(printf, 2, 3)));

  // The alerts of all modules together, see Module::alertCount().
  uint32_t alertCount() const;

  // The states of all modules in one line, see Module::describeState(): "det ON, guard OFF".
  // An empty text when no module has anything to say.
  void describeStates(char* text, size_t size) const;

  bool hasPendingCommands() const { return _pending_count > 0 || _dropped; }
  size_t maxMessageLen() const { return _max_message_len; }
  // (the detector unit learns the length its host takes only when the two connect)
  void setMaxMessageLen(size_t max_message_len) { _max_message_len = max_message_len; }

  // For alerts of several lines: cmdch::Reply alert(channel.sink(), channel.maxMessageLen(), true);
  Sink& sink() { return _sink; }

private:
  void execute(const char* line);

  Sink& _sink;
  size_t _max_message_len;

  Module* _modules[MAX_MODULES];
  int _module_count;

  char _pending[MAX_PENDING_COMMANDS][MAX_COMMAND_LEN + 1];   // ring buffer
  int _pending_head;
  int _pending_count;
  bool _dropped;
};

}  // namespace cmdch
