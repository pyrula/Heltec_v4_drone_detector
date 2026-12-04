#pragma once

#include <stddef.h>
#include <stdint.h>

// What the WiFi guard takes from the radio: the frames that tell a device "you are
// disconnected" (deauthentication, disassociation), counted per network.
//
// An attacker sends them in bulk with a faked sender, to throw devices off their
// network: as a nuisance, or to catch the login that follows when they reconnect.
//
// The counting is done where the frames arrive (the radio task), so that a flood of
// thousands of frames costs a few counters and never fills the queue that carries
// drone frames to the main loop.
//
// No hardware dependencies.

namespace guard {

enum DisconnectKind : uint8_t {
  DISCONNECT_DEAUTH = 0,
  DISCONNECT_DISASSOC = 1,
};

struct Disconnect {
  uint8_t kind;          // DisconnectKind
  bool to_everyone;      // addressed to all devices of the network at once
  bool from_network;     // sent in the name of the access point (else: in the name of a device)
  bool marked_repeat;    // the sender marked it as a repetition of a frame that got no answer
  uint8_t network[6];    // the network (its access point's address) the frame is about
  uint8_t sender[6];
  uint16_t sequence;     // the sender's running number of the frame (with its fragment number)
  uint16_t reason;       // reason code; 0 when the frame carries none that can be read
};

// Reads a deauthentication or disassociation frame (802.11 management frame from its
// frame control field on, without the checksum). False for any other frame.
bool readDisconnect(const uint8_t* frame, size_t len, Disconnect& dest);

const int DISCONNECT_BUCKETS = 16;

struct DisconnectBucket {
  uint8_t network[6];
  uint8_t channel;        // where it was heard loudest: frames are also heard, weaker, on the channels next to their own
  int8_t strongest_rssi;  // dBm
  uint16_t frames;        // without repetitions (see DisconnectCollector); stops at 65535
  uint16_t to_everyone;   // of those: addressed to all devices
  uint16_t deauth;        // of those: deauthentications (the rest are disassociations)
  uint16_t from_network;  // of those: sent in the name of the access point
  uint16_t repeats;       // repetitions, not included in 'frames'
  uint16_t reason;        // the reason code given; 0 = none readable
  bool reasons_differ;    // more than one reason code was given
  uint16_t sequence;      // the running number of the first frame counted
  bool sequences_differ;  // the others did not all carry that number (attack tools often send one number in all)
};

// What was heard since the main loop last asked.
struct DisconnectReport {
  uint8_t count;                           // buckets in use
  DisconnectBucket buckets[DISCONNECT_BUCKETS];
  uint32_t other_frames;                   // frames about further networks, when more were hit than the table holds
  int8_t other_strongest_rssi;
};

// Counts between two visits of the main loop. add() runs in the radio task and take()
// in the main loop: the owner must not let them run at the same time.
//
// Repetitions. A sender that gets no acknowledgement sends the same frame again, several
// times within milliseconds; a router telling one sleeping phone to disconnect then looks
// like a burst of frames. Such a repetition is counted apart. It is recognised the way a
// receiving device recognises it: marked as a repetition AND carrying the same running
// number as the previous frame of that sender. Every frame a device would act on is
// therefore still counted, whatever an attacker writes into it: marking fresh frames as
// repetitions does not hide them (their numbers differ), and repeating one number makes
// the devices ignore the frames just as we do.
class DisconnectCollector {
public:
  DisconnectCollector();

  void add(const Disconnect& frame, int8_t rssi, uint8_t channel);
  void take(DisconnectReport& dest);   // hands over what was counted and starts afresh

private:
  bool isRepetition(const Disconnect& frame);

  DisconnectReport _counted;

  // the latest frame of each recent sender; kept across take()
  static const int RECENT_SENDERS = 16;
  struct RecentSender {
    bool used;
    uint8_t sender[6];
    uint16_t sequence;
    uint32_t last_used;
  };
  RecentSender _senders[RECENT_SENDERS];
  uint32_t _use_counter;
};

}  // namespace guard
