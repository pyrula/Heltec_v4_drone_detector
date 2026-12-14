# Changelog

All notable changes to this project are listed here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), the version numbers follow
[Semantic Versioning](https://semver.org/). The rule for raising the version is in
[README.md](README.md#versions).

## [Unreleased]

### Added

- Detector unit on an ESP32-C5 (requirements C-01…C-09), first part: the serial link between the
  Heltec and the unit – frames with byte stuffing and a checksum, messages that must arrive in
  order and once, the session (finding the unit, its version, noticing that it fell silent or
  restarted), the passing of commands to the unit and of its answers and alerts back, the unit's
  copy of the modules' stored files (kept on the Heltec only, written back whole) and the passing
  of position and time – with PC tests; `firmware/unit_c5` and `scripts\unit_build.cmd`, which build the
  module's code for the ESP32-C5. Nothing of it is in the Heltec's firmware yet.
- Detector unit, moving the work: when a unit connects, the Heltec's `det` and `guard` stop, store
  what is not stored yet and leave radio and files alone, and the unit's start in the same state;
  when the unit is lost the Heltec's go on in the state the unit last reported. Each move is told
  with an alert (`Detector unit connected (0.6.0): detection runs on the unit`,
  `Detector unit lost: detection continues on this board`). PC tests with the real modules on both
  sides.
- Detector unit, soldered in: the Heltec looks for the unit only for 15 s after its start; a board
  that has worked with a unit tells the user when it does not answer (`unit forget` after removing
  it for good). A unit that hangs is restarted by its enable pin; after three failures in a row it
  is switched off until the Heltec restarts. The unit reports the result of its self-test (why it
  last restarted, memory, WiFi in each band, Bluetooth) and a finding is told with an alert. New
  command `unit`. (A unit in a socket that keeps coming and going is left alone for 30 s to
  5 minutes instead: an idea for later, requirement C-12.)
- Detector unit, in the Heltec's firmware: the link runs on a serial port of its own (GPIO47 and
  GPIO48, 921600 b/s) with the unit's enable pin on GPIO33, which the Heltec only pulls low or
  lets go of. `status` gains a line about the unit on a board that has one, and its line of
  states shows `det` and `guard` as they are on the unit while the unit does their work. A board
  without a unit calls for one for 15 s after its start and then behaves as before. Tried on the
  hardware so far: the wires (no error in 500 frames each at up to 4000000 b/s, restart by the
  enable pin) and the calls of a Heltec without a unit.
- Detector unit, its program (`firmware/unit_c5`): the session with the Heltec, the self-test
  report, the two modules on a copy of their stored files, with a stand-in for the radio that
  hears nothing yet. Tried on the two wired boards: the Heltec finds the unit a few seconds after
  its start and the work moves to it, `det` and `guard` are answered by the unit, a unit that
  hangs is restarted by its enable pin and takes the work back (about 6 s in all, the Heltec
  detecting meanwhile).
- Detector unit, its radio, first part: WiFi in both bands. The scanner of the Heltec
  (`detector/Esp32Scanner`) now also builds for the ESP32-C5 and there visits the 13 channels of
  2.4 GHz and the 24 channels 36 to 165 of 5 GHz with one radio: channel 6 every third step as
  before, channel 149 every sixth, the others in turn (a round takes about 8 s). `det` on such a
  radio adds a line `wifi 5 GHz: N frames`; `guard scan` lists the networks of both bands.
  On the Heltec itself nothing changes. Tried on the wired boards: frames from both bands, no refused channel, and a Heltec
  whose unit does not answer works alone and says so after three restarts of the unit.
  A network that was put under watch by a Heltec alone is known by its 2.4 GHz transmitters
  only: with a unit its 5 GHz transmitters are reported as an evil twin until the network is
  taken in anew with `guard learn <n>`, once, after the unit was added.
- Detector unit, its radio, second part: Bluetooth. The ESP32-C5 has another Bluetooth stack
  (NimBLE) than the Heltec (Bluedroid); the scanner now listens with either: passively, 20 ms out
  of every 100 ms, every advertisement counted and those carrying Remote ID passed on. The scan
  is asked of the stack itself and the stack is never waited for. Tried on the wired boards:
  about 19 advertisements a second next to WiFi in both bands, `det ble off` and `det ble on`
  stop and resume it, WiFi hears about a sixth less while Bluetooth listens (its share of the
  one radio), 140 kB of heap stay free on the unit. With the test transmitter: a drone sending
  over Bluetooth only is reported about 3 s after it starts, with position and operator (46 of
  about 300 advertisements heard, all of them decoded). Remote ID over Bluetooth 5 Long Range
  (extended advertising) is not received yet: the prebuilt stack has no extended scan.
- Detector unit, its program written by the Heltec: the Heltec's firmware now carries the
  unit's program (`scripts\unit_build.cmd` packs it, the firmware build takes it in when it
  is there; about 0.9 MB) and writes it into the unit over three more wires (GPIO43 and GPIO44
  to the unit's first serial port, GPIO15 to its BOOT pin, 1 kOhm in each) through the
  bootloader in the unit's ROM: no USB cable to the unit is needed, also not for a board
  that holds nothing yet. The unit says which build of its program it runs (a digest, in its
  answer to the Heltec's call; version 2 of the link); a unit with another build, or one
  that does not answer on the link for 15 s but answers as a bootloader, gets the carried
  program, checked after writing, and is started. At most three tries per run of the
  Heltec (the third at the bootloader's own speed), each told with an alert; meanwhile and
  after three failures the Heltec detects alone. A Heltec without a unit calls the
  bootloader once (1.6 s) and says nothing. `unit` and `status` show the progress. PC tests
  against a stand-in for the bootloader. Tried on the wired boards: a unit with an older
  program replaced in 22 s; an erased unit programmed and at work 40 s after the Heltec's
  start; a unit restarted in the middle of the writing: second try succeeds; a pause of the
  Heltec's main loop of 7 s in the middle of the writing only delays it; the same program
  on both sides: no writing, session at once.
- A Heltec that looks for no unit any more – it has none, the unit was given up, or it cannot
  be used – shuts down the serial driver of the link until its next restart. The driver's
  buffers took 7 to 8 kB of internal memory from a board that had to detect by itself
  (measured, USB firmware, `det` and `guard` on: 110 kB free without the unit's code, 103 kB
  with it and no unit answering, 110 kB again with this change once the search is over).
- While the unit's program is written the serial driver gets by with small buffers (512 bytes
  for the bootloader's answers, one frame for sending): a run with programming left 99 kB of
  internal memory free at the least instead of 91 kB (USB firmware); with the Bluetooth
  firmware and the phone connecting meanwhile 41 kB instead of 37 kB.
- A board that never had a unit looks for one for 5 s after its start instead of 15 s (a unit
  with its program answers within 1 to 3 s), then calls the unit's bootloader once and gives
  the line's memory back: all of that is over before the board's own detection starts, 8 s
  after the board. Measured without a unit: 110 kB free, 108 kB at the least, as with the
  firmware that has no code for a unit. A board that did have a unit keeps looking for 15 s,
  three times. Tried: an erased unit on a board that had none before is at work 34 s after
  the Heltec's start.
- The link sits out the pauses of the Heltec's main loop: MeshCore's rewriting of the contact
  file stops it for 5 to 7 s, which ended every session (and, three times in a row, switched
  the unit off). Now the host does not count its own standstill as silence of the unit, the
  unit waits 20 s for a silent host and goes on working meanwhile, and a side that stood still
  for longer than the other waits leaves the session by itself. Tried: a save of 350 contacts
  (6.7 s) with the session staying up.
- The Bluetooth radio sleeps between its events (requirements B-01…B-06). The Arduino libraries
  start the Bluetooth controller of the ESP32-S3 without its sleep, which keeps the radio powered
  all the time; the module now starts the controller itself, before MeshCore does, with the sleep
  switched on. MeshCore's files are not touched. Measured on a Heltec V4 whose detection runs on a
  detector unit, phone disconnected: 67.5 mA instead of 122 mA; the Heltec and the unit together
  140 mA instead of 198 mA. While the board itself listens for Bluetooth (detection without a
  unit) the controller is kept awake as before. New commands: `bt` shows the state,
  `bt sleep off` keeps the radio awake at once and, after the next restart, leaves the start of
  Bluetooth to MeshCore as it was (`bt sleep on` brings the sleep back); the setting is stored.
  `status` shows `BT sleep ON`, `OFF` or `NOT WORKING` in its line of states. Build flag
  `WITH_BT_SLEEP`. PC tests of the commands and of the rules.
- Detector unit, switched off while it has nothing to do (requirement C-09): when neither `det`
  nor `guard` is at work or about to start by itself, and no command for them has come for 30 s,
  the Heltec has the unit store what it has not stored yet, ends the session and holds the unit's
  enable pin low. Any `det` or `guard` command lets go of the pin; the command is kept until the
  unit is back and carried out there, so the answers are the unit's as always, about 3 s later
  than usual. The unit is switched off again 30 s after the last command unless a module was put
  to work. Nothing of this is told with alerts; `unit` and `status` show
  `unit: 0.7.0, asleep 5m 10s (detection is off)`. A unit that does not come back within 10 s is
  treated as a lost unit: the Heltec's own modules take over and carry the command out. Measured
  on the unit's board: 2.6 mA asleep instead of 46.5 mA idle; 2.6 s from a command to its answer.
  PC tests with the real modules on both sides.
- Test transmitter for the 5 GHz band: `tools\rid_transmitter` also builds for an ESP32-C5 board
  (WiFi channels 36…165, NAN frames on channel 149; no Bluetooth part). Tried with it against a
  Heltec with a detector unit: Remote ID in beacons and in NAN frames on channel 149, a network
  that looks like a drone on channels 44 and 149, and a flood of disconnect frames on channel 149
  all raise their alerts.
- Detector unit, the Heltec's radio as a second receiver: while a unit does the detection, the
  Heltec's own radio – idle until now, its modules being paused – listens in the 2.4 GHz band for
  the unit. The unit tells it what to listen for and gets what it hears: the frames for the drone
  detector, the counters, and what the WiFi guard counts where the frames arrive (disconnect
  frames, new networks, traces of attack tools, watched networks, scans). The counting goes on
  while the Heltec's main loop stands still, so nothing is lost then; it arrives late. The unit's
  own radio keeps to the 5 GHz band (channel 149 every third step, a round of the other 23
  channels in about 4 s instead of 8 s) and to Bluetooth, and the modules on the unit see the two
  radios as one. A Heltec whose radio cannot listen (its WiFi is the link to the app) leaves the
  unit's radio in both bands, as before. `unit` shows a line about it:
  `this board's radio: listens for the unit (WiFi 2.4 GHz, guard)`. Costs the current of the
  Heltec's WiFi receiver. PC tests of the messages, of joining what two radios counted, of the
  guard and the detector on top of two radios and of the two boards together. Tried on the wired
  boards with the test transmitter next to them, time from its start to the alert (16 trials
  each, an alert every time): Remote ID in a beacon on channel 149 every 500 ms: median 0.7 s,
  longest 3.2 s (before: about 1.9 s and 9.7 s); on channel 1 every 200 ms: 1.6 s and 2.4 s; on
  channel 6 once a second: 0.7 s and 9.2 s; on channel 36 every 200 ms: 7.1 s and 36 s.
- The radio stays on a channel after a disconnect frame: the first deauthentication or
  disassociation frame the WiFi guard hears makes the radio stay where it is for 2 s, so that a
  thin flood on a channel the radio visits only for a tenth of a second every few seconds shows
  itself; after that the radio hops as usual for 20 s, whatever arrives, so that nobody can keep
  it on one channel (at worst a tenth of its time). On the Heltec and on the unit alike. Tried
  with 25 frames a second on channel 36: an alert in 8 of 8 trials, median 3.0 s, where there
  was none within 45 s before; channels 6, 149 and 11 raise theirs in 1.5 s, 1.8 s and 3.8 s.

### Changed

- `det` and `guard` can be paused and resumed by the firmware (for the detector unit). Their
  behaviour on a Heltec without a unit is unchanged.
- `guard`, with a unit that uses the Heltec's radio: `guard scan` and `guard learn` wait up to
  15 s longer for the part of the list the other radio heard and give no list rather than half
  of one (`Scan FAILED: the second radio did not answer; try again`); when a band changes hands
  between the two radios the networks found there are taken in for 30 s, as at a start, instead
  of being judged as a flood of new networks.

### Fixed

- A WiFi transmitter with an exact rhythm could stay unheard. The radio is deaf to WiFi while it
  listens for Bluetooth, 20 ms out of every 100 ms; a drone that sends its Remote ID every 500 ms
  or every second by a timer hits those 20 ms every time or never, whatever channel the detector
  is on. Measured with a detector unit and a transmitter in an exact rhythm of 500 ms on channel
  149: 4 of 24 starts without an alert within 25 s (none of 12 with `det ble off`). The Bluetooth
  scan now repeats every 101.875 ms, so such frames walk through its rhythm: 24 of 24 starts with
  an alert, the slowest after 10 s; 12 of 12 on channel 6 with a frame a second. The same timing
  is used on a Heltec without a unit (not measured there).
- Test transmitter: the WiFi frames keep an exact rhythm instead of falling behind by a
  millisecond or two each time.

## [0.6.1] - 2026-12-11

### Added

- User manual, in English (`docs/user_manual.md`) and Polish (`docs/user_manual_pl.md`): the
  command channel, drone detection and WiFi attack detection with their alerts explained,
  watching a network step by step, saving battery, the `status` report line by line, what
  happens after a restart, what to do when something is not as expected, and all commands.

## [0.6.0] - 2026-12-09

### Added

- `lora off` switches the LoRa radio off to save battery; `lora on` switches it on again without a
  restart; `lora autostart on|off` decides what holds after a restart (on by default); `lora` shows
  the state. With LoRa off the board takes no part in the mesh, while the phone connection, the
  command channel, `det` and `guard` work as before. A message sent from the app meanwhile is not
  kept for later: the app gets an error at once and the command channel a notice.
  Measured on a Heltec V4.3 at its USB port, with `det` and `guard` running, GNSS off and the
  phone disconnected: 123 mA with LoRa on, 108 mA with LoRa off.
- [README.md](README.md#current-drawn) and [docs/requirements.md](docs/requirements.md) give the
  current drawn by the board in its modes of work, measured, and what saves the most.
- `status` shows what is switched on at the moment, in one line: `LoRa ON, det ON, guard ON`.
- After a restart the module tells the state of LoRa (`LoRa started after reboot`, or that it is
  off), next to the messages about `det` and `guard`.
- `tools/lora_switch_usb_test.py` tries the `lora` commands over USB: prompt answers while off,
  the refused message, the notice, and that nothing was transmitted.

### Changed

- The patch for MeshCore grew by nine lines: one more call from the companion into the module, and
  five lines in `variants/heltec_v4/target.h` that make the radio object one with a switch.

### Fixed

- The USB test tools no longer wait in vain for an answer that the module's USB port holds back.
  The port keeps data that ends on a full 64-byte packet until more follows, so an answer of
  exactly that size seemed lost; the tools now ask for the time, which brings it out. The
  Bluetooth firmware is not concerned.

## [0.5.1] - 2026-12-05

### Changed

- The project is developed on a branch per topic, merged into `main` through pull requests; the
  rules are in [README.md](README.md#branches-and-pull-requests). No change in the firmware.

## [0.5.0] - 2026-12-05

### Added

- `status` shows how the run before the last restart went:
  `previous run: at least 9h 15m, heap min 47 k, stack min 4332, alerts 0`. The module notes these
  figures five minutes after its start and then every quarter of an hour, in the chip's settings
  area; a restart no longer takes the figures of a night of work with it.

### Changed

- Requirements: the false-alarm trial of the WiFi guard (G-44) is done – a night with drone
  detection, the guard and two watched networks gave no alert.

## [0.4.1] - 2026-12-04

### Fixed

- Internal memory. In the Bluetooth version of 0.4.0 the free internal memory fell to 35 kB, below
  the 40 kB the requirements ask for. Each function had added objects to the memory taken before
  the firmware starts: 14.7 kB above MeshCore alone, 3.5 kB of it from the watched networks. The
  detector, the guard and the guard's counters in the radio task now live in external memory; what
  stays in internal memory is 2.3 kB above MeshCore alone. Measured: the Bluetooth version with
  the app connected has 53 kB free and 47 kB at the lowest (0.4.0: 41 and 35); the USB version
  13 kB more free internal memory; 12 kB less free external memory (of 2 MB).
- `scripts\setup.cmd`: going back to an earlier version of the module left the later patch in
  MeshCore (the earlier patch is a part of it, so it counted as applied) and the build failed. The
  patch now counts as applied only when MeshCore's files differ from the original by exactly it.

### Added

- `tools/analysis/static_ram_by_version.ps1`: builds the firmware from the module's sources at
  given commits, and MeshCore alone, and prints the internal memory each takes before it starts.

## [0.4.0] - 2026-12-04

### Added

- Watched networks and the recognition of somebody pretending to be one of them, an "evil twin"
  (`guard`):
  - `guard scan` lists the networks heard now (after 10 s: name, channel, signal strength,
    protection, number of transmitters); `guard watch <n>` takes one of them onto the watch list
    with its transmitters and its protection, `guard watch` shows the list, `guard unwatch <n>`
    removes one, `guard learn <n>` takes a watched network in anew. Up to 4 networks with up to 8
    transmitters each; the list survives a restart and a loss of power.
  - `WIFI ATTACK: evil twin of "…"` when a watched name comes from an unknown transmitter, when a
    known transmitter announces the network with weaker protection than remembered, or when a known
    transmitter is heard with two clocks in turns (a copy of its address next to the original).
    Each of the three is reported, reminded of and ended by itself.
  - `guard` shows the number of watched networks.
- Test transmitter: `set netsec`, `set twin`, `set twinsec`, `set twinaddr`.
- Tools: `tools/watch_masked.ps1` (listening with the names and addresses of other people's
  networks hidden); `tools/alert_watch.py` no longer stops when the module does not answer for a
  moment.

### Changed

- The stored record of `guard` grew by the watch list. A record written by 0.3.0 is read as before,
  with an empty list. Going back to 0.3.0 afterwards was not tried: the older firmware may not
  read the larger record and would then start `guard` with its default settings.

## [0.3.0] - 2026-12-04

### Added

- Known attack tools are recognised by what they leave in their frames (`guard`). The patterns are
  in `firmware/src/guard/ToolPatterns.cpp`, taken from the tools' source code:
  - `WIFI TOOL: Pwnagotchi nearby` when a Pwnagotchi announces itself, and `WIFI TOOL: network "…"`
    for a network under the default name of a tool's own network (ESP8266 Deauther, ESP32 Marauder,
    ESP32 Wi-Fi Penetration Tool, Ghost ESP, Bruce, M5 NEMO); mentioned again every 30 minutes and
    when gone;
  - `WIFI ATTACK: fake networks …` for a few fake networks that are too few for the flood rules:
    networks whose running number stands still, or names of a tool's list (ESP32 Marauder's
    "rick roll" list has 8 networks and passed unnoticed before);
  - a hint in the alerts about disconnections and network floods: `…, like ESP32 Marauder`.
- `guard list` and `guard` also show the tools nearby.
- The module notices when its object files were compiled for another firmware variant and stays
  switched off (one more line in the patch to MeshCore: 37 lines in three files).
- Test transmitter: `set pwn`, `set floodnames`, `set floodseq marauder`, `set deauthreason`,
  `set deauthseq`, `set deauthpair`.

### Fixed

- Building: the Bluetooth and the USB variant could end up with object files of each other. The
  module's sources lie outside the MeshCore project, and PlatformIO keeps their object files in one
  folder shared by all environments; the two variants lay out MeshCore's data differently. Seen as
  a nonsense `unread queue` number in `status` of a USB build and slower answers; the code affected
  only reads that data. `scripts\build.cmd` now compiles the module anew for every variant. When
  building by hand, delete `meshcore/.pio/build/firmware` between environments (integration guide,
  chapter 3).

### Changed

- Alerts about disconnections and network floods may end in `, like <tool>`.

## [0.2.0] - 2026-12-04

### Added

- The contacts and the channels survive a restart in the middle of a save. MeshCore rewrites these
  files in place, which takes seconds with a few hundred contacts; a power cut or a firmware upload
  at that moment used to shorten the contact list. Each file is now kept in two copies written in
  turn, in MeshCore's own format. After a restart that cut a save short the module says so once.
- `status` shows the version of the module next to the version of MeshCore, and a `saves:` line:
  saves since the start, the current copy of each file, how long the last save took.
- Tools: `save_interrupt_test.py` (resets the module in the middle of a save and counts the
  contacts), `channel_save_check.py`.

### Changed

- The patch to MeshCore now also touches `examples/companion_radio/DataStore.cpp` (34 lines in three
  files). `scripts\setup.cmd` applies it as before.
- The first line of `status` reads `module 0.2.0 | MeshCore v1.19.0 (3 Dec 2026)`.

### Upgrading

The flash that brings in this version over 0.1.0 is itself still unprotected. A full image (`-Full`)
wipes the note that says which copy is current; MeshCore's own file is then read.

## [0.1.0] - 2026-12-04

The first numbered version. Built with MeshCore `companion-v1.19.0` for the Heltec V4.

### Added

- Command channel `NodeCmd` in the MeshCore app: `help`, `ping`, `status`, `testalert`; answers and
  alerts on the same channel, alerts queued for the phone and shown on the OLED screen.
- Drone detection (`det`): Remote ID over WiFi Beacon, WiFi NAN and Bluetooth 4; "possible drones"
  by WiFi network name and maker; distance and bearing to the drone and the pilot; updates, a note
  when a drone is gone; list, log that survives a restart, ignore list, autostart, self-test.
- WiFi attack detection (`guard`): deauthentication and disassociation floods, flood of fake
  networks, many networks from one transmitter (shared clock), one address under many network names
  (karma); alerts, reminders, summaries, `guard list`, autostart.
- Scripts for setup, building, flashing and PC tests; the guide to integrating with MeshCore.
- Test tools: serial tools for the USB variant, a test transmitter for a second Heltec V4
  (Remote ID, drone network, disconnection frames, network flood, karma), code analysis scripts.

### Changed

- The public documentation is in English; `docs/wymagania.md` became `docs/requirements.md` and
  `docs/integracja_meshcore.md` became `docs/meshcore_integration.md`.

[0.6.1]: https://github.com/pyrula/Heltec_v4_drone_detector/releases/tag/v0.6.1
[0.6.0]: https://github.com/pyrula/Heltec_v4_drone_detector/releases/tag/v0.6.0
[0.5.1]: https://github.com/pyrula/Heltec_v4_drone_detector/releases/tag/v0.5.1
[0.5.0]: https://github.com/pyrula/Heltec_v4_drone_detector/releases/tag/v0.5.0
[0.4.1]: https://github.com/pyrula/Heltec_v4_drone_detector/releases/tag/v0.4.1
[0.4.0]: https://github.com/pyrula/Heltec_v4_drone_detector/releases/tag/v0.4.0
[0.3.0]: https://github.com/pyrula/Heltec_v4_drone_detector/releases/tag/v0.3.0
[0.2.0]: https://github.com/pyrula/Heltec_v4_drone_detector/releases/tag/v0.2.0
[0.1.0]: https://github.com/pyrula/Heltec_v4_drone_detector/releases/tag/v0.1.0
