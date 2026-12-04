# Changelog

All notable changes to this project are listed here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), the version numbers follow
[Semantic Versioning](https://semver.org/). The rule for raising the version is in
[README.md](README.md#versions).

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

[0.1.0]: https://github.com/pyrula/Heltec_v4_drone_detector/releases/tag/v0.1.0
