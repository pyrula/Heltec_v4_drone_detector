# Heltec V4 – drone and WiFi attack detector for MeshCore

A module that extends the official **MeshCore companion** firmware on the **Heltec V4** board
(ESP32-S3). The board keeps working as an ordinary companion with the official MeshCore app, and in
addition:

- it has a **command channel**, `NodeCmd` – an ordinary channel in the app on which commands are
  typed and answers and alerts arrive (the app stays unchanged);
- it **detects drones**: Remote ID broadcast over WiFi and Bluetooth, and WiFi networks that look
  like a drone;
- it **detects WiFi attacks**: a flood of frames disconnecting devices, a flood of fake networks,
  a transmitter answering to every network name (karma), and known attack tools by what they
  leave in their frames (Pwnagotchi, ESP32 Marauder, ESP8266 Deauther and others);
- it **keeps the contacts and channels safe**: a restart in the middle of a save (power cut,
  firmware upload) no longer shortens the contact list;
- it can be given a **detector unit**: an optional ESP32-C5 board on a few wires that takes the
  detection over and adds the **5 GHz band** – see [Detector unit](#detector-unit-optional).

The module only listens – it transmits nothing over WiFi or Bluetooth.

How to use it: the **[user manual](docs/user_manual.md)**
([po polsku](docs/user_manual_pl.md)).

## Dependency: MeshCore

This project does **not** contain MeshCore code. The firmware is made of two parts:

| Part | Where from |
|---|---|
| MeshCore, release `companion-v1.19.0` | fetched by `scripts\setup.cmd` into the `meshcore\` folder (outside the repository) |
| The detector module | this project, the `firmware\` folder |

The MeshCore version is pinned in `firmware\meshcore\VERSION`. The two parts meet in a small patch
(78 lines in four MeshCore files) and one build configuration file. Details and the manual way:
[docs/meshcore_integration.md](docs/meshcore_integration.md).

## Quick start (Windows)

Needed: [Git](https://git-scm.com/download/win) and
[PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/).

```
scripts\build.cmd
scripts\flash.cmd -Port COM3
```

- `build` fetches MeshCore (the first time), joins the module with it and builds the firmware. The
  result goes into the `build\` folder.
- `flash` writes the Bluetooth version to a module connected over USB. The module's settings,
  contacts and channels stay.

| Script | What it does |
|---|---|
| `scripts\setup.cmd` | fetches MeshCore at the pinned version, applies the patch, installs the build configuration; can be run repeatedly |
| `scripts\build.cmd [-Variant ble\|usb\|both] [-Clean]` | builds the firmware (calls `setup` first by itself) |
| `scripts\flash.cmd -Port COMx [-Variant ble\|usb] [-Full]` | flashes the firmware; `-Full` for a board without MeshCore |
| `scripts\unit_build.cmd` | builds the program of the detector unit; run it before `build` for firmware that carries it |
| `scripts\test.cmd [-Filter 'Guard*']` | unit tests on a PC (needs WSL with `g++` and `git`) |

Variants: `ble` – the app connects over Bluetooth (for normal use), `usb` – over a USB cable (for
tests from a computer).

On Linux and macOS: the manual steps from the integration guide and `bash scripts/run_tests.sh`.

## Layout of the project

| Folder | Contents |
|---|---|
| `firmware\src\` | the module's code: `cmd_channel\` (command channel), `detector\` (drones), `guard\` (WiFi attacks), `unit_link\` (serial link to the detector unit) |
| `firmware\unit_c5\` | the program of the optional detector unit on an ESP32-C5; built with `scripts\unit_build.cmd`, carried by the Heltec's firmware |
| `firmware\test\` | unit tests, run on a PC without MeshCore and without hardware |
| `firmware\meshcore\` | the joint with MeshCore: pinned version, patch, PlatformIO environments file |
| `scripts\` | setup, building, flashing, tests |
| `hardware\` | the drawing of the wires between the modules (KiCad project and PDF), and what of it is built |
| `tools\` | test tools: talking to the module over USB, a test transmitter on a second Heltec or an ESP32-C5, code analysis |
| `docs\` | the user manual (English and Polish), requirements and the state of the project, the guide to integrating with MeshCore |
| `meshcore\`, `third_party\`, `build\` | fetched or created by the scripts, outside the repository |

## The module's commands

Typed in the MeshCore app on the `NodeCmd` channel (the channel appears by itself after the first
start).

| Command | What it does |
|---|---|
| `help` | list of commands |
| `ping`, `status` | check of the channel; versions of the module and of MeshCore, what is switched on (LoRa, `det`, `guard`), the last restart and the run before it, battery, radio, counters, saves, memory |
| `testalert [s]` | a trial alert after the given time |
| `time zone [utc\|+h\|eu +h]` | the time zone of the times shown (Poland: `time zone eu +1`) |
| `det`, `det on\|off` | state of drone detection; switching it on and off |
| `det list [n]`, `det log [n\|day\|clear]` | drones heard now; the log of detections, kept in flash |
| `det stats [reset]`, `guard stats [reset]` | the counters, kept across restarts until reset; setting them to zero |
| `det autostart on\|off`, `det update <s>\|off` | start after a restart; interval of updates about a drone |
| `det possible on\|off`, `det ignore [n\|clear]` | networks that look like a drone; the ignore list |
| `det selftest` | check of the decoder and of the alert |
| `guard`, `guard on\|off` | state of WiFi attack detection; switching it on and off |
| `guard list` | attacks going on now, attack tools nearby |
| `guard log [n\|day\|clear]` | the log of attacks (beginnings and ends, restarts of watched networks), kept in flash |
| `guard autostart on\|off` | start after a restart |
| `guard scan` | the WiFi networks heard now (the list comes after 10 s) |
| `guard watch [n]`, `guard unwatch <n>` | watch network `n` of the last scan for somebody pretending to be it; the watched networks; stop watching one |
| `guard learn <n>` | take watched network `n` in anew (after adding a repeater or replacing the router) |
| `lora`, `lora on\|off` | state of the LoRa radio; switching it off to save battery (no mesh traffic meanwhile) and on again |
| `lora autostart on\|off` | LoRa on after a restart (on by default) |
| `bt`, `bt sleep on\|off` | whether the Bluetooth radio sleeps between its events (on by default, saves battery); `off` keeps it awake, should the phone connection ever misbehave |
| `unit`, `unit forget` | on a board with a detector unit: where the unit is, what its self-test found and whether this board's radio listens for it; `forget` after removing the unit for good |

What the answers and alerts look like and what they mean: the
[user manual](docs/user_manual.md). The full description of how it works, the requirements and
the known limitations: [docs/requirements.md](docs/requirements.md).

## Detector unit (optional)

The Heltec hears the 2.4 GHz band only and shares its processor between MeshCore, the phone and
the detection. An ESP32-C5 board wired to it takes the detection over:

- the same `det` and `guard` run on the unit, so commands, answers and alerts stay the same;
- the unit listens in the **5 GHz band** and to Bluetooth, the Heltec's radio listens in the
  2.4 GHz band for it: every band is heard more of the time than with one radio;
- settings, watched networks, the logs and the counters stay on the Heltec;
- the Heltec finds the unit by itself, **writes its program into it** (the firmware carries it;
  no USB cable to the unit is needed), restarts it when it hangs, switches it off while
  detection is off, and goes on detecting alone when the unit is gone;
- a Heltec without a unit works exactly as before.

Tried with a Waveshare ESP32-C5-WIFI6-KIT. Six signal wires and ground, 1 kOhm in each signal
wire:

| Wire | Heltec V4 | Unit (ESP32-C5) | For |
|---|---|---|---|
| R1 | GPIO47 | GPIO4 | serial link, Heltec to unit |
| R2 | GPIO48 | GPIO5 | serial link, unit to Heltec |
| R3 | GPIO33 | EN | restarting the unit and switching it off |
| R4 | GPIO43 | GPIO12 | writing the unit's program |
| R5 | GPIO44 | GPIO11 | writing the unit's program |
| R6 | GPIO15 | GPIO28 (BOOT) | calling the unit's bootloader |
| – | GND | GND | |

The drawing, with the pins of the headers and where the resistors sit: [hardware](hardware/README.md).

To build firmware that carries the unit's program, build the program first:

```
scripts\unit_build.cmd
scripts\build.cmd
scripts\flash.cmd -Port COM3
```

The first run of `unit_build` fetches a PlatformIO of its own for the ESP32-C5 into the `build\`
folder (several gigabytes). After flashing, the Heltec writes the program into the unit within
half a minute of its start and tells so on `NodeCmd`. What the unit changes for the user: the
[user manual](docs/user_manual.md#5-the-detector-unit-optional); every requirement and
measurement: [docs/requirements.md](docs/requirements.md#6-detector-unit-an-optional-esp32-c5).

## Current drawn

Measured on a Heltec V4.3 with a GNSS module, at the USB port (5.06 V), phone disconnected,
averages over a few minutes:

| State | Current |
|---|---|
| MeshCore companion alone (`det off`, `guard off`) | 109 mA |
| `det on` | 148 mA |
| `det on`, `guard on` | 149 mA |
| the same, GNSS switched off | 123 mA |
| the same, `lora off` | 108 mA |

The first row was measured before the Bluetooth radio was put to sleep between its events
(version 0.6.0). A board that does not listen itself draws less since: 67.5 mA with GNSS off,
measured on a board whose detection ran on a detector unit; a board without a unit was not
measured again. With `det` or `guard` on nothing changed (121 to 123 mA with GNSS off).

What saves the most:

- **GNSS off: 24 mA.** It is switched off in the MeshCore app (the module's settings), not by a
  command of this module. The detector then shows a drone's position without the distance and
  direction to it, unless the position of the module was entered by hand.
- **`lora off`: 15 mA.** For the time when only the detector is needed: the board then takes no
  part in the mesh, and a message sent from the app is refused at once, with a notice on the
  command channel. `lora on` brings the radio back without a restart.

With a detector unit, GNSS off, both boards together:

| State | Current |
|---|---|
| `det on`, `guard on` (on the unit; the Heltec's radio listens for it) | 205 mA |
| `det off`, `guard off` (the unit is switched off) | about 70 mA (67.5 mA and 2.6 mA, measured separately) |

The Bluetooth radio of the Heltec sleeps between its events (`bt`), which is why a Heltec that
does not listen itself gets by with 67.5 mA.

Short peaks on top of these: about 570 mA for the half second of a LoRa transmission at 22 dBm,
5 mA more while the screen is lit, and brief rises while the board advertises itself over
Bluetooth (they stop when the phone connects, which lowers the average by about 4 mA).

## State

The project is under construction. What is done and what is planned – the table "State of the
project" at the beginning of [docs/requirements.md](docs/requirements.md).

## Versions

The project follows [Semantic Versioning](https://semver.org/). The current version is in the
[VERSION](VERSION) file, and every update published in this repository gets a new version, a
`vX.Y.Z` tag and an entry in [CHANGELOG.md](CHANGELOG.md).

While the version is below 1.0.0:

- **MINOR** (0.**x**.0) – a new or changed function of the firmware: commands, alerts, what is
  detected; also changes that are not compatible with the previous version;
- **PATCH** (0.x.**y**) – fixes, documentation, tools and tests, without a change in what the
  firmware is meant to do.

This is the version of the module. The MeshCore version it is built with is pinned separately in
`firmware\meshcore\VERSION`.

## Branches and pull requests

- `main` holds what has been released: every commit on it is a version with its tag, built and
  checked on the hardware it is for.
- Work happens on a branch per topic – `feature/…` for functions of the firmware, `fix/…`,
  `docs/…`, `tools/…` – and reaches `main` through a pull request. Topics do not wait for each
  other: a branch that needs hardware which is not there yet stays open while others are merged.
- A branch collects its notes under `[Unreleased]` in [CHANGELOG.md](CHANGELOG.md). The version is
  set in the last commit before the merge (`VERSION`, `ModuleVersion.h`, the heading in the
  changelog), so that two branches never claim the same number; the tag is put on `main` after the
  merge.
- Before a pull request is merged: the unit tests pass (`scripts\test.cmd`), both firmware variants
  build (`scripts\build.cmd -Variant both`), and a change of the firmware has been tried on a board.

## Licence

[MIT](LICENSE). MeshCore, with which the module is built, has its own licence (also MIT) and is not
part of this repository.
