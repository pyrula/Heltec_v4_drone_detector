#ifdef WITH_LORA_SWITCH

#include "LoraSetup.h"

#include <Preferences.h>
#include <target.h>   // radio_driver: MeshCore's radio object, a LoraSwitchRadio in this firmware

#include "LoraSwitch.h"

#define LORA_NAMESPACE "lora_sw"
#define LORA_AUTOSTART_KEY "autostart"

class MeshCoreRadio : public lora::Radio {
public:
  void switchOff() override { radio_driver.switchOff(); }
  void switchOn() override { radio_driver.switchOn(); }
  void service(uint32_t now_millis) override { radio_driver.service(now_millis); }
  uint32_t packetsDropped() const override { return radio_driver.packetsDropped(); }
};

// One flag in the chip's settings memory (NVS), apart from MeshCore's files.
class StoredSettings : public lora::Settings {
public:
  bool loadAutostart(bool& on_after_restart) override {
    Preferences settings;
    if (!settings.begin(LORA_NAMESPACE, true)) {   // read only; fails while nothing was ever stored
      return false;
    }
    bool known = settings.isKey(LORA_AUTOSTART_KEY);
    if (known) {
      on_after_restart = settings.getUChar(LORA_AUTOSTART_KEY, 1) != 0;
    }
    settings.end();
    return known;
  }

  bool saveAutostart(bool on_after_restart) override {
    Preferences settings;
    if (!settings.begin(LORA_NAMESPACE, false)) {
      return false;
    }
    bool stored = settings.putUChar(LORA_AUTOSTART_KEY, on_after_restart ? 1 : 0) == 1;
    settings.end();
    return stored;
  }
};

static lora::LoraModule* lora_module = NULL;

cmdch::Module* setupLoraModule() {
  static MeshCoreRadio radio;
  static StoredSettings settings;
  static lora::LoraModule module(radio, settings);
  module.begin();
  lora_module = &module;
  return lora_module;
}

bool loraRefuses(uint8_t command, size_t frame_len, bool to_command_channel) {
  return lora_module != NULL && lora_module->refuse(command, frame_len, to_command_channel);
}

#else

#include "LoraSetup.h"

cmdch::Module* setupLoraModule() {
  return NULL;
}

bool loraRefuses(uint8_t, size_t, bool) {
  return false;
}

#endif   // WITH_LORA_SWITCH
