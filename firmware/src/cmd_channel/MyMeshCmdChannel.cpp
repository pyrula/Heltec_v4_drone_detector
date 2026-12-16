#ifdef WITH_CMD_CHANNEL

// Glue between MyMesh (the companion firmware) and the command channel.
//
// The channel is an ordinary group channel named CMD_CHANNEL_NAME. It is created on first
// boot with a random secret, so nobody else can send to it. Text the app sends on it is
// never transmitted: it is executed as a command instead. Answers and alerts are put into
// the same message queue that holds received channel messages, so the app shows them as
// messages from CMD_CHANNEL_SENDER, also after it was disconnected for a while.

#include "MyMesh.h"

#include <string.h>

#include "BluetoothSleepSetup.h"
#include "BuildCheck.h"
#include "CommandChannel.h"
#include "SystemModule.h"

#ifdef WITH_DETECTOR
  #include "../detector/DetectorSetup.h"
#endif
#ifdef WITH_LORA_SWITCH
  #include "../lora_switch/LoraSetup.h"
#endif
#ifdef WITH_DETECTOR_UNIT
  #include "../unit_link/UnitSetup.h"
#endif

#ifndef CMD_CHANNEL_NAME
  #define CMD_CHANNEL_NAME "NodeCmd"
#endif
#ifndef CMD_CHANNEL_SENDER
  #define CMD_CHANNEL_SENDER "node"
#endif

// Companion protocol codes. Same values as the private #defines in MyMesh.cpp.
#define CC_RESP_CODE_CHANNEL_MSG_RECV      8
#define CC_RESP_CODE_CHANNEL_MSG_RECV_V3  17
#define CC_PUSH_CODE_MSG_WAITING        0x83
#define CC_CMD_SEND_CHANNEL_TXT_MSG        3
#define CC_ERR_CODE_BAD_STATE              4

#define CC_SENDER_PREFIX      CMD_CHANNEL_SENDER ": "
#define CC_SENDER_PREFIX_LEN  (sizeof(CC_SENDER_PREFIX) - 1)

class MeshSink : public cmdch::Sink {
public:
  void deliver(const char* text, bool is_alert) override {
    the_mesh.deliverCmdChannelText(text, is_alert);
  }
};

static MeshSink mesh_sink;
static cmdch::CommandChannel command_channel(mesh_sink, MAX_TEXT_LEN - CC_SENDER_PREFIX_LEN);
static SystemModule system_module;

int MyMesh::findCmdChannelIdx() {
  ChannelDetails details;
  for (int idx = 0; getChannel(idx, details); idx++) {
    if (strncmp(details.name, CMD_CHANNEL_NAME, sizeof(details.name)) == 0) {
      return idx;
    }
  }
  return -1;
}

int MyMesh::createCmdChannel() {
  static const uint8_t zeroes[16] = { 0 };

  ChannelDetails details;
  for (int idx = 0; getChannel(idx, details); idx++) {
    bool is_free = details.name[0] == 0 && memcmp(details.channel.secret, zeroes, sizeof(zeroes)) == 0;
    if (!is_free) {
      continue;
    }
    memset(&details, 0, sizeof(details));
    StrHelper::strncpy(details.name, CMD_CHANNEL_NAME, sizeof(details.name));
    getRNG()->random(details.channel.secret, 16);   // 128-bit key, known to this node only
    if (!setChannel(idx, details)) {
      return -1;
    }
    saveChannels();
    return idx;
  }
  return -1;   // all channel slots are in use
}

void MyMesh::setupCmdChannel() {
  if (!builtForThisFirmware()) {
    // Reading MyMesh's data at the places of another variant would do harm: the module
    // stays out of it altogether and the firmware works as a plain companion.
    Serial.println("Detector module DISABLED: its object files were built for another firmware variant. "
                   "Build again with scripts/build.cmd.");
    return;
  }
  if (findCmdChannelIdx() < 0) {
    createCmdChannel();
  }
  command_channel.addModule(&system_module);
#ifdef WITH_LORA_SWITCH
  command_channel.addModule(setupLoraModule());
#endif
  command_channel.addModule(setupBluetoothSleep());   // NULL (built without it) is ignored
#ifdef BLE_PIN_CODE
  // The firmware brings Bluetooth up for the app right after this. A build without the
  // Bluetooth app link leaves the radio alone until the detector listens for Bluetooth.
  bluetoothStackStarts();
#endif
#ifdef WITH_DETECTOR
  command_channel.addModule(setupTimeZoneModule());   // first: the stored zone is in use before anything shows a time
  cmdch::Module* detector = setupDetectorModule();   // NULL (unsupported platform) is ignored
  cmdch::Module* guard = setupGuardModule();
  // The logs are kept on this board, whichever board the modules work on: their commands
  // ("det log ...", "guard log ...") are answered here, ahead of the link that hands "det" and
  // "guard" over.
  command_channel.addModule(setupLogCommands());
#ifdef WITH_DETECTOR_UNIT
  // The link to a detector unit: in front of the two modules, whose commands it hands over
  // while a unit does their work.
  command_channel.addModule(setupUnitSwitch(detector, guard, command_channel.sink(),
                                            (uint16_t)command_channel.maxMessageLen()));
#endif
  command_channel.addModule(detector);
  command_channel.addModule(guard);
#endif
}

