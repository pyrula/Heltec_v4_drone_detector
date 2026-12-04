#include "GuardFrames.h"

#include <string.h>

namespace guard {

static const size_t MANAGEMENT_HEADER_SIZE = 24;   // frame control, duration, three addresses, sequence
static const size_t OFFSET_RECEIVER = 4;
static const size_t OFFSET_SENDER = 10;
static const size_t OFFSET_NETWORK = 16;           // the third address: the network's access point
static const size_t OFFSET_SEQUENCE = 22;
static const uint8_t FRAME_TYPE_MASK = 0x0C;       // 0 = management
static const uint8_t SUBTYPE_DISASSOCIATION = 10;
static const uint8_t SUBTYPE_DEAUTHENTICATION = 12;
static const uint8_t FLAG_REPEAT = 0x08;           // second byte: "this is a retransmission"
static const uint8_t FLAG_PROTECTED = 0x40;        // second byte: the body is encrypted

static const uint8_t EVERYONE[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static const int8_t NO_SIGNAL = -128;

bool readDisconnect(const uint8_t* frame, size_t len, Disconnect& dest) {
  if (len < MANAGEMENT_HEADER_SIZE || (frame[0] & FRAME_TYPE_MASK) != 0) {
    return false;
  }
  uint8_t subtype = (uint8_t)(frame[0] >> 4);
  if (subtype == SUBTYPE_DEAUTHENTICATION) {
    dest.kind = DISCONNECT_DEAUTH;
  } else if (subtype == SUBTYPE_DISASSOCIATION) {
    dest.kind = DISCONNECT_DISASSOC;
  } else {
    return false;
  }
  dest.to_everyone = memcmp(&frame[OFFSET_RECEIVER], EVERYONE, 6) == 0;
  memcpy(dest.network, &frame[OFFSET_NETWORK], 6);
  memcpy(dest.sender, &frame[OFFSET_SENDER], 6);
  dest.from_network = memcmp(dest.sender, dest.network, 6) == 0;
  dest.marked_repeat = (frame[1] & FLAG_REPEAT) != 0;
  dest.sequence = (uint16_t)(frame[OFFSET_SEQUENCE] | (frame[OFFSET_SEQUENCE + 1] << 8));
  // The reason follows the header, unless the frame is cut short or encrypted (networks
  // that protect these frames send them that way; an attacker's copies are in the clear).
  bool readable = len >= MANAGEMENT_HEADER_SIZE + 2 && (frame[1] & FLAG_PROTECTED) == 0;
  dest.reason = readable ? (uint16_t)(frame[MANAGEMENT_HEADER_SIZE] | (frame[MANAGEMENT_HEADER_SIZE + 1] << 8)) : 0;
  return true;
}

DisconnectCollector::DisconnectCollector() : _use_counter(0) {
  memset(&_counted, 0, sizeof(_counted));
  _counted.other_strongest_rssi = NO_SIGNAL;
  memset(_senders, 0, sizeof(_senders));
}

// Is this the frame we saw last from this sender, sent again? Remembers the frame either way.
bool DisconnectCollector::isRepetition(const Disconnect& frame) {
  RecentSender* entry = NULL;
  RecentSender* oldest = &_senders[0];
  for (int i = 0; i < RECENT_SENDERS; i++) {
    RecentSender& candidate = _senders[i];
    if (candidate.used && memcmp(candidate.sender, frame.sender, 6) == 0) {
      entry = &candidate;
      break;
    }
    // where a new sender goes: a free place, else the one not heard from the longest
    if (oldest->used && (!candidate.used || candidate.last_used < oldest->last_used)) {
      oldest = &candidate;
    }
  }
  bool repetition = false;
  if (entry != NULL) {
    repetition = frame.marked_repeat && entry->sequence == frame.sequence;
  } else {
    entry = oldest;
    entry->used = true;
    memcpy(entry->sender, frame.sender, 6);
  }
  entry->sequence = frame.sequence;
  entry->last_used = ++_use_counter;
  return repetition;
}

static void countUp(uint16_t& counter) {
  if (counter < 0xFFFF) {
    counter++;
  }
}

void DisconnectCollector::add(const Disconnect& frame, int8_t rssi, uint8_t channel) {
  bool repetition = isRepetition(frame);
  DisconnectBucket* bucket = NULL;
  for (int i = 0; i < _counted.count; i++) {
    if (memcmp(_counted.buckets[i].network, frame.network, 6) == 0) {
      bucket = &_counted.buckets[i];
      break;
    }
  }
  if (bucket == NULL) {
    if (_counted.count >= DISCONNECT_BUCKETS) {
      if (repetition) {
        return;
      }
      _counted.other_frames++;
      if (rssi > _counted.other_strongest_rssi) {
        _counted.other_strongest_rssi = rssi;
      }
      return;
    }
    bucket = &_counted.buckets[_counted.count++];
    memset(bucket, 0, sizeof(*bucket));
    memcpy(bucket->network, frame.network, 6);
    bucket->strongest_rssi = rssi;
  }
  if (rssi >= bucket->strongest_rssi) {
    bucket->strongest_rssi = rssi;
    bucket->channel = channel;
  }
  if (repetition) {
    countUp(bucket->repeats);
    return;
  }
  if (bucket->frames == 0) {
    bucket->sequence = frame.sequence;
  } else if (bucket->sequence != frame.sequence) {
    bucket->sequences_differ = true;
  }
  countUp(bucket->frames);
  if (frame.to_everyone) {
    countUp(bucket->to_everyone);
  }
  if (frame.kind == DISCONNECT_DEAUTH) {
    countUp(bucket->deauth);
  }
  if (frame.from_network) {
    countUp(bucket->from_network);
  }
  if (frame.reason != 0) {
    if (bucket->reason == 0) {
      bucket->reason = frame.reason;
    } else if (bucket->reason != frame.reason) {
      bucket->reasons_differ = true;
    }
  }
}

void DisconnectCollector::take(DisconnectReport& dest) {
  // only the part in use is copied: this runs with the radio task held up
  dest.count = _counted.count;
  dest.other_frames = _counted.other_frames;
  dest.other_strongest_rssi = _counted.other_strongest_rssi;
  if (_counted.count > 0) {
    memcpy(dest.buckets, _counted.buckets, sizeof(DisconnectBucket) * _counted.count);
  }
  _counted.count = 0;
  _counted.other_frames = 0;
  _counted.other_strongest_rssi = NO_SIGNAL;
}

}  // namespace guard
