#pragma once

#include "ScanBackend.h"

// One radio, several users. The drone detector and the WiFi guard each switch "their"
// listening on and off as if they had the radio to themselves; the radio itself runs
// while at least one of them wants it and stops when the last one lets go.
//
// Each user gets a RadioUser, which looks like the radio (det::ScanBackend) to it.
//
// No hardware dependencies. Everything here runs in the main loop.

namespace det {

class RadioShare {
public:
  explicit RadioShare(ScanBackend& radio)
      : _radio(radio), _wifi_users(0), _ble_users(0), _frame_users(0), _queue_on(false) { }

private:
  friend class RadioUser;

  ScanBackend& _radio;
  uint8_t _wifi_users;    // one bit per user that has WiFi listening on
  uint8_t _ble_users;
  uint8_t _frame_users;   // users that fetch frames and are listening
  bool _queue_on;
};

class RadioUser : public ScanBackend {
public:
  // 'user_bit': a different single bit for every user of one radio (1, 2, 4 ...).
  // 'fetches_frames': this user calls pollFrame(). Frames are collected only while such
  // a user is listening, so that one switched on later never gets old frames.
  RadioUser(RadioShare& share, uint8_t user_bit, bool fetches_frames)
      : _share(share), _bit(user_bit), _fetches_frames(fetches_frames) { }

  bool startWifi() override {
    if (_share._wifi_users == 0 && !_share._radio.startWifi()) {
      return false;
    }
    _share._wifi_users |= _bit;
    updateFrameQueue();
    return true;
  }

  void stopWifi() override {
    if ((_share._wifi_users & _bit) == 0) {
      return;
    }
    _share._wifi_users &= (uint8_t)~_bit;
    updateFrameQueue();
    if (_share._wifi_users == 0) {
      _share._radio.stopWifi();
    }
  }

  bool startBle() override {
    if (_share._ble_users == 0 && !_share._radio.startBle()) {
      return false;
    }
    _share._ble_users |= _bit;
    updateFrameQueue();
    return true;
  }

  void stopBle() override {
    if ((_share._ble_users & _bit) == 0) {
      return;
    }
    _share._ble_users &= (uint8_t)~_bit;
    updateFrameQueue();
    if (_share._ble_users == 0) {
      _share._radio.stopBle();
    }
  }

  const char* wifiError() const override { return _share._radio.wifiError(); }
  const char* bleError() const override { return _share._radio.bleError(); }
  void loop(uint32_t now_millis) override { _share._radio.loop(now_millis); }
  void readCounters(ScanCounters& dest) const override { _share._radio.readCounters(dest); }
  bool pollFrame(Frame& dest) override { return _share._radio.pollFrame(dest); }
  void setFrameQueue(bool on) override { (void)on; }   // decided here, from who is listening
  void setGuardListening(bool on) override { _share._radio.setGuardListening(on); }
  bool takeDisconnects(guard::DisconnectReport& dest) override { return _share._radio.takeDisconnects(dest); }
  bool findNetworkName(const uint8_t* address, guard::NetworkName& dest) override {
    return _share._radio.findNetworkName(address, dest);
  }
  bool takeNetworks(guard::NetworkReport& dest, uint32_t now_millis) override {
    return _share._radio.takeNetworks(dest, now_millis);
  }
  void newNetworkCrowd(bool was_a_flood) override { _share._radio.newNetworkCrowd(was_a_flood); }
  bool takeTools(guard::ToolReport& dest, uint32_t now_millis) override {
    return _share._radio.takeTools(dest, now_millis);
  }
  void setWatchList(const guard::WatchList& list) override { _share._radio.setWatchList(list); }
  bool startNetworkScan() override { return _share._radio.startNetworkScan(); }
  bool closeNetworkScan() override { return _share._radio.closeNetworkScan(); }
  void finishNetworkScan(guard::ScanList& dest) override { _share._radio.finishNetworkScan(dest); }
  bool takeWatch(guard::WatchReport& dest) override { return _share._radio.takeWatch(dest); }
  bool surroundingsChanged() override { return _share._radio.surroundingsChanged(); }

private:
  void updateFrameQueue() {
    if (_fetches_frames && ((_share._wifi_users | _share._ble_users) & _bit) != 0) {
      _share._frame_users |= _bit;
    } else {
      _share._frame_users &= (uint8_t)~_bit;
    }
    bool wanted = _share._frame_users != 0;
    if (wanted != _share._queue_on) {
      _share._queue_on = wanted;
      _share._radio.setFrameQueue(wanted);
    }
  }

  RadioShare& _share;
  uint8_t _bit;
  bool _fetches_frames;
};

}  // namespace det