void MyMesh::loopCmdChannel() {
  if (!builtForThisFirmware()) {
    return;
  }
  command_channel.loop(millis());
}

bool MyMesh::interceptCmdChannelMsg(uint8_t channel_idx, const char* text, int len) {
  if (!builtForThisFirmware()) {
    return false;
  }
  ChannelDetails details;
  if (!getChannel(channel_idx, details)) {
    return false;
  }
  if (strncmp(details.name, CMD_CHANNEL_NAME, sizeof(details.name)) != 0) {
    return false;
  }
  if (len > 0) {
    command_channel.submit(text, len);
  }
  return true;   // handled here, must not be transmitted
}

// Called with every command frame of the app, before MeshCore looks at it. With LoRa switched
// off ('lora off') a frame that asks for something to be sent is answered with an error at
// once, so the app does not show a message as sent that never left; the user is told on the
// command channel as well. Text for the command channel itself is not sent anyway.
bool MyMesh::refuseWhileLoraOff(size_t len) {
#ifdef WITH_LORA_SWITCH
  if (!builtForThisFirmware() || len < 1) {
    return false;
  }
  bool to_command_channel = false;
  if (cmd_frame[0] == CC_CMD_SEND_CHANNEL_TXT_MSG && len >= 3) {
    ChannelDetails details;
    to_command_channel = getChannel(cmd_frame[2], details) &&
                         strncmp(details.name, CMD_CHANNEL_NAME, sizeof(details.name)) == 0;
  }
  if (!loraRefuses(cmd_frame[0], len, to_command_channel)) {
    return false;
  }
  writeErrFrame(CC_ERR_CODE_BAD_STATE);
  return true;
#else
  (void)len;
  return false;
#endif
}

void MyMesh::deliverCmdChannelText(const char* text, bool notify_ui) {
  if (!builtForThisFirmware()) {
    return;
  }
  int channel_idx = findCmdChannelIdx();
  if (channel_idx < 0) {   // deleted in the app while running
    channel_idx = createCmdChannel();
  }
  if (channel_idx < 0) {
    return;
  }

  // same frame layout as MyMesh::onChannelMessageRecv()
  uint8_t frame[MAX_FRAME_SIZE];
  int i = 0;
  if (app_target_ver >= 3) {
    frame[i++] = CC_RESP_CODE_CHANNEL_MSG_RECV_V3;
    frame[i++] = 0;   // SNR: not received over the radio
    frame[i++] = 0;   // reserved1
    frame[i++] = 0;   // reserved2
  } else {
    frame[i++] = CC_RESP_CODE_CHANNEL_MSG_RECV;
  }
  frame[i++] = (uint8_t)channel_idx;
  frame[i++] = 0;      // path_len: made here, no hops (MeshCore's 0xFF for direct packets reads as "63 hops")
  frame[i++] = TXT_TYPE_PLAIN;
  uint32_t timestamp = getRTCClock()->getCurrentTime();
  memcpy(&frame[i], &timestamp, 4);
  i += 4;

  char* message = (char*)&frame[i];   // "<sender>: <text>", like any channel message
  int text_len = strlen(text);
  if (text_len > (int)(MAX_TEXT_LEN - CC_SENDER_PREFIX_LEN)) {
    text_len = MAX_TEXT_LEN - CC_SENDER_PREFIX_LEN;
  }
  memcpy(message, CC_SENDER_PREFIX, CC_SENDER_PREFIX_LEN);
  memcpy(message + CC_SENDER_PREFIX_LEN, text, text_len);
  int message_len = CC_SENDER_PREFIX_LEN + text_len;
  i += message_len;

  addToOfflineQueue(frame, i);

  if (_serial && _serial->isConnected()) {
    uint8_t tickle[1];
    tickle[0] = CC_PUSH_CODE_MSG_WAITING;   // tells the app to fetch the message
    _serial->writeFrame(tickle, 1);
  }

  if (_listener) {
    if (notify_ui) {   // alerts also go to the display (and buzzer), answers do not
      // The display font has no degree sign and would show a block for it: spell it out.
      char preview[MAX_TEXT_LEN + 1];
      int preview_len = 0;
      for (int k = 0; k < message_len && preview_len < MAX_TEXT_LEN; k++) {
        bool degree_sign = (uint8_t)message[k] == 0xC2 && k + 1 < message_len && (uint8_t)message[k + 1] == 0xB0;
        if (degree_sign && preview_len + 3 <= MAX_TEXT_LEN) {
          memcpy(&preview[preview_len], "deg", 3);
          preview_len += 3;
          k++;   // the second byte of the sign
        } else {
          preview[preview_len++] = message[k];
        }
      }
      preview[preview_len] = 0;

      ChannelDetails details;
      getChannel(channel_idx, details);

      mesh::Packet local_packet;   // the display only reads the route type from it
      local_packet.header = ROUTE_TYPE_DIRECT;
      _listener->onChannelMessageRecv(&local_packet, details, preview);
    }
    _listener->onQueueSizeChanged(offline_queue_len);
  }
}

#endif   // WITH_CMD_CHANNEL
