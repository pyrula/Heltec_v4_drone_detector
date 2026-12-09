#ifdef WITH_LORA_SWITCH

#include "LoraSwitchRadio.h"

#include <Arduino.h>
#include <target.h>   // board: the front end (amplifiers) of the Heltec V4 is switched through it

// A packet being sent is given this long to leave before the radio is put to sleep anyway.
#define SLEEP_WAIT_MILLIS 5000
// Should anything wake the sleeping radio behind this class's back, it is noticed and put
// to sleep again within this time. Looking costs nothing: one read of the radio's BUSY pin.
#define KEEP_ASLEEP_MILLIS 5000

// The SX1262 holds its BUSY pin high while it sleeps. RadioLib waits for that pin before every
// command, up to a second, and then gives up: a sleeping radio must not be sent anything, and
// what has to be told to it (new settings from the app) needs it woken first.
bool LoraSwitchRadio::radioIsAwake() const {
#ifdef P_LORA_BUSY
  return digitalRead(P_LORA_BUSY) == LOW;
#else
  return false;   // cannot tell: taken as asleep, and left alone
#endif
}

void LoraSwitchRadio::wakeForCommand() {
  _radio->standby();   // RadioLib wakes the chip with its select line, then sets standby
}

// For a radio that is awake (in standby).
void LoraSwitchRadio::sleepRadio() {
  ((CustomSX1262*)_radio)->sleep(true);   // keeps its settings: frequency, spreading factor, power
#ifdef HELTEC_LORA_V4
  board.loRaFEMControl.setSleepModeEnable();
  if (board.loRaFEMControl.getFEMType() == KCT8103L_PA) {
    digitalWrite(P_LORA_KCT8103L_PA_CTX, LOW);   // no level on a pin of the unpowered part
  }
  digitalWrite(P_LORA_PA_POWER, LOW);     // the supply of the front end
#endif
}

void LoraSwitchRadio::fallAsleep(uint32_t now_millis) {
  idle();          // out of receiving; whatever was being received is given up
  sleepRadio();
  _asleep = true;
  _slept_at = now_millis;
}

void LoraSwitchRadio::switchOff() {
  if (_want_off) {
    return;
  }
  _want_off = true;
  _want_since = millis();
  if (CustomSX1262Wrapper::isInRecvMode()) {
    fallAsleep(_want_since);
  }   // else: a packet is on its way out; service() goes on from here
}

void LoraSwitchRadio::switchOn() {
  if (!_want_off) {
    return;
  }
  _want_off = false;
  if (!_asleep) {
    return;   // it never got as far as sleeping
  }
#ifdef HELTEC_LORA_V4
  digitalWrite(P_LORA_PA_POWER, HIGH);
  delay(1);   // the front end's start-up time, as in MeshCore's own start
  board.loRaFEMControl.setRxModeEnable();
#endif
  _asleep = false;
  idle();     // wakes the SX1262 into standby; MeshCore's next look for packets starts receiving
}

void LoraSwitchRadio::service(uint32_t now_millis) {
  if (_want_off && !_asleep) {
    if (CustomSX1262Wrapper::isInRecvMode() || now_millis - _want_since >= SLEEP_WAIT_MILLIS) {
      fallAsleep(now_millis);
    }
  } else if (_asleep && now_millis - _slept_at >= KEEP_ASLEEP_MILLIS) {
    if (radioIsAwake()) {
      sleepRadio();
    }
    _slept_at = now_millis;
  }
}

int LoraSwitchRadio::recvRaw(uint8_t* bytes, int sz) {
  return _asleep ? 0 : CustomSX1262Wrapper::recvRaw(bytes, sz);
}

bool LoraSwitchRadio::startSendRaw(const uint8_t* bytes, int len) {
  if (_want_off) {   // also while it waits to fall asleep: nothing new goes out
    _dropped++;
    return false;
  }
  return CustomSX1262Wrapper::startSendRaw(bytes, len);
}

bool LoraSwitchRadio::isReceiving() {
  return _asleep ? false : CustomSX1262Wrapper::isReceiving();
}

bool LoraSwitchRadio::isInRecvMode() const {
  // MeshCore takes a radio that stays out of receiving for a radio that is stuck.
  return _asleep ? true : CustomSX1262Wrapper::isInRecvMode();
}

void LoraSwitchRadio::loop() {
  if (!_asleep) {
    CustomSX1262Wrapper::loop();
  }
}

void LoraSwitchRadio::resetAGC() {
  if (!_asleep) {
    CustomSX1262Wrapper::resetAGC();
  }
}

// New settings from the app reach a sleeping radio too: it is woken for them, takes them,
// and sleeps on. They hold when it is switched on again.
void LoraSwitchRadio::setParams(float freq, float bw, uint8_t sf, uint8_t cr) {
  if (_asleep) {
    wakeForCommand();
  }
  CustomSX1262Wrapper::setParams(freq, bw, sf, cr);
  if (_asleep) {
    sleepRadio();
  }
}

bool LoraSwitchRadio::setRxBoostedGainMode(bool en) {
  if (_asleep) {
    wakeForCommand();
  }
  bool done = CustomSX1262Wrapper::setRxBoostedGainMode(en);
  if (_asleep) {
    sleepRadio();
  }
  return done;
}

void LoraSwitchRadio::setTxPower(int8_t dbm) {
  if (_asleep) {
    wakeForCommand();
  }
  CustomSX1262Wrapper::setTxPower(dbm);
  if (_asleep) {
    sleepRadio();
  }
}

bool LoraSwitchRadio::isReceivingPacket() {
  return _asleep ? false : CustomSX1262Wrapper::isReceivingPacket();
}

float LoraSwitchRadio::getCurrentRSSI() {
  return _asleep ? -120.0f : CustomSX1262Wrapper::getCurrentRSSI();
}

float LoraSwitchRadio::getLastRSSI() const {
  return _asleep ? 0.0f : CustomSX1262Wrapper::getLastRSSI();
}

float LoraSwitchRadio::getLastSNR() const {
  return _asleep ? 0.0f : CustomSX1262Wrapper::getLastSNR();
}

#endif   // WITH_LORA_SWITCH
