// The detector unit (ESP32-C5): the program.
//
// The same detection modules as on the Heltec, behind the same command channel, fed by this
// board's radio; the Heltec reaches them over the serial link (unit_link). What has to last
// is kept on the Heltec: the modules here work on a copy of their stored files.
//
// The radio: WiFi in both bands and Bluetooth advertisements (detector/Esp32Scanner). While
// the Heltec lends its own radio for the 2.4 GHz band (unit_link/LinkRadio.h), this board's
// radio keeps to the 5 GHz band and to Bluetooth, and the modules hear both as one.

#include <Arduino.h>
#include <esp_app_desc.h>
#include <esp_system.h>
#include <new>
#include <stdarg.h>

#include "cmd_channel/AlertBudget.h"
#include "cmd_channel/CommandChannel.h"
#include "cmd_channel/ModuleVersion.h"
#include "detector/DetectorModule.h"
#include "detector/Esp32Scanner.h"
#include "detector/RadioShare.h"
#include "detector/SealedStore.h"
#include "detector/StatsStore.h"
#include "detector/Tracker.h"
#include "guard/GuardModule.h"
#include "guard/GuardStore.h"
#include "unit_link/LinkEvents.h"
#include "unit_link/LinkModules.h"
#include "unit_link/LinkNodes.h"
#include "unit_link/LinkRadio.h"
#include "unit_link/LinkWiring.h"

namespace {

// The wires to the Heltec (Waveshare ESP32-C5-WIFI6-KIT: header P2, pins 8 and 9).
const int PIN_LINK_RX = 4;
const int PIN_LINK_TX = 5;

const size_t LINK_QUEUE_SIZE = 16384;   // answers and alerts that wait for the Heltec's acknowledgement
const size_t LINK_RX_BUFFER = 4096;
const size_t LINK_TX_BUFFER = 2048;
const uint32_t CONSOLE_MILLIS = 10000;
// Frames of the Heltec's radio that wait for the detector here (411 bytes each, external RAM):
// what two drones send in two seconds.
const int REMOTE_FRAME_ROOM = 64;

// The self-test at the start. The Bluetooth stack reports ready within a fraction of a second;
// one that has not after this long does not work. The Heltec is answered only afterwards, so
// this is also what a start may take longer at the most.
const uint32_t SELF_TEST_BLE_MILLIS = 1500;
// External RAM the tables and queues of the modules need (the board has 8 MB).
const uint16_t SELF_TEST_PSRAM_KB = 1024;

// For trials on the bench: faults the next start reports although nothing is wrong (console
// command "fault <bits>"). Kept across the restart that the command asks for, used once.
const uint32_t FORCED_FAULT_MARK = 0xFA017E57;
RTC_NOINIT_ATTR uint32_t forced_fault_mark;
RTC_NOINIT_ATTR uint8_t forced_faults;

HardwareSerial link_serial(1);

class LinkSerialPort : public unitlink::Port {
public:
  void write(const uint8_t* data, size_t len) override {
    // Never waits: a frame that does not fit into the driver's buffer is lost, and the link
    // deals with lost frames.
    if ((size_t)link_serial.availableForWrite() >= len) {
      link_serial.write(data, len);
    } else {
      frames_dropped++;
    }
  }
  int read() override { return link_serial.read(); }
  uint32_t frames_dropped = 0;
};

// External RAM when the board has it.
void* allocateForGood(size_t size) {
  void* memory = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return memory != NULL ? memory : malloc(size);
}

template <typename T, typename... Args>
T* createForGood(Args&... args) {
  void* memory = allocateForGood(sizeof(T));
  return memory != NULL ? new (memory) T(args...) : NULL;
}

uint8_t resetReason() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:
    case ESP_RST_EXT:
      return unitlink::UNIT_RESET_POWER_ON;   // power, the enable pin, the reset button
    case ESP_RST_SW:
    case ESP_RST_USB:
    case ESP_RST_JTAG:
      return unitlink::UNIT_RESET_SOFTWARE;   // the program itself, or a firmware upload
    case ESP_RST_PANIC:
      return unitlink::UNIT_RESET_PANIC;
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
      return unitlink::UNIT_RESET_WATCHDOG;
    case ESP_RST_BROWNOUT:
      return unitlink::UNIT_RESET_BROWNOUT;
    default:
      return unitlink::UNIT_RESET_UNKNOWN;
  }
}

