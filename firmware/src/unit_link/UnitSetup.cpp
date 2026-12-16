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
#include "../detector/FileLog.h"
#include "LinkEvents.h"
#include "LinkModules.h"
#include "LinkNodes.h"
#include "LinkWiring.h"
#ifdef WITH_UNIT_IMAGE
  #include "UnitFlasher.h"
#endif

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
// The wires for writing the unit's program: to the serial port its bootloader listens on
// (this board's pins TX and RX on header J2) and to its BOOT pin.
#ifndef PIN_UNIT_BOOT_TX
  #define PIN_UNIT_BOOT_TX 43
#endif
#ifndef PIN_UNIT_BOOT_RX
  #define PIN_UNIT_BOOT_RX 44
#endif
#ifndef PIN_UNIT_BOOT
  #define PIN_UNIT_BOOT 15
#endif

#define UNIT_NAMESPACE "det_unit"
#define UNIT_EXPECTED_KEY "expected"

// The messages that wait for the unit's acknowledgement; the largest is a part of a file.
#define UNIT_QUEUE_SIZE 8192
// What the serial driver holds while the main loop is busy elsewhere.
#define UNIT_RX_BUFFER 4096
#define UNIT_TX_BUFFER 2048
// ... and while the unit's program is written: one frame of the bootloader's at its longest
// (unitlink::BOOT_FRAME_SIZE, 2098 bytes) fits in; the bootloader's answers are a few dozen
// bytes. This is internal memory, which a board that detects meanwhile is short of.
#define UNIT_BOOT_TX_BUFFER 2304
#define UNIT_BOOT_RX_BUFFER 512

// UART0 is the board's own console pins and UART1 is MeshCore's GPS: the third one.
static HardwareSerial unit_serial(2);
// The same serial port serves the link and, on other pins, the unit's bootloader: while the
// unit's program is written the link has no line.
static bool line_with_bootloader = false;
// No unit is looked for any more (until the next restart): the serial driver is shut down.
static bool line_shut_down = false;

static void openLinkLine() {
  unit_serial.setRxBufferSize(UNIT_RX_BUFFER);
  unit_serial.setTxBufferSize(UNIT_TX_BUFFER);
  unit_serial.begin(unitlink::LINK_BAUD, SERIAL_8N1, PIN_UNIT_RX, PIN_UNIT_TX);
}

// A pin that is only ever pulled low or let go of, never driven high.
static void pullLow(int pin, bool low) {
  if (low) {
    digitalWrite(pin, LOW);
    pinMode(pin, OUTPUT);
  } else {
    pinMode(pin, INPUT);
  }
}

class UnitSerialPort : public unitlink::Port {
public:
  void write(const uint8_t* data, size_t len) override {
    if (line_with_bootloader || line_shut_down) {
      return;
    }
    // Never waits: a frame that does not fit into the driver's buffer is lost, and the link
    // deals with lost frames.
    if ((size_t)unit_serial.availableForWrite() >= len) {
      unit_serial.write(data, len);
    } else {
      _frames_dropped++;
    }
  }

  int read() override { return line_with_bootloader || line_shut_down ? -1 : unit_serial.read(); }

  uint32_t framesDropped() const { return _frames_dropped; }

private:
  uint32_t _frames_dropped = 0;
};

// The unit's enable pin has its own pull-up, a reset button and the unit board's USB circuit
// on it. This board only ever pulls it low or lets go of it, never drives it high.
class UnitEnablePin : public unitlink::UnitPower {
public:
  void enable(bool on) override { pullLow(PIN_UNIT_EN, !on); }

  // The driver's buffers are several kilobytes of internal memory: a board that detects by
  // itself needs them more than a line nobody answers on.
  void lineNotNeeded() override {
    if (line_shut_down) {
      return;
    }
    line_shut_down = true;
    unit_serial.end();
    pinMode(PIN_UNIT_TX, INPUT);
    pinMode(PIN_UNIT_RX, INPUT);
  }
};

#ifdef WITH_UNIT_IMAGE
// The unit's program as scripts/unit_image.py packed it, put into this firmware by
// firmware/meshcore/embed_unit_image.py.
extern "C" const uint8_t unit_image_start[];
extern "C" const uint8_t unit_image_end[];

static_assert(UNIT_BOOT_TX_BUFFER >= unitlink::BOOT_FRAME_SIZE, "a whole frame must fit the driver's buffer");

// The wires to the unit's bootloader. The serial port is taken from the link for the time.
class UnitBootWires : public unitlink::BootPort {
public:
  void open(uint32_t speed) override {
    line_with_bootloader = true;
    unit_serial.end();
    unit_serial.setRxBufferSize(UNIT_BOOT_RX_BUFFER);
    unit_serial.setTxBufferSize(UNIT_BOOT_TX_BUFFER);
    unit_serial.begin(speed, SERIAL_8N1, PIN_UNIT_BOOT_RX, PIN_UNIT_BOOT_TX);
  }

  void setSpeed(uint32_t speed) override {
    unit_serial.flush();   // (nothing is on its way: the answer to the last command has arrived)
    unit_serial.updateBaudRate(speed);
  }

  void close() override {
    unit_serial.end();
    pinMode(PIN_UNIT_BOOT_TX, INPUT);   // let go of: the unit's own program may use its pins
    pinMode(PIN_UNIT_BOOT_RX, INPUT);
    openLinkLine();
    line_with_bootloader = false;
  }

