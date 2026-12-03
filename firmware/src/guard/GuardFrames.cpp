#include "GuardFrames.h"

#include <string.h>

namespace guard {

static const size_t MANAGEMENT_HEADER_SIZE = 24;   // frame control, duration, three addresses, sequence
static const size_t OFFSET_RECEIVER = 4;
static const size_t OFFSET_NETWORK = 16;           // the third address: the network's access point
static const uint8_t FRAME_TYPE_MASK = 0x0C;       // 0 = management
static const uint8_t SUBTYPE_DISASSOCIATION = 10;
static const uint8_t SUBTYPE_DEAUTHENTICATION = 12;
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
  // The reason follows the header, unless the frame is cut short or encrypted (networks
  // that protect these frames send them that way; an attacker's copies are in the clear).
  bool readable = len >= MANAGEMENT_HEADER_SIZE + 2 && (frame[1] & FLAG_PROTECTED) == 0;
  dest.reason = readable ? (uint16_t)(frame[MANAGEMENT_HEADER_SIZE] | (frame[MANAGEMENT_HEADER_SIZE + 1] << 8)) : 0;
  return true;
}

DisconnectCollector::DisconnectCollector() {
  memset(&_counted, 0, sizeof(_counted));
  _counted.other_strongest_rssi = NO_SIGNAL;
}

static void countUp(uint16_t& counter) {
  if (counter < 0xFFFF) {
    counter++;
  }
}

void DisconnectCollector::add(const Disconnect& frame, int8_t rssi, uint8_t channel) {
  DisconnectBucket* bucket = NULL;
  for (int i = 0; i < _counted.count; i++) {
    if (memcmp(_counted.buckets[i].network, frame.network, 6) == 0) {
      bucket = &_counted.buckets[i];
      break;
    }
  }
  if (bucket == NULL) {
    if (_counted.count >= DISCONNECT_BUCKETS) {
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
  countUp(bucket->frames);
  if (frame.to_everyone) {
    countUp(bucket->to_everyone);
  }
  if (frame.kind == DISCONNECT_DEAUTH) {
    countUp(bucket->deauth);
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