LinkSerialPort link_port;
Esp32Scanner* scanner = NULL;
unitlink::RemoteRadio* heltec_radio = NULL;
unitlink::RadioPair* radios = NULL;
cmdch::AlertBudget alert_budget;
unitlink::UnitContext context;

unitlink::UnitNode* node = NULL;
cmdch::Module* switched[unitlink::SWITCHED_MODULE_COUNT];
uint32_t next_console_at = 0;
uint16_t self_test_millis = 0;
uint8_t self_test_faults = 0;
uint32_t sessions = 0;
uint32_t losses = 0;
char console_line[24];
size_t console_len = 0;

// A line for the console (the board's USB port), for whoever is watching. It is dropped when
// the port cannot take it whole right now: with a cable in the socket and nobody reading, a
// plain print stood still until somebody opened the port (4.6 s, seen on 2026-12-10) and the
// Heltec took the unit for lost.
void say(const char* format, ...) __attribute__((format(printf, 1, 2)));
void say(const char* format, ...) {
  char text[160];
  va_list args;
  va_start(args, format);
  int len = vsnprintf(text, sizeof(text) - 1, format, args);
  va_end(args);
  if (len <= 0) {
    return;
  }
  if (len > (int)sizeof(text) - 2) {
    len = sizeof(text) - 2;
  }
  text[len++] = '\n';
  if (Serial.availableForWrite() >= len) {
    Serial.write((const uint8_t*)text, (size_t)len);
  }
}

// The console, for trials on the bench: "hang" stops the program for good, as a fault would,
// so that the Heltec's way of dealing with a silent unit can be watched; "fault 4" restarts
// the unit and has its self-test report these faults (unitlink::UNIT_FAULT_... bits) once.
void readConsole() {
  while (Serial.available()) {
    int c = Serial.read();
    if (c != '\r' && c != '\n') {
      if (console_len < sizeof(console_line) - 1) {
        console_line[console_len++] = (char)c;
      }
      continue;
    }
    console_line[console_len] = 0;
    console_len = 0;
    if (strcmp(console_line, "hang") == 0) {
      say("hanging on request");
      for (;;) {
      }
    }
    if (strncmp(console_line, "fault ", 6) == 0) {
      forced_faults = (uint8_t)atoi(&console_line[6]);
      forced_fault_mark = FORCED_FAULT_MARK;
      say("restarting; the self-test will report faults 0x%02x once", (unsigned)forced_faults);
      delay(50);
      ESP.restart();
    }
  }
}

