#ifdef WITH_DETECTOR_UNIT

#include "UnitSetup.h"

#if defined(ESP32) && defined(WITH_DETECTOR)

#include <Arduino.h>
#include <HardwareSerial.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <esp_random.h>
#include <new>
#include <string.h>

#include "../cmd_channel/ModuleVersion.h"
#include "../detector/DetectorSetup.h"
#include "../detector/SealedStore.h"
#include "../guard/GuardStore.h"
#include "LinkFiles.h"
#include "LinkNodes.h"
#include "LinkWiring.h"

// The wires to the unit (Heltec V4: three free pins next to each other on header J2).
#ifndef PIN_UNIT_TX
  #define PIN_UNIT_TX 47
#endif
#ifndef PIN_UNIT_RX
  #define PIN_UNIT_RX 48
#endif
#ifndef PIN_UNIT_EN
  #define PIN_UNIT_EN 33
#endif

#define UNIT_NAMESPACE "det_unit"
#define UNIT_EXPECTED_KEY "expected"

// The messages that wait for the unit's acknowledgement; the largest is a part of a file.
#define UNIT_QUEUE_SIZE 8192
// What the serial driver holds while the main loop is busy elsewhere.
#define UNIT_RX_BUFFER 4096
#define UNIT_TX_BUFFER 2048

// UART0 is the board's own console pins and UART1 is MeshCore's GPS: the third one.
static HardwareSerial unit_serial(2);

class UnitSerialPort : public unitlink::Port {
public:
  void write(const uint8_t* data, size_t len) override {
    // Never waits: a frame that does not fit into the driver's buffer is lost, and the link
    // deals with lost frames.
    if ((size_t)unit_serial.availableForWrite() >= len) {
      unit_serial.write(data, len);
    } else {
      _frames_dropped++;
    }
  }

  int read() override { return unit_serial.read(); }

  uint32_t framesDropped() const { return _frames_dropped; }

private:
  uint32_t _frames_dropped = 0;
};

// The unit's enable pin has its own pull-up, a reset button and the unit board's USB circuit
// on it. This board only ever pulls it low or lets go of it, never drives it high.
class UnitEnablePin : public unitlink::UnitPower {
public:
  void enable(bool on) override {
    if (on) {
      pinMode(PIN_UNIT_EN, INPUT);
    } else {
      digitalWrite(PIN_UNIT_EN, LOW);
      pinMode(PIN_UNIT_EN, OUTPUT);
    }
  }
};

// One flag in the chip's settings memory (NVS): has a unit ever worked with this board?
class StoredUnitMemory : public unitlink::UnitMemory {
public:
  bool unitExpected() override {
    Preferences settings;
    if (!settings.begin(UNIT_NAMESPACE, true)) {   // read only; fails while nothing was ever stored
      return false;
    }
    bool expected = settings.getUChar(UNIT_EXPECTED_KEY, 0) != 0;
    settings.end();
    return expected;
  }

  void rememberUnit(bool expected) override {
    Preferences settings;
    if (settings.begin(UNIT_NAMESPACE, false)) {
      settings.putUChar(UNIT_EXPECTED_KEY, expected ? 1 : 0);
      settings.end();
    }
  }
};

// External RAM when the board has it, like the modules' own tables.
static void* allocateForGood(size_t size) {
  void* memory = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return memory != NULL ? memory : malloc(size);
}

static const char* const HANDED_OVER[] = { "det", "guard" };   // in the order of the modules below
static unitlink::UnitSwitch* unit_switch = NULL;

cmdch::Module* setupUnitSwitch(cmdch::Module* detector, cmdch::Module* guard, cmdch::Sink& sink,
                               uint16_t max_message_len) {
  det::BlobFiles* files = moduleFiles();
  det::PositionSource* position = nodePosition();
  det::TimeSource* clock = nodeClock();
  if (detector == NULL || guard == NULL || files == NULL || position == NULL || clock == NULL) {
    return NULL;   // the unit has the same two modules: without both of them here there is nothing to hand over
  }

  // The stored files of the two modules, which the unit gets a copy of. Both boards know
  // them by their place in this list.
  static const size_t GUARD_RECORD_SIZE = det::SEALED_HEADER_SIZE + guard::GUARD_CONTENT_SIZE;
  static const unitlink::MirroredFile MIRRORED[] = {
    { det::SealedStore::SLOT_PATHS[0], det::STORE_RECORD_SIZE },
    { det::SealedStore::SLOT_PATHS[1], det::STORE_RECORD_SIZE },
    { guard::SealedGuardStore::SLOT_PATHS[0], GUARD_RECORD_SIZE },
    { guard::SealedGuardStore::SLOT_PATHS[1], GUARD_RECORD_SIZE },
  };
  static const int MIRRORED_COUNT = sizeof(MIRRORED) / sizeof(MIRRORED[0]);
  size_t scratch_size = det::STORE_RECORD_SIZE > GUARD_RECORD_SIZE ? det::STORE_RECORD_SIZE : GUARD_RECORD_SIZE;

  uint8_t* queue = (uint8_t*)allocateForGood(UNIT_QUEUE_SIZE);
  uint8_t* scratch = (uint8_t*)allocateForGood(scratch_size);
  void* mirror_memory = allocateForGood(sizeof(unitlink::MirrorHost));
  void* node_memory = allocateForGood(sizeof(unitlink::HostNode));
  void* switch_memory = allocateForGood(sizeof(unitlink::UnitSwitch));
  if (queue == NULL || scratch == NULL || mirror_memory == NULL || node_memory == NULL || switch_memory == NULL) {
    return NULL;
  }

  pinMode(PIN_UNIT_EN, INPUT);   // released: the unit runs
  unit_serial.setRxBufferSize(UNIT_RX_BUFFER);
  unit_serial.setTxBufferSize(UNIT_TX_BUFFER);
  unit_serial.begin(unitlink::LINK_BAUD, SERIAL_8N1, PIN_UNIT_RX, PIN_UNIT_TX);

  static UnitSerialPort port;
  static UnitEnablePin enable_pin;
  static StoredUnitMemory memory;
  static cmdch::Module* switched[2];
  switched[0] = detector;
  switched[1] = guard;

  // A restarted board must not begin with the session number it used last: any number will do.
  uint8_t first_session = (uint8_t)(1 + esp_random() % 255);

  unitlink::MirrorHost* mirror =
      new (mirror_memory) unitlink::MirrorHost(*files, MIRRORED, MIRRORED_COUNT, scratch, scratch_size);
  unitlink::HostNode* node = new (node_memory)
      unitlink::HostNode(port, queue, UNIT_QUEUE_SIZE, MODULE_VERSION, max_message_len, first_session, sink);
  node->attachFiles(*mirror);
  node->attachContext(*position, *clock);
  node->attachModules(switched, 2);

  unit_switch = new (switch_memory) unitlink::UnitSwitch(*node, HANDED_OVER, 2, unitlink::UNIT_FIXED);
  unit_switch->attachPower(enable_pin);
  unit_switch->attachMemory(memory);
  return unit_switch;
}

bool describeUnit(char* dest, size_t dest_size) {
  if (unit_switch == NULL || dest_size == 0) {
    return false;
  }
  unit_switch->describe(dest, dest_size);
  return strcmp(dest, "unit: none") != 0;
}

#else

cmdch::Module* setupUnitSwitch(cmdch::Module*, cmdch::Module*, cmdch::Sink&, uint16_t) {
  return NULL;   // no detection modules on this platform: nothing a unit could stand in for
}

bool describeUnit(char*, size_t) {
  return false;
}

#endif

#endif   // WITH_DETECTOR_UNIT
