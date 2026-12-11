#include "BluetoothSleepSetup.h"

#if defined(ESP32) && defined(WITH_BT_SLEEP)

#include <Arduino.h>
#include <Preferences.h>
#include <esp_bt.h>

#include "BluetoothSleep.h"

#define BT_SLEEP_NAMESPACE "bt_sleep"
#define BT_SLEEP_KEY "sleep"

// The controller is brought up here the way Arduino's btStart() does it, with two fields of
// its settings changed. btStart(), which MeshCore's and the detector's Bluetooth code go
// through, leaves a controller that runs already as it is.
class ChipController : public btsleep::Controller {
public:
  bool startWithSleep() override {
#if defined(CONFIG_IDF_TARGET_ESP32S3) || defined(CONFIG_IDF_TARGET_ESP32C3)
    if (esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) {
      return false;   // somebody was first
    }
    esp_bt_controller_config_t config = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    config.sleep_mode = ESP_BT_SLEEP_MODE_1;
    config.sleep_clock = ESP_BT_SLEEP_CLOCK_MAIN_XTAL;   // no 32 kHz crystal on the board
    if (esp_bt_controller_init(&config) != ESP_OK) {
      return false;
    }
    if (esp_bt_controller_enable(ESP_BT_MODE_BLE) != ESP_OK) {
      esp_bt_controller_deinit();   // back to where btStart() begins from scratch
      return false;
    }
    return true;
#else
    return false;   // other chips: their controllers are set up in another way
#endif
  }

  bool allowSleep(bool allow) override {
    return (allow ? esp_bt_sleep_enable() : esp_bt_sleep_disable()) == ESP_OK;
  }
};

// One flag in the chip's settings memory (NVS), apart from MeshCore's files.
class StoredSleepSetting : public btsleep::Settings {
public:
  bool loadSleep(bool& wanted) override {
    Preferences settings;
    if (!settings.begin(BT_SLEEP_NAMESPACE, true)) {   // read only; fails while nothing was ever stored
      return false;
    }
    bool known = settings.isKey(BT_SLEEP_KEY);
    if (known) {
      wanted = settings.getUChar(BT_SLEEP_KEY, 1) != 0;
    }
    settings.end();
    return known;
  }

  bool saveSleep(bool wanted) override {
    Preferences settings;
    if (!settings.begin(BT_SLEEP_NAMESPACE, false)) {
      return false;
    }
    bool stored = settings.putUChar(BT_SLEEP_KEY, wanted ? 1 : 0) == 1;
    settings.end();
    return stored;
  }
};

static btsleep::SleepModule* sleep_module = NULL;

cmdch::Module* setupBluetoothSleep() {
  static ChipController controller;
  static StoredSleepSetting settings;
  static btsleep::SleepModule module(controller, settings);
  module.begin();
  sleep_module = &module;
  return sleep_module;
}

void bluetoothStackStarts() {
  if (sleep_module != NULL) {
    sleep_module->stackStarts();
  }
}

void bluetoothScanning(bool on) {
  if (sleep_module != NULL) {
    sleep_module->scanning(on);
  }
}

#else

cmdch::Module* setupBluetoothSleep() {
  return NULL;
}

void bluetoothStackStarts() {
}

void bluetoothScanning(bool) {
}

#endif   // ESP32 && WITH_BT_SLEEP
