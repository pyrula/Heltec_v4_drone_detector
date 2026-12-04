# Changelog

All notable changes to this project are listed here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), the version numbers follow
[Semantic Versioning](https://semver.org/). The rule for raising the version is in
[README.md](README.md#versions).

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

[0.2.0]: https://github.com/pyrula/Heltec_v4_drone_detector/releases/tag/v0.2.0
[0.1.0]: https://github.com/pyrula/Heltec_v4_drone_detector/releases/tag/v0.1.0
