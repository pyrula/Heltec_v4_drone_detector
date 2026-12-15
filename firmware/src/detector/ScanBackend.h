#pragma once

#include <stddef.h>
#include <stdint.h>

#include "../guard/GuardFrames.h"
#include "../guard/GuardNetworks.h"
#include "../guard/GuardTools.h"
#include "../guard/GuardWatch.h"

// Interfaces between the detector logic and the hardware, so the logic can be tested on a PC.

namespace det {

const int WIFI_CHANNEL_COUNT = 13;   // 2.4 GHz channels 1..13

struct ScanCounters {
  uint32_t wifi_frames = 0;    // WiFi management frames received
  uint32_t wifi_beacons = 0;   // ... of which beacons
  uint32_t ble_adverts = 0;    // Bluetooth advertisements received
  uint32_t wifi_per_channel[WIFI_CHANNEL_COUNT] = { 0 };   // frames by channel, index 0 = channel 1
  bool wifi_5ghz = false;      // this radio listens in the 5 GHz band as well
  uint32_t wifi_frames_5ghz = 0;   // ... and this many of the WiFi frames came from there
  uint32_t dropped_frames = 0; // interesting frames lost: queue full or frame too long
  uint32_t channel_holds = 0;  // times the radio stayed on a channel after a disconnect frame (ChannelHold.h)
  uint16_t queue_capacity = 0; // frames the radio side can hold for the main loop; 0 = not reported
  uint16_t queue_peak = 0;     // the most it has held at once
};

enum Transport : uint8_t {
  TRANSPORT_WIFI = 0,
  TRANSPORT_BLE = 1,
};

// Longest frame handed to the detector. A WiFi beacon with a full Remote ID pack
// (9 messages) and a long network name stays below this.
const size_t MAX_FRAME_LEN = 400;

// One received frame that the radio side considered worth a closer look.
struct Frame {
  uint8_t transport;       // Transport
  int8_t rssi;             // dBm
  uint8_t channel;         // WiFi channel, 0 for Bluetooth
  uint8_t address[6];      // transmitter address
  uint16_t len;
  uint8_t data[MAX_FRAME_LEN];   // WiFi: 802.11 management frame without checksum. Bluetooth: advertisement payload.
};

// The radio side: listens only, never transmits.
class ScanBackend {
public:
  virtual ~ScanBackend() { }

  // Start/stop return quickly. When a start fails, the matching error text says why.
  virtual bool startWifi() = 0;
  virtual void stopWifi() = 0;
  virtual bool startBle() = 0;
  virtual void stopBle() = 0;

  // "" when there is no problem. Bluetooth starts asynchronously, so its error can
  // appear after startBle() returned true.
  virtual const char* wifiError() const = 0;
  virtual const char* bleError() const = 0;

  virtual void loop(uint32_t now_millis) = 0;   // called on every pass of the main loop
  virtual void readCounters(ScanCounters& dest) const = 0;

  // Hands over the next frame that looked like it carries something to detect.
  // The radio side only pre-selects; decoding happens in the main loop.
  virtual bool pollFrame(Frame& dest) = 0;

  // Whether frames are collected for pollFrame() at all. Off while nobody fetches them
  // (the radio may be listening for the WiFi guard only); switching it on starts with
  // an empty queue, so nothing old is handed out.
  virtual void setFrameQueue(bool on) { (void)on; }

  // The WiFi guard's part: counting the frames that disconnect devices. False from
  // takeDisconnects() means this radio side does not count them.
  virtual void setGuardListening(bool on) { (void)on; }
  virtual bool takeDisconnects(guard::DisconnectReport& dest) {
    (void)dest;
    return false;
  }
  // ... and noticing networks that were not there before. False from takeNetworks()
  // means this radio side does not keep track of them. newNetworkCrowd(): see
  // guard::NetworkCollector.
  virtual bool takeNetworks(guard::NetworkReport& dest, uint32_t now_millis) {
    (void)dest;
    (void)now_millis;
    return false;
  }
  virtual void newNetworkCrowd(bool was_a_flood) { (void)was_a_flood; }
  // ... and watching networks: the list to compare every announcement with, a scan of
  // what is on the air, and what was noticed. False: this radio side does not do it.
  virtual void setWatchList(const guard::WatchList& list) { (void)list; }
  virtual bool startNetworkScan() { return false; }
  // The listening time of a scan is over. True: finishNetworkScan() hands over the whole
  // list now. False: a part of it is still on its way from a radio on another board; ask
  // again in a moment.
  virtual bool closeNetworkScan() { return true; }
  virtual void finishNetworkScan(guard::ScanList& dest) { dest.count = 0; }
  virtual bool takeWatch(guard::WatchReport& dest) {
    (void)dest;
    return false;
  }
  // ... and the traces of known attack tools. False: this radio side does not look for them.
  virtual bool takeTools(guard::ToolReport& dest, uint32_t now_millis) {
    (void)dest;
    (void)now_millis;
    return false;
  }
  // True once after this radio side began to listen where it did not listen before (a
  // second radio took a band over, or gave it back): the networks that show up there in
  // the next moments are the surroundings, not something new.
  virtual bool surroundingsChanged() { return false; }

