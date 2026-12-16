# Changelog

All notable changes to this project are listed here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), the version numbers follow
[Semantic Versioning](https://semver.org/). The rule for raising the version is in
[README.md](README.md#versions).

## [0.11.0] - 2026-12-16

### Added

- **`time zone`: the times shown in the local zone** (K-13). The board's clock keeps UTC; the logs
  (`det log`, `guard log`) and the counting lines of `det` and `guard` showed UTC. `time zone eu +1`
  sets UTC+1 with summer time as in the EU (from 01:00 UTC on the last Sunday of March to 01:00 UTC
  on the last Sunday of October), `time zone +2` / `-3:30` a fixed offset, `time zone utc` UTC
  again, `time zone` shows the zone and the local time. Stored in a small record of its own; UTC by
  default. Only the display changes: the logs keep UTC. `<day>` in the log commands is a day of the
  zone. The Heltec passes the zone to the detector unit with the position and the time (the
  context message is 4 bytes longer; a shorter one is still read). Tried on the wired boards:
  `time zone eu +1`, the counting line of the unit and both logs in UTC+1.

### Changed

- The command channel takes 10 modules instead of 8.

## [0.10.0] - 2026-12-16

### Changed

- **`det log` works like `guard log`** (A-08, A-12). It was the latest 20 detections, kept in the
  detector's settings record and written whole at every change (with a detector unit: the whole
  record over the link each time). It is now a log of its own on the Heltec: up to 512 kB in 8
  files (`/dlog0`…), about 3000 drone alerts, an alert at 95%, the oldest eighth removed when it is
  full, a checksum per entry. Logged: the first alert about every drone and possible drone (the
  whole alert, dated to its first frame, also when the limit on alerts held it back), the note that
  it is gone (dated to its last frame), drones still heard when detection stops, possible drones
  that turn out to be drones with Remote ID or are ignored, `det on`/`det off` and every start of
  the detector; not the updates every minute. `det log`, `det log <n>` (up to 50; `all`: 50),
  `det log <day>`, `det log clear`, answered by the Heltec. The unit sends its entries over the
  link with those of the guard. The old 20 entries are not taken over: their place in the settings
  record is wiped at the first start (the record keeps its size, so the settings stay). Tried with
  the test transmitter: the alert and the `lost` note in the log, kept across a restart.
- The two logs share one implementation and one module for their commands.
- An entry of several lines (an alert about a drone) is shown line by line, so that the answer is
  split into messages between lines.
- External RAM of the Heltec: about 75 kB more in use (the index of the detection log), 1559 kB
  free with a detector unit.

## [0.9.0] - 2026-12-16

### Added

- **The counters of `det` and `guard` last** (A-13, G-48). Frames, advertisements, Remote ID
  frames, disconnect frames, attacks, alerts and the time spent detecting or watching go on across
  restarts, losses of power and the work moving between the Heltec and the detector unit; only
  `det stats reset` / `guard stats reset` set them to zero. `det` and `guard` show
  `counting since 2026-12-16 15:37 UTC, detecting 2m 01s` (the guard adds the number of attacks);
  `det stats` and `guard stats` show the totals also while switched off. One small record with a
  checksum holds the counters of both, apart from the settings: written every 5 minutes and when
  a module stops or hands its work over. The unit sends its counters every 10 s; the Heltec keeps
  them in memory and stores them every 5 minutes and when the unit is gone, so a lost unit costs
  at most 10 s of counting and a power cut of the whole detector at most 5 minutes. A count begun
  while the clock was not set gets its date once the clock is set. Times are in UTC. Tried on the
  wired boards: the counters went on across a restart of the unit and a restart of the Heltec.
- **`guard log`: a log of attacks that survives restarts and power cuts** (G-33, G-49). The
  beginning and the end of every attack and of every tool nearby (dated to the first and the last
  frame), attacks still going on when the guard stops (`not followed further (guard off): …`),
  restarts of watched networks, `guard on`/`guard off` and every start of the detector. Kept by
  the Heltec for the guard of either board: the unit sends its entries over the link and keeps them
  until they have arrived, also across a lost session. Up to 512 kB in 8 files, about 4000 entries;
  when full, the oldest eighth goes; an alert at 95%. Every entry has a checksum. `guard log`,
  `guard log <n>` (up to 50), `guard log <day>` (`2026-12-16`, `12-16`, `today`, `yesterday`),
  `guard log clear`. Tried with the test transmitter: the beginning and the summary of a flood of
  disconnect frames handled by the unit, in the Heltec's log, kept across a restart of the Heltec.

### Changed

- The status of `det` and `guard` while switched on has one line more (the counting line); the
  counts in it are those since the last reset instead of those since the radio started.
- External RAM of the Heltec: about 140 kB more in use (the index of the guard's log), 1633 kB
  free with a detector unit.

## [0.8.0] - 2026-12-15

### Added

- **The network's name in alerts about disconnect frames** (G-30). Such frames carry only the
  network's address; the radio side now keeps a table of the names and channels the networks
  announce in their beacons (128 places, external RAM), and the alert reads
  `WIFI ATTACK: deauth flood on "Home WiFi" AA:BB:CC:DD:EE:FF ch 6, …`. The channel is the one
  the network announces, no longer the neighbouring one on which its frames happened to be heard
  loudest. A hidden or unheard network is given by its address as before; a long name is
  shortened to 24 characters so that the alert stays one message. With a detector unit the
  Heltec, whose radio hears the 2.4 GHz band, tells the unit the names in a new message of the
  link ahead of its report. Tried with the test transmitter: `"TEST-GUARD-NET" … ch 6`.

### Changed

- **Disconnect frames in bursts are one attack** (G-46). A burst within 10 minutes of the one
  before belongs to the same attack: no new alert, reminders every 5 minutes as before, and one
  summary after 10 minutes of quiet with the number of bursts (`lasted 1h 15m in 92 bursts`).
  The first burst is reported at once, as before. Seen in one night: a neighbour's router sent a
  device off every 50 s for 76 minutes and gave 184 alerts; the same case gives about 17 now.
  On the bench, 4 bursts 46 s apart: one alert and one summary. Other kinds of attack unchanged.
- **A restart of a watched network is news, not an evil twin** (G-23, G-47). A copy of a
  transmitter's address shows as the transmitter going back and forth between two clocks; a new
  clock alone no longer counts as such a change. A router that came up at night with several new
  clocks within seconds had been reported as `evil twin … copy of its transmitter (two clocks)`.
  A watched transmitter whose new clock starts below 10 minutes was just switched on: one plain
  message (no alert) per network, `WIFI: watched network "Home" restarted (…)`. A copy is found
  one change of clock later than before, within a second when both are heard.
- **MeshCore's queue of unread messages moved to external RAM, and holds 512 messages instead of
  256.** It took 45 kB of the internal RAM, the scarce one; the patch of MeshCore now allocates
  it in PSRAM (90 kB of 2 MB). Free internal memory in the Bluetooth version with a detector unit:
  88 kB, 82 kB at the lowest with the phone connecting and synchronising, where version 0.7.0 fell
  to 39 kB in one night. The queue keeps MeshCore's rules. `hooks.patch` grows from 49 to 78 lines.

### Fixed

- Answers and alerts on the `NodeCmd` channel showed in the app as "63 hops, 4-byte": they carried
  the path value MeshCore gives packets that did not come by flood. They are made on the device
  itself and now say 0 hops.
- Alerts about an evil twin, fake networks, a karma transmitter, a flood from one transmitter and a
  tool nearby left out the channel when it was in the 5 GHz band (heard by a detector unit).

## [0.7.3] - 2026-12-14

No change in the firmware.

### Added

- The scripts the published measurements were made with, in `tools\`, described in
  `tools\README.md`: `detect_trials.py` (time from the test transmitter's start to the alert
  over a series of trials), `fnb58_log.py` and `fnb58_stats.py` (the current, logged from a
  FNIRSI FNB58 USB meter, and its statistics), `unit_console.py` and `fault_trial.py` (the
  detector unit's console and its made-up self-test faults), `c5_power_trial\c5_power_run.py`
  and `c5_reception.py` (the drivers of the power and reception trial). `tools\README.md` also
  tells how the meter was connected and what to do without one.

## [0.7.2] - 2026-12-14

No change in the firmware.

### Added

- Tools `tools\hackrf`: Bluetooth Remote ID of the made-up test drone for a HackRF, built
  independently of the test transmitter. `ble_adv.py` writes the advertisements as radio samples
  (GFSK, 8-bit I/Q) and, cut short by a byte, as a list for the BLE TX app of the PortaPack
  Mayhem firmware; `identify.py` reads what a HackRF says about itself. Tried on 2026-12-07 with
  a Heltec without a detector unit: the full frames, sent with Universal Radio Hacker, were
  received and the drone's identifier read correctly; the frames cut short were counted as
  rejected (145) and raised no alert.

## [0.7.1] - 2026-12-14

No change in the firmware.

### Added

- Tool `tools\c5_power_trial`: a small program for a bare ESP32-C5 board that listens the way
  the detector unit does (WiFi in the 2.4 GHz and 5 GHz bands, Bluetooth), switched between
  modes by commands on its serial port, for measuring the current of each mode with a USB
  meter. Its `park <channel>` counts every access point's beacons against the number it must
  have sent: a measure of reception for comparing antennas, boards and places. It only listens.

## [0.7.0] - 2026-12-14

### Added

- **Detector unit: an optional ESP32-C5 board wired to the Heltec** (requirements C-01…C-13).
  It takes the drone detection and the WiFi guard over and adds the 5 GHz band; the Heltec keeps
  MeshCore, LoRa, the phone and the screen. The same code of `det` and `guard` runs on either
  board, so commands, answers and alerts are the same with and without the unit.
  - The work moves by itself: when the unit answers, the Heltec's `det` and `guard` stop and the
    unit's start in the same state; when the unit falls silent the Heltec's go on within seconds.
    Each move is told with an alert (`Detector unit connected (0.7.0): detection runs on the unit`,
    `Detector unit lost: detection continues on this board`). A unit that hangs is restarted by
    its enable pin; after three failures in a row it is left off until the Heltec restarts.
  - What has to last (settings, watched networks, ignore list, detection log) stays on the
    Heltec: the unit works on a copy and writes every change back.
  - The serial link (921600 b/s, GPIO47 and GPIO48, the unit's enable pin on GPIO33): frames with
    a checksum, messages that arrive once and in order, a session that notices a silent or
    restarted peer and sits out the 5 to 7 s for which MeshCore stops the Heltec's main loop when
    it rewrites its contact file.
  - A unit is looked for when the Heltec starts: for 5 s on a board that never had one (it then
    behaves, and uses its memory, exactly as before), for 15 s and three times on a board that had.
    A unit that is missed is told with an alert; `unit forget` after removing it for good. The
    unit tests itself at its start (memory, WiFi in each band, Bluetooth; 0.6 s) and reports why
    it last restarted and what does not work.
  - New command `unit`; `status` gains a line about the unit and shows `det` and `guard` as they
    are on the unit.
- **The unit's radio**: WiFi on the 13 channels of 2.4 GHz and the 24 channels 36…165 of 5 GHz,
  and Bluetooth advertisements (the scanner now also builds for the ESP32-C5 and its NimBLE
  Bluetooth stack). `det` adds a line `wifi 5 GHz: N frames`; `guard scan` and the watched
  networks cover both bands. A network put under watch by a Heltec alone is known by its 2.4 GHz
  transmitters only: after adding a unit take it in anew once, `guard learn <n>`. Remote ID over
  Bluetooth 5 Long Range is still not received.
- **The Heltec writes the unit's program.** The Heltec's firmware carries it (about 0.9 MB,
  `scripts\unit_build.cmd` builds it) and writes it through the bootloader in the unit's ROM over
  three more wires (GPIO43, GPIO44, GPIO15 to the unit's BOOT pin): no USB cable to the unit is
  ever needed, also not for a board that holds nothing yet. A unit with another build gets the
  carried one in about 22 s; up to three tries, each told with an alert, the Heltec detecting
  alone meanwhile.
- **The Heltec's radio as a second receiver.** While the unit does the detection, the Heltec's
  own radio listens in the 2.4 GHz band for it and hands over the frames for the drone detector,
  the counters and what the WiFi guard counts where the frames arrive; the unit's radio keeps to
  the 5 GHz band (channel 149 every third step) and to Bluetooth, and the modules see the two as
  one. The counting goes on while the Heltec's main loop stands still. A Heltec whose radio
  cannot listen leaves both bands to the unit's radio. `unit` shows
  `this board's radio: listens for the unit (WiFi 2.4 GHz, guard)`. Measured with the test
  transmitter next to the boards, from its start to the alert, 16 trials each and an alert every
  time: Remote ID on channel 149 every 500 ms: median 0.7 s, longest 3.2 s (one radio for both
  bands: about 1.9 s and 9.7 s); on channel 1 every 200 ms: 1.6 s and 2.4 s; on channel 6 once a
  second: 0.7 s and 9.2 s; on channel 36 every 200 ms: 7.1 s and 36 s.
- **The radio stays on a channel after a disconnect frame.** The first deauthentication or
  disassociation frame the WiFi guard hears holds the radio where it is for 2 s, so that a thin
  flood on a rarely visited channel shows itself; then the radio hops as usual for 20 s whatever
  arrives, so that nobody can keep it on one channel (at worst a tenth of its time). On the
  Heltec and on the unit. With 25 frames a second on channel 36: an alert in 8 of 8 trials,
  median 3.0 s, where there was none within 45 s before; channels 6, 149 and 11: 1.5 s, 1.8 s
  and 3.8 s.
- **The unit is switched off while it has nothing to do** (C-09): when neither `det` nor `guard`
  is at work or about to start, and no command for them has come for 30 s, the Heltec has the
  unit store everything and holds its enable pin low. Any `det` or `guard` command wakes it and
  is carried out there, about 3 s later than usual. No alerts; `unit` and `status` show
  `unit: 0.7.0, asleep 5m 10s (detection is off)`. Measured on the unit's board: 2.6 mA asleep
  instead of 46.5 mA idle.
- **The Bluetooth radio sleeps between its events** (B-01…B-06). The Arduino libraries start the
  Bluetooth controller of the ESP32-S3 without its sleep, which keeps the radio powered all the
  time; the module now starts it itself with the sleep on, without touching MeshCore's files.
  A Heltec that does not listen itself draws 67.5 mA instead of 122 mA. While the board listens
  for Bluetooth itself (detection without a unit) the controller is kept awake as before. New
  commands `bt` and `bt sleep on|off`; `status` shows `BT sleep ON`, `OFF` or `NOT WORKING`.
  Build flag `WITH_BT_SLEEP`.
- Current drawn by the Heltec and the unit together, detection on, GNSS off: 205 mA (the Heltec
  124.5 mA of it). Without the Heltec's radio as a second receiver it was 140 mA.
- The drawing of the device's wires, as a KiCad project and a PDF, in `hardware\`: the Heltec, the
  detector unit and the six wires between them as built and tested; battery power, the clock and
  the external 2.4 GHz antenna as designed, not built yet.
- Test transmitter for the 5 GHz band: `tools\rid_transmitter` also builds for an ESP32-C5 board
  (WiFi channels 36…165, NAN frames on channel 149; no Bluetooth part).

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
  or every second by a timer hits those 20 ms every time or never. Measured with a detector unit
  and such a transmitter on channel 149: 4 of 24 starts without an alert within 25 s. The
  Bluetooth scan now repeats every 101.875 ms, so such frames walk through its rhythm: 24 of 24
  starts with an alert. The same timing is used on a Heltec without a unit (not measured there).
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
