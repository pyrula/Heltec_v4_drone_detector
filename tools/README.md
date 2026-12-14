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
| `detect_trials.py` | a series of trials with the test transmitter: the time from its `start` to the alert, with the median and the longest. The detection times given in the changelog and the requirements since 0.7.0 were measured with it |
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

## Power and reception trial for an ESP32-C5 board

`c5_power_trial\` – a separate small program for a bare ESP32-C5 board (not the detector unit, no
link to a Heltec). It listens the way the unit does and is switched between modes by commands
typed on its serial port, so that the current of each mode can be read from a USB meter. It only
listens: it sends no frames and its searches are passive. After a reset nothing is switched on,
which is the base line of the board.

| Command | What it does |
|---|---|
| `wifi off\|24\|5\|both` | WiFi listening for management frames, hopping over the band or bands |
| `ble off\|<ms>` | passive Bluetooth scan, listening `<ms>` out of every 100 ms (1…100) |
| `cpu 80\|160\|240` | processor clock |
| `park <channel> [s]` | stays on one channel (30 s unless told otherwise, at most 600 s) and counts every access point's beacons against the number it must have sent in that time: how well each one is heard, with its signal level |
| `scan` | the chip's own passive search for networks in both bands, with signal levels |
| `stat` | one line with the counters now |
| `quiet on\|off` | the line every 10 s off or on |

`park` is the tool for comparing antennas, boards and places: the share of beacons received does
not depend on how many networks happen to be around.

It needs the newer PlatformIO that `scripts\unit_build.cmd` sets up in the project's
`build\c5_tools` folder. The console (115200 b/s) is on the board's "UART" socket:

```
set PLATFORMIO_CORE_DIR=<project>\build\c5_tools\home
build\c5_tools\venv\Scripts\pio.exe run -d tools\c5_power_trial -t upload --upload-port COMx
build\c5_tools\venv\Scripts\pio.exe device monitor -p COMx -b 115200
```

Two scripts drive it from the computer (PlatformIO's Python, as above):

| File | What for |
|---|---|
| `c5_power_trial\c5_power_run.py` | goes through a fixed list of states (nothing on, WiFi 5 GHz, with Bluetooth, both bands, processor clocks), each for the given time, and writes the clock times of every state into a log: the meter's log is cut by them |
| `c5_power_trial\c5_reception.py` | the chip's search, then `park` on every channel that has an access point: how well each one is heard |

A board that serves as a detector unit gets the unit's program back from the Heltec at the
Heltec's next start.

## Current drawn: the USB meter

The currents in `docs\requirements.md` (chapter 4) were measured with a **FNIRSI FNB58**, a USB
meter that sits in the cable: power source (a USB port of the computer or a charger) → meter →
board. Its second socket, marked PC, goes to the computer, where the meter reports voltage and
current about 100 times a second. With a detector unit both boards were fed from the meter's
outputs for the sum, and one of them from another source for each board's share.

| File | What for |
|---|---|
| `fnb58_log.py` | writes what the meter reports into a CSV file (`time,volts,amps`; unix time), for hours if need be. Stop it by creating a file named like the log with `.stop` added, not by killing it: a meter whose packets nobody takes freezes until it is restarted, so the script reads it empty before letting go |
| `fnb58_stats.py` | mean, median, percentiles and the range of one-second means of a stretch of such a log |

```
tools\.venv\Scripts\python tools\fnb58_log.py tools\logs\run.csv 3        (3 hours at most)
tools\.venv\Scripts\python tools\fnb58_stats.py tools\logs\run.csv -300 0  (the last 5 minutes)
```

They need the `hidapi` and `numpy` modules (`requirements.txt`). Without this meter: any USB
meter that shows an average will do for the mean values, read over a few minutes in each state;
and `fnb58_stats.py` takes a log from any other instrument written with the same three columns.

## The detector unit on the bench

The unit's program has a console on the chip's own USB port (the board's "USB" socket, 115200
b/s). It prints what the unit does and takes two words meant for trials: `hang` stops the
program for good, as a fault would, and `fault <bits>` restarts the unit and has its self-test
report made-up faults once.

| File | What for |
|---|---|
| `unit_console.py` | writes the console into a file with the computer's clock, across restarts of the unit; can type a word into it after a given time |
| `fault_trial.py` | sends `fault <bits>` to the unit and prints what the detector (firmware in the `usb` variant) says about it: the alert and the `unit` report |

## Test signals for a HackRF

`hackrf\` – Bluetooth Remote ID of the made-up test drone from a software radio. This is a
transmitter built independently of the test transmitter above (its own packet builder and
modulator): a detector that decodes both was not just taught the mistakes of one of them. The
same rules apply: a made-up drone with a `TEST…` identifier, low power, short runs.

| File | What for |
|---|---|
| `hackrf\ble_adv.py` | builds the test drone's advertisements (the frames of `det selftest`) as radio samples: GFSK, 1 Mbit/s, 8-bit I/Q at 8 Msps. `check` demodulates what it built and compares; `make` writes the sample file; `mayhem` writes a list for the BLE TX app of the PortaPack Mayhem firmware |
| `hackrf\identify.py` | reads what a HackRF says about itself over USB: board, firmware version, serial number (read only) |

They need `numpy` (and `identify.py` the `pyusb` and `libusb-package` modules), see
`requirements.txt`.

**A drone the detector must report** (done on 2026-12-07 with a HackRF and a Heltec without a
detector unit; the drone's identifier was read correctly):

```
tools\.venv\Scripts\python tools\hackrf\ble_adv.py make --out build\hackrf\rid_ble_ch37_dense.cs8 --channel 37 --period-ms 20 --seconds 1
```

The file holds 50 packets in one second. It was sent with
[Universal Radio Hacker](https://github.com/jopohl/urh) (open the file, *Send*): device HackRF,
frequency 2.400 GHz, sample rate 8M, Gain 0, IF Gain 40, Repeat 30. The signal sits 2 MHz above
the tuned frequency, that is on channel 37 (2.402 GHz), away from the HackRF's carrier leakage;
`make` prints the frequency to tune to. A file with 10 packets a second sent once with IF Gain 23
was not received: the detector spends only part of its time on one advertising channel.

**Damaged frames the detector must refuse** (done the same day):

```
tools\.venv\Scripts\python tools\hackrf\ble_adv.py mayhem --out "RID Cut Short.txt"
```

Mayhem's BLE TX app (2.4.0) takes at most 30 bytes of advertisement data and a Remote ID
advertisement has 31, so this list holds the frames without their last byte. Put it into the
`BLETX` folder of the PortaPack's SD card and send it from the BLE TX app. The detector must count
the frames in `det` as `rejected` and raise no alert (measured: 145 rejected, 0 decoded).

Sending the sample file with `hackrf_transfer` was tried and did not work with the HackRF at
hand (the host tools hung); no tool for it is included.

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