  // For a radio with two WiFi bands: another radio listens in the 2.4 GHz band from now on
  // (or no longer does), so this one spends its time in the 5 GHz band (or in both again).
  virtual void leave24GhzToAnother(bool on) { (void)on; }

  // The name and the channel of a network this radio side heard announce itself (or was told
  // about), for alerts about disconnect frames, which carry only its address. False: unknown.
  virtual bool findNetworkName(const uint8_t* address, guard::NetworkName& dest) {
    (void)address;
    (void)dest;
    return false;
  }
};

const uint16_t DEFAULT_UPDATE_SECS = 60;
const int MIN_UPDATE_SECS = 10;
const int MAX_UPDATE_SECS = 3600;

struct Settings {
  bool autostart = false;      // start detection by itself after a reboot
  bool wifi_enabled = true;
  bool ble_enabled = true;
  uint16_t update_secs = DEFAULT_UPDATE_SECS;   // repeat alert for a drone that stays; 0 = off
  bool possible_enabled = true;   // report WiFi networks that look like a drone's
};

const size_t SETTINGS_BLOB_SIZE = 8;

// Fixed-size, versioned record. Unknown or damaged data decodes to false and the
// defaults stay in 'dest'.
void encodeSettings(const Settings& src, uint8_t dest[SETTINGS_BLOB_SIZE]);
bool decodeSettings(const uint8_t* src, size_t len, Settings& dest);

// Networks the user does not want to hear about: a neighbour's camera of a drone maker,
// say. They are told apart by the address of the transmitter; the name is kept only to
// show the list.
const int IGNORE_CAPACITY = 8;
const size_t IGNORED_NAME_SIZE = 33;   // a network name of up to 32 characters

struct IgnoredNetwork {
  uint8_t address[6];
  char name[IGNORED_NAME_SIZE];   // "" for a network that hides its name
};

struct IgnoreList {
  uint8_t count = 0;
  IgnoredNetwork entries[IGNORE_CAPACITY];
};

const size_t IGNORE_BLOB_SIZE = 4 + IGNORE_CAPACITY * (6 + IGNORED_NAME_SIZE);

// Fixed-size, versioned record, like the settings. Damaged data decodes to false and
// leaves 'dest' untouched.
void encodeIgnoreList(const IgnoreList& src, uint8_t dest[IGNORE_BLOB_SIZE]);
bool decodeIgnoreList(const uint8_t* src, size_t len, IgnoreList& dest);

class SettingsStore {
public:
  virtual ~SettingsStore() { }
  virtual bool load(Settings& dest) = 0;   // false: nothing stored, 'dest' untouched
  virtual bool save(const Settings& src) = 0;
  virtual bool loadIgnoreList(IgnoreList& dest) = 0;   // false: nothing stored, 'dest' untouched
  virtual bool saveIgnoreList(const IgnoreList& src) = 0;

  // The detection log, as produced by Tracker::exportLog(). loadLog() returns the number
  // of bytes read, 0 when nothing is stored.
  virtual size_t loadLog(uint8_t* dest, size_t max_len) = 0;
  virtual bool saveLog(const uint8_t* src, size_t len) = 0;

  // True when a stored file was found damaged and was ignored: the user should know
  // that settings or the log are not what was saved.
  virtual bool damagedDataFound() const { return false; }

  // What is stored may have been changed by another board: read it anew on the next use.
  virtual void reopen() { }
};

}  // namespace det
