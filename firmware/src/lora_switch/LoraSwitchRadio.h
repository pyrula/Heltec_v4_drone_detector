#pragma once

// MeshCore's radio wrapper for the SX1262, with a switch: 'lora off' puts the radio and its
// front end to sleep, 'lora on' wakes them. Firmware only (it builds on MeshCore's classes).
//
// MeshCore keeps calling its radio object while the radio sleeps: to look for packets, to
// measure the noise, to send its own advertisements. Any command to the SX1262 would wake it.
// So while the radio is off this class answers those calls itself: nothing was received, the
// channel is free, a packet to send is dropped and counted.
//
// The variant's target.h (patched, see firmware/meshcore/hooks.patch) makes this class the
// type of MeshCore's 'radio_driver'.

#include <helpers/radiolib/CustomSX1262Wrapper.h>

class LoraSwitchRadio : public CustomSX1262Wrapper {
public:
  LoraSwitchRadio(CustomSX1262& radio, mesh::MainBoard& board)
      : CustomSX1262Wrapper(radio, board), _want_off(false), _asleep(false), _want_since(0),
        _slept_at(0), _dropped(0) { }

  // Off: goes to sleep at once, or as soon as a packet on its way out has left.
  void switchOff();
  void switchOn();
  // Called on every pass of the main loop.
  void service(uint32_t now_millis);

  bool isOff() const { return _want_off; }
  uint32_t packetsDropped() const { return _dropped; }

  // mesh::Radio and MeshCore's wrapper: left alone while the radio sleeps
  int recvRaw(uint8_t* bytes, int sz) override;
  bool startSendRaw(const uint8_t* bytes, int len) override;
  bool isReceiving() override;
  bool isInRecvMode() const override;
  void loop() override;
  void resetAGC() override;
  void setParams(float freq, float bw, uint8_t sf, uint8_t cr) override;
  bool setRxBoostedGainMode(bool en) override;
  void setTxPower(int8_t dbm);   // not virtual in MeshCore: this one is found first through 'radio_driver'
  bool isReceivingPacket() override;
  float getCurrentRSSI() override;
  float getLastRSSI() const override;
  float getLastSNR() const override;

private:
  void fallAsleep(uint32_t now_millis);
  void sleepRadio();
  void wakeForCommand();
  bool radioIsAwake() const;

  bool _want_off;        // what the user asked for
  bool _asleep;          // the radio really sleeps (it may still have to finish sending)
  uint32_t _want_since;
  uint32_t _slept_at;    // when it was last put to sleep
  uint32_t _dropped;
};
