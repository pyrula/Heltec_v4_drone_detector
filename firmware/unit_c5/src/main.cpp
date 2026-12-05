// The detector unit (ESP32-C5): start of the program.
//
// For now only a check that the module's hardware-independent code builds for this chip;
// the link to the Heltec and the radio come next.

#include <Arduino.h>

#include "cmd_channel/CommandChannel.h"
#include "cmd_channel/ModuleVersion.h"
#include "unit_link/LinkStream.h"

void setup() {
  Serial.begin(115200);
  Serial.printf("detector unit %s\n", MODULE_VERSION);
}

void loop() {
  delay(1000);
}
