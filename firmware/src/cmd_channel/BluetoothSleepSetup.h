#pragma once

#include "CommandChannel.h"

// Creates the "bt" module of the command channel and connects it to the Bluetooth
// controller of the chip. NULL when the firmware was built without it (WITH_BT_SLEEP).
cmdch::Module* setupBluetoothSleep();

// To be called right before Bluetooth is brought up, whoever does it: the firmware for the
// app, or the detector for listening. Does nothing without the module.
void bluetoothStackStarts();

// The board itself listens for Bluetooth (true) or has stopped (false): the radio is kept
// awake meanwhile. Does nothing without the module.
void bluetoothScanning(bool on);
