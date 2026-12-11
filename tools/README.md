# Test tools

They are not part of the firmware. They serve to check the module from a computer and to produce
test signals.

## Talking to the module over USB

They need the firmware in the `usb` variant (`scripts\build.cmd -Variant usb`,
`scripts\flash.cmd -Port COM3 -Variant usb`) and a Python with the `pyserial` library – PlatformIO's
Python has it:

```
%USERPROFILE%\.platformio\penv\Scripts\python.exe tools\run_commands.py COM3 "status" "det" "guard"
```

| File | What for |
|---|---|
| `run_commands.py`, `send_command.py` | sending commands to the `NodeCmd` channel and printing the answers and alerts |
| `reboot_check.py` | commands, a restart of the module, a wait, commands – checking what survived the restart |
| `save_interrupt_test.py` | resets the module in the middle of a save of its contacts, at chosen moments, and checks that no contact is lost (adds and removes one test contact) |
| `channel_save_check.py` | makes the module save its channels into both copies of the file, restarts it and compares the channels |
| `alert_watch.py` | commands, then listening to everything the module sends |
| `watch_masked.ps1` | the same, with the names and addresses of other people's networks hidden (for `guard scan` in notes and reports) |
| `cmd_channel_usb_test.py`, `detector_usb_test.py` | hardware tests of the command channel and of the scanning engine |
| `lora_switch_usb_test.py` | hardware test of `lora off` and `lora on`: prompt answers while off, a message from the app refused with a notice, nothing transmitted. It sends its test message only after the module confirmed that LoRa is off |
| `alert_latency.py`, `detect_latency.py`, `latency_watch.py`, `response_times.py`, `time_commands.py` | timing measurements: from transmission to alert, answer time, pauses of the main loop |
| `serial_probe.py`, `enter_bootloader.py` | diagnostics of the USB port and entering the flashing mode |

Rules from practice: do not send commands with two tools at once; when the module does not answer,
press RST.

## Test transmitter (a second Heltec V4)

`rid_transmitter\` – a separate program (not MeshCore) that sends signals for testing the detector:
the Remote ID of a made-up drone (WiFi, Bluetooth), a "drone's" network without Remote ID,
disconnection frames about a made-up network, a flood of made-up networks, "karma" answers from a
made-up address, what known attack tools leave in their frames (an announcement like a
Pwnagotchi's, the running numbers and a name list of ESP32 Marauder), and an "evil twin": a second
network under the name of its own, from another address. It transmits nothing until it gets
`start`, and stops by itself after the given time (at most 600 s). The commands are described at
the top of `rid_transmitter\src\main.cpp`.

```
scripts\setup.cmd                                   (MeshCore: the board definition)
powershell -ExecutionPolicy Bypass -File tools\fetch_opendroneid.ps1
pio run -d tools\rid_transmitter
```

Flashing a board that already has the transmitter:
`scripts\flash.cmd -Port COM5 -File tools\rid_transmitter\.pio\build\heltec_v4_rid_transmitter\firmware.bin`

The same program builds for an ESP32-C5 board, to test the detector unit in the 5 GHz band:
`set channel` then also takes 36…165 and the NAN frames go out on channel 149. That build has
no Bluetooth part and sends with 10 dBm. It needs the newer PlatformIO that
`scripts\unit_build.cmd` sets up in the project's `build\c5_tools` folder:

```
set PLATFORMIO_CORE_DIR=<project>\build\c5_tools\home
build\c5_tools\venv\Scripts\pio.exe run -d tools\rid_transmitter -e esp32c5_rid_transmitter -t upload --upload-port COMx
```

The first flash of another board also needs the bootloader and the partition table (files from the
same folder `.pio\build\heltec_v4_rid_transmitter\`; `boot_app0.bin` is in
`%USERPROFILE%\.platformio\packages\framework-arduinoespressif32\tools\partitions\`):

```
python scripts\esptool_s3.py --chip esp32s3 --port COM5 write_flash 0x0 bootloader.bin 0x8000 partitions.bin 0xe000 boot_app0.bin 0x10000 firmware.bin
```

Control: `rid_tx.py COM5 "set flood on" "start 20"`; longer transmissions: `rid_tx_long.py`.

Trying the watch of networks (requirements G-13, G-20…G-24):

```
rid_tx.py COM5 "set ssid TEST-WATCH" "set netsec wpa2" "set net on" "start 600"
watch_masked.ps1 COM3 14 "guard scan"                     (find TEST-WATCH in the list)
watch_masked.ps1 COM3 60 "guard watch 1" "tx:COM5:set twin on"       (unknown transmitter)
rid_tx.py COM5 "set twin off" "set netsec open"                      (weaker protection)
```

A copied address needs a real network next to the transmitter: `hotspot.ps1 start "TEST-HOTSPOT"`,
watch it, then `set ssid TEST-HOTSPOT`, `set net off`, `set twinsec wpa2`,
`set twinaddr <address of the hotspot>`, `set twin on`, `start 30`.

## Bluetooth from a computer

`ble_scan.py` (whether the module is visible over Bluetooth), `ble_rid_transmitter.py` (Remote ID
broadcast from the computer), `ble_rid_publish_probe.py`. They need the `bleak` library:

```
python -m venv tools\.venv
tools\.venv\Scripts\pip install -r tools\requirements.txt
tools\.venv\Scripts\python tools\ble_scan.py
```

## Other

| File | What for |
|---|---|
| `hotspot.ps1` | a WiFi access point from the computer – a test network (requirement G-51); Windows switches it off after 5 minutes without a connected device |
| `rid_vectors\` | Remote ID test vectors produced with the reference implementation (`make_vectors.sh`, in WSL) |
| `analysis\strict_warnings.sh` | compilation with a strict set of warnings |
| `analysis\stack_and_sizes.sh` | stack use of functions and sizes of structures |
| `analysis\static_ram_by_version.ps1` | internal memory the firmware takes before it starts, for the module's sources at given commits and for MeshCore alone (builds each; PowerShell) |
| `analysis\fuzz\run_fuzz.sh` | a long random test of the whole module |
| `analysis\fuzz\run_coverage.sh` | test coverage of the code |
| `analysis\check_tools.sh` | which analysis tools this WSL has |

The `.sh` scripts are run in WSL or on Linux, from any folder.