// Everything is built once and stays. False: no memory for it.
bool build(unitlink::UnitReport& report) {
  uint8_t* queue = (uint8_t*)allocateForGood(LINK_QUEUE_SIZE);
  uint8_t* files_memory = (uint8_t*)allocateForGood(unitlink::MIRRORED_TOTAL);
  uint8_t* detector_work = (uint8_t*)allocateForGood(det::STORE_WORK_SIZE);
  uint8_t* guard_work = (uint8_t*)allocateForGood(guard::GUARD_STORE_WORK_SIZE);
  uint8_t* stats_work = (uint8_t*)allocateForGood(det::STATS_STORE_WORK_SIZE);
  det::Track* tracks = (det::Track*)allocateForGood(sizeof(det::Track) * det::TRACK_CAPACITY);
  det::LogEntry* log = (det::LogEntry*)allocateForGood(sizeof(det::LogEntry) * det::LOG_CAPACITY);
  det::Frame* remote_frames = (det::Frame*)allocateForGood(sizeof(det::Frame) * REMOTE_FRAME_ROOM);
  if (queue == NULL || files_memory == NULL || detector_work == NULL || guard_work == NULL || stats_work == NULL ||
      tracks == NULL || log == NULL || remote_frames == NULL) {
    return false;
  }

  // This board's radio and, while it is lent, the Heltec's: one radio for the modules. The
  // drone detector and the WiFi guard share it.
  static Esp32Scanner the_scanner;
  int frame_room = REMOTE_FRAME_ROOM;
  heltec_radio = createForGood<unitlink::RemoteRadio>(remote_frames, frame_room);
  if (heltec_radio == NULL) {
    return false;
  }
  radios = createForGood<unitlink::RadioPair>(the_scanner, *heltec_radio);
  if (radios == NULL) {
    return false;
  }
  static det::RadioShare radio_share(*radios);

  // The self-test of the radios, before anything listens and before the Heltec is answered.
  Esp32Scanner::RadioCheck radio_check;
  the_scanner.checkRadios(radio_check, SELF_TEST_BLE_MILLIS);
  if (!radio_check.wifi_24) {
    report.faults |= unitlink::UNIT_FAULT_WIFI_24;
  }
  if (!radio_check.wifi_5) {
    report.faults |= unitlink::UNIT_FAULT_WIFI_5;
  }
  if (!radio_check.ble) {
    report.faults |= unitlink::UNIT_FAULT_BLE;
  }
  say("self-test: wifi 2.4 GHz %s, wifi 5 GHz %s, bluetooth %s, psram %s, %u ms", radio_check.wifi_24 ? "ok" : "FAILED",
      radio_check.wifi_5 ? "ok" : "FAILED", radio_check.ble ? "ok" : "FAILED",
      (report.faults & unitlink::UNIT_FAULT_MEMORY) == 0 ? "ok" : "FAILED", (unsigned)radio_check.millis);
  self_test_millis = radio_check.millis;
  self_test_faults = report.faults;
  static det::RadioUser detector_radio(radio_share, 0x01, true);
  static det::RadioUser guard_radio(radio_share, 0x02, false);   // counts in the radio task, fetches no frames
  scanner = &the_scanner;

  static unitlink::MirrorUnit mirror(unitlink::mirroredFiles(), unitlink::MIRRORED_FILE_COUNT, files_memory,
                                     unitlink::MIRRORED_TOTAL);
  static unitlink::UnitNode unit_node(link_port, queue, LINK_QUEUE_SIZE, MODULE_VERSION);
  static cmdch::CommandChannel channel(unit_node.sink(), cmdch::MAX_MESSAGE_LEN);
  static det::SealedStore detector_store(mirror, detector_work, det::STORE_WORK_SIZE);
  static guard::SealedGuardStore guard_store(mirror, guard_work, guard::GUARD_STORE_WORK_SIZE);
  static det::SealedStatsStore stats_store(mirror, stats_work, det::STATS_STORE_WORK_SIZE);
  static det::Tracker tracker(tracks, det::TRACK_CAPACITY, log, det::LOG_CAPACITY);
  det::DetectorModule* detector_module =
      createForGood<det::DetectorModule>(detector_radio, detector_store, tracker, context, context);
  guard::GuardModule* guard_module = createForGood<guard::GuardModule>(guard_radio, guard_store);
  // the guard's log is kept on the Heltec: its events go there
  uint32_t run = esp_random();
  unitlink::EventRelay* events = createForGood<unitlink::EventRelay>(run);
  if (!mirror.usable() || detector_module == NULL || guard_module == NULL || events == NULL) {
    return false;
  }
  detector_module->shareAlertBudget(alert_budget);
  guard_module->shareAlertBudget(alert_budget);
  // The counters go to the Heltec every few seconds: lost with this board is little of them.
  detector_module->attachStats(stats_store, det::STATS_SAVE_MILLIS_ON_UNIT);
  guard_module->attachStats(stats_store, context, det::STATS_SAVE_MILLIS_ON_UNIT);
  guard_module->attachEventLog(*events);

  channel.addModule(detector_module);
  channel.addModule(guard_module);
  switched[0] = detector_module;   // the order of unit_link/LinkModules.h
  switched[1] = guard_module;

  unit_node.attach(channel);
  unit_node.attachFiles(mirror);
  unit_node.attachEvents(*events);
  unit_node.attachContext(context);
  unit_node.attachModules(switched, unitlink::SWITCHED_MODULE_COUNT);   // paused until the Heltec says who works
  unit_node.attachRadio(*heltec_radio);
  unit_node.setReport(report);
  // which build of this program runs: the Heltec takes only the one it carries, and writes
  // that one into a unit that says another (the digest the build put into the application)
  unit_node.setBuild(esp_app_get_description()->app_elf_sha256);
  node = &unit_node;
  return true;
}

}  // namespace

