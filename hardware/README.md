# Hardware: the wiring of the detector

The detector is made of ready-made modules joined by wires; there is no circuit board of its own.
This folder holds the drawing of those wires.

| File | Contents |
|---|---|
| [heltec_detector_wiring.pdf](heltec_detector_wiring.pdf) | the drawing (A3, one sheet, revision 0.5) |
| `heltec_detector.kicad_sch`, `heltec_detector.kicad_pro` | the same as a KiCad 10 project |
| `detector_modules.kicad_sym`, `sym-lib-table` | the symbols of the modules, drawn for this project |

The drawing shows the whole device as it is designed. Not all of it is built yet.

## Built and tested

What version 0.7.0 of the firmware was developed and measured on:

| On the drawing | Part |
|---|---|
| A1 | Heltec WiFi LoRa 32 V4.3, with its 868 MHz antenna (AE1) and its on-board 2.4 GHz antenna |
| A2 | Waveshare ESP32-C5-WIFI6-KIT-N32R8-U, the detector unit, with its 2.4/5 GHz antenna (AE3) |
| A5 | the GNSS module of the Heltec, in its connector |
| R1…R6 | six resistors of 1 kOhm, one in each signal wire between A1 and A2 |

The wires between the Heltec and the unit, 10 to 15 cm of ribbon cable:

| Wire | Heltec V4 (A1) | Unit (A2) | For | Resistor sits at |
|---|---|---|---|---|
| R1 | GPIO47 (J2.13) | GPIO4 (P2.8) | serial link, Heltec to unit | the Heltec |
| R2 | GPIO48 (J2.14) | GPIO5 (P2.9) | serial link, unit to Heltec | the unit |
| R3 | GPIO33 (J2.12) | EN (P1.2) | restarting the unit and switching it off | the unit |
| R4 | GPIO43 (J2.6) | GPIO12 (P2.3) | writing the unit's program | the Heltec |
| R5 | GPIO44 (J2.5) | GPIO11 (P2.2) | writing the unit's program | the unit |
| R6 | GPIO15 (solder pad) | GPIO28, BOOT (P2.11) | calling the unit's bootloader | the unit |
| – | GND (J3.1) | GND (P1.15) | | |

In the tests each board was powered from its own USB socket, and the supplies of the two boards
were not joined. On the unit's board the cable belongs into the socket marked "USB": the USB bridge
of the socket marked "UART", when powered, keeps the Heltec from restarting the unit by its enable
pin and sits on the lines R4 and R5.

Without R4…R6 everything works except that the Heltec cannot write the unit's program; the unit
then gets it over its own USB socket (see
[docs/meshcore_integration.md](../docs/meshcore_integration.md#10-the-detector-units-program)).

## Designed, not built yet

These parts of the drawing have not been built or verified. They are plans:

- battery power: three protected 18650 cells with a charger module, fuses and a switch;
- a lock that keeps the cells from being charged in frost (a thermistor on the pack);
- the charger read and set by the firmware;
- a real-time clock, so that the time survives a restart without the phone;
- an external 2.4 GHz antenna for the Heltec.

## Checks

- KiCad's electrical rules check: no findings.
- The six wires of the drawing were compared, pin by pin, with the pin numbers in the firmware of
  both boards (`firmware/src/unit_link/UnitSetup.cpp`, `firmware/unit_c5/src/main.cpp`): they agree.
- The pin numbers of the modules come from the manufacturers' drawings. Those of the wires above
  and of the GNSS connector are confirmed by the working hardware; the others are not.