  bool write(const uint8_t* data, size_t len) override {
    if ((size_t)unit_serial.availableForWrite() < len) {
      return false;
    }
    unit_serial.write(data, len);
    return true;
  }

  int read() override { return unit_serial.read(); }
  void holdBoot(bool low) override { pullLow(PIN_UNIT_BOOT, low); }
  void holdReset(bool low) override { pullLow(PIN_UNIT_EN, low); }
};
#endif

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

static unitlink::UnitSwitch* unit_switch = NULL;

cmdch::Module* setupUnitSwitch(cmdch::Module* detector, cmdch::Module* guard, cmdch::Sink& sink,
                               uint16_t max_message_len) {
  det::BlobFiles* files = moduleFiles();
  det::PositionSource* position = nodePosition();
  det::TimeSource* clock = nodeClock();
  if (detector == NULL || guard == NULL || files == NULL || position == NULL || clock == NULL) {
    return NULL;   // the unit has the same two modules: without both of them here there is nothing to hand over
  }

  size_t scratch_size = unitlink::MIRRORED_LARGEST;   // one stored file of the modules at a time

  uint8_t* queue = (uint8_t*)allocateForGood(UNIT_QUEUE_SIZE);
  uint8_t* scratch = (uint8_t*)allocateForGood(scratch_size);
  uint8_t* deferred = (uint8_t*)allocateForGood(unitlink::MIRRORED_DEFERRED_TOTAL);
  void* mirror_memory = allocateForGood(sizeof(unitlink::MirrorHost));
  void* node_memory = allocateForGood(sizeof(unitlink::HostNode));
  void* switch_memory = allocateForGood(sizeof(unitlink::UnitSwitch));
  if (queue == NULL || scratch == NULL || deferred == NULL || mirror_memory == NULL || node_memory == NULL ||
      switch_memory == NULL) {
    return NULL;
  }

  pinMode(PIN_UNIT_EN, INPUT);   // released: the unit runs
  openLinkLine();

  static UnitSerialPort port;
  static UnitEnablePin enable_pin;
  static StoredUnitMemory memory;
  static cmdch::Module* switched[unitlink::SWITCHED_MODULE_COUNT];   // in the order of LinkModules.h
  switched[0] = detector;
  switched[1] = guard;

  // A restarted board must not begin with the session number it used last: any number will do.
  uint8_t first_session = (uint8_t)(1 + esp_random() % 255);

  unitlink::MirrorHost* mirror =
      new (mirror_memory) unitlink::MirrorHost(*files, unitlink::mirroredFiles(), unitlink::MIRRORED_FILE_COUNT,
                                               scratch, scratch_size);
  unitlink::HostNode* node = new (node_memory)
      unitlink::HostNode(port, queue, UNIT_QUEUE_SIZE, MODULE_VERSION, max_message_len, first_session, sink);
  mirror->setDeferredMemory(deferred, unitlink::MIRRORED_DEFERRED_TOTAL);   // the counters the unit writes often
  node->attachFiles(*mirror);
  node->attachContext(*position, *clock);
  // The unit's modules log into the logs kept here.
  void* intake_memory = allocateForGood(sizeof(unitlink::EventIntake));
  if (intake_memory != NULL) {
    unitlink::EventIntake* intake = new (intake_memory) unitlink::EventIntake();
    if (detectorLog() != NULL) {
      intake->attach(evlog::LOG_DETECTOR, *detectorLog());
    }
    if (guardLog() != NULL) {
      intake->attach(evlog::LOG_GUARD, *guardLog());
    }
    node->attachEvents(*intake);
  }
  node->attachModules(switched, unitlink::SWITCHED_MODULE_COUNT);

  // This board's radio, which the unit uses for the 2.4 GHz band while the modules here are
  // paused. Its working space (a few kilobytes) is external RAM like everything else here.
  det::ScanBackend* radio_with_frames = lentRadio(true);
  det::ScanBackend* radio_without_frames = lentRadio(false);
  void* radio_memory = allocateForGood(sizeof(unitlink::RadioServer));
  if (radio_with_frames != NULL && radio_without_frames != NULL && radio_memory != NULL) {
    unitlink::RadioServer* radio_server =
        new (radio_memory) unitlink::RadioServer(*radio_with_frames, *radio_without_frames);
    node->attachRadio(*radio_server);
  }

  unit_switch = new (switch_memory) unitlink::UnitSwitch(*node, unitlink::SWITCHED_COMMANDS,
                                                         unitlink::SWITCHED_MODULE_COUNT, unitlink::UNIT_FIXED);
  unit_switch->attachPower(enable_pin);
  unit_switch->attachMemory(memory);

#ifdef WITH_UNIT_IMAGE
  // This firmware carries the unit's program: a unit that holds none or another build gets it.
  pinMode(PIN_UNIT_BOOT, INPUT);
  static UnitBootWires boot_wires;
  static unitlink::UnitImage image(unit_image_start, (size_t)(unit_image_end - unit_image_start));
  uint8_t* frame = (uint8_t*)allocateForGood(unitlink::BOOT_FRAME_SIZE);
  void* flasher_memory = allocateForGood(sizeof(unitlink::UnitFlasher));
  if (image.valid() && frame != NULL && flasher_memory != NULL) {
    unitlink::UnitFlasher* flasher =
        new (flasher_memory) unitlink::UnitFlasher(boot_wires, image, frame, unitlink::BOOT_FRAME_SIZE);
    unit_switch->attachProgrammer(*flasher);
  }
#endif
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