void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);   // the console must never hold the program up when nobody listens

  link_serial.setRxBufferSize(LINK_RX_BUFFER);
  link_serial.setTxBufferSize(LINK_TX_BUFFER);
  link_serial.begin(unitlink::LINK_BAUD, SERIAL_8N1, PIN_LINK_RX, PIN_LINK_TX);

  // The self-test: what can be told before the Heltec is answered. The memory here, the
  // radios in build(), once the scanner is there.
  unitlink::UnitReport report;
  report.reset_reason = resetReason();
  report.faults = 0;
  report.psram_kb = (uint16_t)(ESP.getPsramSize() / 1024);
  if (report.psram_kb < SELF_TEST_PSRAM_KB) {
    report.faults |= unitlink::UNIT_FAULT_MEMORY;
  }
  if (forced_fault_mark == FORCED_FAULT_MARK) {   // a trial on the bench, see readConsole()
    forced_fault_mark = 0;
    report.faults |= forced_faults;
  }

  if (!build(report)) {
    say("detector unit: NOT ENOUGH MEMORY, the unit stays silent");
  }
  const uint8_t* build_id = esp_app_get_description()->app_elf_sha256;
  say("detector unit %s, build %02x%02x%02x%02x%02x%02x%02x%02x, reset reason %d, heap free %lu k, psram %lu k",
      MODULE_VERSION, build_id[0], build_id[1], build_id[2], build_id[3], build_id[4], build_id[5], build_id[6],
      build_id[7], (int)esp_reset_reason(), (unsigned long)(ESP.getFreeHeap() / 1024),
      (unsigned long)(ESP.getPsramSize() / 1024));
}

void loop() {
  uint32_t now = millis();
  readConsole();
  if (node != NULL) {
    for (unitlink::NodeEvent event = node->loop(now); event != unitlink::NODE_NOTHING; event = node->loop(now)) {
      if (event == unitlink::NODE_CONNECTED) {
        sessions++;
        say("%lu ms: session with the Heltec (%s), messages of up to %u characters", (unsigned long)now,
            node->hostVersion(), (unsigned)node->hostMaxMessageLen());
      } else if (event == unitlink::NODE_LOST) {
        losses++;
        say("%lu ms: session lost", (unsigned long)now);
      }
    }
  }
  if ((int32_t)(now - next_console_at) >= 0) {
    next_console_at = now + CONSOLE_MILLIS;
    if (now < 60000) {   // (the line said at the start is gone before anybody can open the console)
      say("%lu ms: the self-test took %u ms and found faults 0x%02x", (unsigned long)now,
          (unsigned)self_test_millis, (unsigned)self_test_faults);
    }
    det::ScanCounters heard;
    if (scanner != NULL) {
      scanner->readCounters(heard);
    }
    // (two short lines: one long line does not fit the port's buffer and would be dropped whole)
    say("%lu ms: %s, sessions %lu, lost %lu, heap %lu k (min %lu k), psram free %lu k, link drops: texts %lu, frames %lu",
        (unsigned long)now, node != NULL && node->connected() ? "connected" : "waiting for the Heltec",
        (unsigned long)sessions, (unsigned long)losses, (unsigned long)(ESP.getFreeHeap() / 1024),
        (unsigned long)(ESP.getMinFreeHeap() / 1024), (unsigned long)(ESP.getFreePsram() / 1024),
        (unsigned long)(node != NULL ? node->textsDropped() : 0), (unsigned long)link_port.frames_dropped);
    say("   wifi %lu frames, of them 5 GHz %lu, hops refused %lu, holds %lu, ble %lu adverts, queue peak %u of %u, "
        "dropped %lu",
        (unsigned long)heard.wifi_frames, (unsigned long)heard.wifi_frames_5ghz,
        (unsigned long)(scanner != NULL ? scanner->hopsRefused() : 0), (unsigned long)heard.channel_holds,
        (unsigned long)heard.ble_adverts, (unsigned)heard.queue_peak, (unsigned)heard.queue_capacity,
        (unsigned long)heard.dropped_frames);
    if (radios != NULL && heltec_radio != NULL) {
      // (this board's own radio only, above; the Heltec's below)
      det::ScanCounters heltec_heard;
      bool known = heltec_radio->readCounters(heltec_heard);
      say("   heltec radio: %s%s%s, wifi %lu frames, holds %lu, frames lost here %lu",
          radios->otherListens() ? "listens (2.4 GHz), own radio 5 GHz only" : "not used, own radio both bands",
          heltec_radio->error()[0] != 0 ? ": " : "", heltec_radio->error(),
          (unsigned long)(known ? heltec_heard.wifi_frames : 0),
          (unsigned long)(known ? heltec_heard.channel_holds : 0), (unsigned long)heltec_radio->framesDropped());
    }
  }
  delay(1);
}
