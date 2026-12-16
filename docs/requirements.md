# Requirements

What the module is meant to do, and the state of every requirement. How to build and flash it:
[meshcore_integration.md](meshcore_integration.md).

| Status | Meaning |
|---|---|
| Done | built and checked on the hardware |
| In progress | part of it works, the rest is being built |
| Planned | agreed, not started yet |
| Deferred | not in this version |

Priorities: **M** – must have, **S** – should have, **C** – could have.

## Principle: the module does not repeat the app

A requirement enters the project only when it meets at least one of these conditions:

1. **It works without the phone** – it collects data or reacts while the app is disconnected.
2. **It works by itself** – it reports an event nobody asked about.
3. **It uses hardware the app cannot see** – the module's WiFi and Bluetooth radio, extra sensors,
   power circuits.

## State of the project

| Part | Scope | State |
|---|---|---|
| Command channel | the `NodeCmd` channel in the MeshCore app: commands, answers, alerts | Done |
| Stored data | contacts and channels survive a restart in the middle of a save | Done |
| Drone detection | Remote ID over WiFi and Bluetooth, WiFi networks typical of drones | Done; the range measurement in the field waits for battery power |
| WiFi attack detection | deauthentication flood, flood of fake networks, karma, impersonating a network | In progress: deauthentication flood, flood of fake networks, karma, known attack tools and impersonating a watched network are done |
| Battery power | a day of work in the field, protection of the battery | Planned; the current is measured, with and without a detector unit; LoRa can be switched off and the Bluetooth radio sleeps to save it |
| Detector unit | an optional ESP32-C5 board wired to the Heltec takes the detection over and adds the 5 GHz band; the Heltec's radio then serves as its receiver for 2.4 GHz | Done; a unit in a socket and Bluetooth 5 Long Range are planned |

Hardware: Heltec WiFi LoRa 32 V4 (ESP32-S3 with external PSRAM memory); optionally a Waveshare
ESP32-C5-WIFI6-KIT as the detector unit. Base: MeshCore `companion-v1.19.0`.

## 1. Command channel

An ordinary channel in the MeshCore app on which commands are typed to one's own module. The app
needs no changes.

| ID | Requirement | Status |
|---|---|---|
| K-01 | The `NodeCmd` channel is created by itself at the first start, with a random key | Done |
| K-02 | Text sent on the channel is carried out as a command and is not transmitted over LoRa | Done |
| K-03 | Answers and alerts arrive as messages on the same channel, from the sender `node` | Done |
| K-04 | Alerts wait in a queue for the phone and show on the OLED screen while the phone is disconnected | Done |
| K-05 | Commands work regardless of letter case, also with a `/` or `!` prefix | Done |
| K-06 | Commands are accepted only from the owner's connected app, never from the radio | Done |
| K-07 | Commands: `help`, `ping`, `status`, `testalert [s]` | Done |
| K-08 | New functions come as separate modules, without reworking MeshCore files | Done |
| K-09 | `status` shows the version of the module next to the version of MeshCore | Done |
| K-10 | The module notices when its files were compiled for another firmware variant (Bluetooth or USB) than the one they are in, and stays switched off instead of reading MeshCore's data at wrong places | Done; the check itself was not tried on the hardware |
| K-11 | `status` shows how the run before the last restart went: how long it lasted, the least free memory and stack, the number of alerts. A restart resets the counters, so without this a night of work that ended in a restart leaves nothing to look at | Done |
| K-12 | `status` shows what is switched on at the moment, in one line: `LoRa ON, det ON, guard ON` | Done |
| K-13 | `time zone` sets the time zone of the times shown (logs, counters): a fixed offset from UTC, or one with summer time as in the EU (Poland: `time zone eu +1`); stored, UTC by default | Done |

### Stored data

MeshCore saves its contact list by emptying the file and writing it anew, contact by contact; with
a few hundred contacts that takes seconds, and it happens every time a known contact is heard. A
restart at that moment (power cut, firmware upload, reset button) leaves only the first part of the
list. Seen during development: 350 contacts before a series of firmware uploads, about 160 after.

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| D-01 | A restart at any moment of a save of the contacts or of the channels loses nothing that was stored before that save | M | Done | Each file is kept in two copies written in turn; a note outside the file system says which copy is complete and current. Trial: 8 resets spread over a save of 181 contacts, from 0.1 s after its start to just before its end – no contact lost |
| D-02 | The files keep MeshCore's format and the first copy keeps MeshCore's file name, so firmware without the module still reads them; what such firmware wrote in the meantime is noticed and used | M | Done | Returning from other firmware was checked in the PC tests only |
| D-03 | After a restart that cut a save short the module says so once, as an alert | S | Done | `Stored contacts: a restart cut the last save short. The copy from before that save is in use.` |
| D-04 | `status` shows the saves since the start, which copy is current and how long the last save took | S | Done | `saves: contacts 3 (copy b, 3.9 s), channels 0 (copy a)` |
| D-05 | A save does not take noticeably longer than before | S | Done | 3.1–4.7 s with 181 contacts (2.5–4.6 s with 186 before the change); the first save after the update creates the second file and took 5.1 s |

Limits: the changes of the save that was cut short are lost (the list from before it is used). A
full flash image wipes the note about the current copy; MeshCore's own file is then read, which may
be one save behind. A write error that MeshCore itself does not notice is not noticed here either.
MeshCore's settings file (`/prefs.json`) is small and rarely written, and is not kept twice.

The run before the last restart (K-11): five minutes after its start and then every quarter of an
hour the module notes down how long it has run, the least free internal memory and stack so far
and the number of alerts about drones and attacks. The note is one small value in the chip's
settings area; `status` of the next run shows it:

```
last restart: power on
previous run: at least 9h 15m, heap min 47 k, stack min 4332, alerts 0
```

"At least": the run went on for up to a quarter of an hour after its last note. A run shorter
than five minutes leaves no note; the line then tells of the run before it.

## 2. Drone detection

### Purpose

The module detects drones nearby by itself, without the phone, and reports them on the `NodeCmd`
channel. It uses the WiFi and Bluetooth radio built into the board, which the MeshCore app cannot
reach.

### How it works

1. After the command `det on` the module **only listens** to the 2.4 GHz band: WiFi frames on
   channels 1–13 and Bluetooth advertisements. It transmits nothing.
2. In the received frames it looks for **Remote ID**, the "number plate" a drone broadcasts in
   plain text: identifier, position, height, speed and the position of the pilot.
3. It also recognises **WiFi networks typical of drones** (by network name and by maker), which
   catches some older and toy models without Remote ID.
4. When a new drone appears, the module sends an **alert**. If it knows its own position, it gives
   the distance and direction to the drone and to the pilot. Then it sends infrequent updates and a
   note that the drone is gone.
5. All of this also works with the phone disconnected: alerts wait in the queue and show on the
   screen, and the history of detections is available with a command.

### What it detects and what it does not

| Kind of drone | Detected | Why |
|---|---|---|
| With Remote ID broadcast over 2.4 GHz WiFi or Bluetooth 4 | Yes, with the position of the drone and the pilot | An open, standardised signal |
| With Remote ID only in the 5 GHz band | Only with a detector unit (chapter 6) | The Heltec has a 2.4 GHz radio only |
| With Remote ID only over Bluetooth 5 Long Range | Uncertain | Not checked; may conflict with the app's connection |
| Without Remote ID, controlled over WiFi (older DJI, Parrot, toys) | Yes, as a "possible drone", without position | Recognised by network name and maker |
| Without Remote ID, with its own radio link (DJI OcuSync, FPV, ELRS) | No | The WiFi/Bluetooth chip cannot receive this signal |

In the EU, Remote ID has been mandatory since 1 January 2024 for drones of class C1 and above and
in the specific category. Reception was checked only with a test transmitter and with the reference
frames of the OpenDroneID project, not with a real drone.

### Scanning

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| W-01 | Listening to WiFi on channels 1–13 of the 2.4 GHz band, hopping between channels | M | Done | |
| W-02 | Channel 6 is visited more often than the others, because most Remote ID is broadcast there | S | Done | Channel 6 every third step, random dwell time of 90–149 ms |
| W-03 | Listening to Bluetooth 4 advertisements alongside the app's connection | M | Done | |
| W-04 | The module only receives: it sends no WiFi frames and no Bluetooth scan requests | M | Done | |
| W-05 | Scanning does not break the connection with the app: 30 minutes of work without a disconnect, commands answer within 5 s | M | Done | 30-minute trial without a disconnect |
| W-06 | Scanning does not worsen work in the MeshCore network: LoRa messages come and go as before | M | Done | Checked with the scan on and off |
| W-07 | When the module connects to the app over WiFi instead of Bluetooth, the WiFi scan is unavailable and the command says why; the Bluetooth scan keeps working | M | In progress | |
| W-08 | Experiment: receiving Bluetooth 5 Long Range without breaking the connection with the app | C | Planned | |

### Control

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| S-01 | `det on` and `det off` switch detection on and off; the answer confirms the new state | M | Done | |
| S-02 | After a restart detection is off by default, because it is resource-hungry | M | Done | |
| S-03 | `det autostart on/off` decides whether detection starts by itself after a restart; the setting is stored permanently, default `off` | M | Done | |
| S-04 | `det` without arguments shows the state: on or off, autostart, running time, the number of WiFi frames and Bluetooth advertisements examined, the number of objects visible now and the number of alerts | M | Done | |
| S-05 | Economy mode (scanning with pauses) | S | Deferred | Returns together with battery power |
| S-06 | `det wifi on/off` and `det ble on/off` switch off one of the radio sources | C | Done | |
| S-07 | `help` shows the module's commands | M | Done | |
| S-08 | The other settings (update interval, "possible drone" alerts, choice of radio) are stored permanently; `det on` itself is not | M | Done | |
| S-10 | `det ch` shows the number of WiFi frames received on each channel | C | Done | Diagnostics of the hopping |
| S-12 | `status` shows the cause of the last restart; after a restart caused by a voltage drop, a firmware crash or the watchdog the module sends a one-time alert about it | S | Done | The alert was checked by code review only |

### Drones with Remote ID

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| R-01 | Reading Remote ID broadcast as a WiFi Beacon (ASTM F3411 / EN 4709-002) | M | Done | |
| R-02 | Reading Remote ID broadcast as WiFi NAN on channel 6 | M | Done | |
| R-03 | Reading Remote ID broadcast over Bluetooth 4 | M | Done | |
| R-04 | Read from the messages: drone identifier, aircraft type, position, height, speed and course, position of the pilot or of the take-off point, operator identifier | M | Done | |
| R-05 | Frames that are damaged or do not follow the standard are rejected and counted; they never cause an alert | M | Done | |
| R-06 | A drone heard in several ways at once (WiFi and Bluetooth) is one object | S | Done | Joined by identifier. Known limitation: before Bluetooth delivers the identifier, an extra `noID-…` alert may go out; the objects merge afterwards |
| R-07 | Reading the French variant of Remote ID | C | Planned | |
| R-08 | Reading the older, proprietary DJI DroneID broadcast in WiFi frames | C | Planned | |

### Drones without Remote ID – recognised by their WiFi network

The module compares the name and address of every WiFi network it hears with a table of patterns:
the **beginning of the network name** (e.g. `TELLO-`) and the **maker of the transmitter**, that is
the first three bytes of the address assigned to a company in the IEEE registry. A matching network
becomes a "possible drone" object. This also reacts to other devices of these makers and to any
network named like a drone – hence the word "possible".

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| F-01 | A WiFi network matching a known drone pattern (network name or maker) is reported as a "possible drone" | S | Done | DJI, Ryze/Tello, Parrot, Skydio, 3DR, camera toys; without Autel and Yuneec (no reliable patterns) |
| F-02 | Such a detection is clearly told apart from a certain one (Remote ID) in the alert and on the lists | S | Done | |
| F-03 | The patterns are in one source file that is easy to extend | S | Done | `firmware/src/detector/DronePatterns.cpp` |
| F-04 | `det possible on/off` switches alerts of this kind on and off, without affecting Remote ID | S | Done | |
| F-05 | One of the two is enough for a report: a matching network name or a drone maker; the alert says what matched | S | Done | |
| F-06 | A network with a hidden name from a drone maker is reported with its address instead of the name | S | Done | |
| F-07 | A "possible drone" is tracked like a drone: an alert when it appears, updates and a note when it is gone. An update gives the signal strength now and before, and the time of observation | S | Done | There is no position, so the change of signal strength is the only hint whether it is coming closer |
| F-08 | A "possible drone" is on `det list` and in `det log` with a clear mark; `det list <n>` shows the name, address, maker, channel and signal strength | S | Done | |
| F-09 | With the table of 8 objects full, a "possible drone" never pushes out a drone with Remote ID | S | Done | Checked in the PC tests only |
| F-10 | A network with the same address as a drone with Remote ID does not create a second object | S | Done | With different addresses there will be two objects |
| F-11 | The same network is not reported again for 1 minute after it is gone; during that time it is tracked and visible on `det list` | S | Done | A short pause: a detected drone matters more than quiet at the edge of the range |
| F-12 | `det ignore <n>` adds a visible network to the list of ignored ones (up to 8, stored permanently); `det ignore` shows the list, `det ignore clear` empties it | C | Done | For a permanent source of false alerts, e.g. a neighbour's camera from a drone maker |
| F-13 | Names and addresses of networks that match no pattern are neither stored nor sent | M | Done | |
| F-14 | Reading the network name is robust against damaged frames and has PC tests | M | Done | |

Network name patterns (letter case does not matter):

| Beginning of the network name | Description in the alert |
|---|---|
| `TELLO-` | DJI Tello |
| `RMTT-` | DJI RoboMaster TT |
| `Spark-` | DJI Spark |
| `Mavic-`, `Mavic_`, `DJI-MAVIC3`, `DJI-MINI3-Pro-` | DJI Mavic / Mini |
| `Phantom3_` | DJI Phantom 3 |
| `BebopDrone`, `Bebop2` | Parrot Bebop |
| `Anafi-` | Parrot Anafi |
| `ardrone_`, `ardrone2_` | Parrot AR.Drone |
| `SkyController` | Parrot (pilot) |
| `SoloLink_` | 3DR Solo |
| `FPV_WIFI_`, `YD-UFO-`, `YD_UFO_`, `XBM-720P-`, `Propel Sky Rider`, `Propel HD Video Drone`, `Sky Rider Vox-`, `360 Flight-`, `360-L Flight-` | camera toy (`toy drone`) |

Makers recognised by address (IEEE registry as of 2026-12-02): SZ DJI Technology (10 prefixes,
without the companies for cameras and gimbals), Parrot SA (5), Skydio (1). Sources of the patterns:
makers' manuals, the configuration of the Kismet program, the IEEE registry.

### Alerts and lists

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| A-01 | A new drone causes an immediate alert on the `NodeCmd` channel; with the phone disconnected the alert is also on the OLED screen | M | Done | |
| A-02 | The alert contains: kind of detection, identifier, signal strength, position and height of the drone and position of the pilot, as far as the drone broadcasts them | M | Done | Pilot or take-off point, depending on what the drone broadcasts |
| A-03 | When the module knows its own position, the alert gives the distance and direction to the drone and to the pilot; the direction as a compass point and a bearing in degrees | M | Done | On the module, at a distance of over 20 km: agrees with an independent calculation to 0.1 km; no trial at close range |
| A-04 | The module's own position comes from GPS, and without it from the position set in the app | M | Done | Checked with the position set in the app; the GPS path was not checked separately |
| A-05 | While the drone is visible, an update comes at most once every 60 s; `det update <seconds>` changes the interval, `det update off` switches updates off | M | Done | Range 10–3600 s; the setting is stored permanently |
| A-06 | After 90 s without a signal a note comes that the drone is gone, with the time of observation and the smallest distance | S | Done | |
| A-07 | `det list` shows the objects visible now; `det list <n>` all the data of one object | M | Done | |
| A-08 | `det log` shows the past detections with their date and time, also from the time the phone was disconnected | M | Done | Since version 0.10.0 on the mechanism of `guard log` (G-33), with a room of its own: `det log` – the newest 5 and the number of older ones, `det log <n>` – the newest n (up to 50; `det log all` – 50), `det log <day>` – one day (`2026-12-16`, `12-16`, `today`, `yesterday`), `det log clear`. Logged: the first alert about every drone and possible drone (the whole alert, dated to its first frame, also when the limit on alerts held the alert back), the note that it is gone (dated to its last frame), a drone still heard when detection stops (`(not followed further: det off)`, or when the work moves to the other board, or possible drones are switched off), a possible drone that turned out to be a drone with Remote ID, an ignored one, `det on`/`det off` and every start of the detector. The updates every 60 s are not logged. Tried with the test transmitter: the alert and the `lost` note in the log, the entries kept across a restart |
| A-09 | The module tracks up to 8 objects at once; when there are more, the weakest one drops out and the omissions are counted | M | Done | Checked in the PC tests only |
| A-10 | At most 6 alerts per minute in total, so as not to clog the message queue for the phone | M | Done | The limit is shared with attack detection |
| A-11 | Alerts can also be passed on over LoRa to a chosen private channel, so that a sensor left in the field notifies other nodes | S | Deferred | |
| A-12 | The detection log survives a restart and a loss of power | S | Done | Up to 512 kB in 8 files of 64 kB of its own (`/dlog0`…), apart from the guard's: about 3000 drone alerts. When full, the oldest eighth goes; an alert at 95% (`Detect log 95% full …`). Every entry has a checksum; written 2 s after an event, at most once every 30 s. Kept by the Heltec for the detector of either board: the unit sends its entries over the link. Times in the zone of `time zone` (K-13); an entry from a time without the clock is dated from another entry of the same run, or shows the time since the start. Up to version 0.9.0 the log held the latest 20 detections in the detector's settings record; that place stays (the record keeps its size) and is wiped at the first start of 0.10.0: the new log starts empty |
| A-13 | The counters of `det` (frames, advertisements, Remote ID frames, alerts, time spent detecting) survive a restart, a loss of power of the whole detector and the work moving between the Heltec and the unit; only `det stats reset` sets them to zero. `det` shows since when they count and the time spent detecting; `det stats` shows the totals also while detection is off | S | Done | One record with a checksum for the counters of `det` and `guard`, apart from the settings. Written every 5 minutes while detecting and when detection stops or moves to the other board; the unit sends its counters to the Heltec every 10 s, and the Heltec stores them every 5 minutes and when the unit is gone. Lost at most: the last 10 s with the unit, the last 5 minutes with the power of the whole detector. A count begun while the clock was not set gets its start once the clock is set; one begun in an earlier run without the clock is dated by the time spent detecting (`counting since before …`). Times are shown in the zone of `time zone` (K-13). The rates (`/s`) and `networks heard` of `guard` are of the current run. Tried on the wired boards: the counters went on across a restart of the unit and a restart of the Heltec |

Examples:

```
node: DRONE 1581F5FJD239N00A (RID WiFi+BLE) rssi -71
drone 52.22970,21.01220 height 84 m, 6.0 m/s
310 m NE (42°) of you | pilot 450 m N (355°)
```

```
node: DRONE 1581F5FJD239N00A: 180 m E (93°), height 60 m, rssi -64
```

```
node: DRONE 1581F5FJD239N00A lost after 4m 10s, closest 120 m
```

```
node: POSSIBLE DRONE: WiFi "TELLO-5A3F21" (DJI Tello) rssi -58
node: POSSIBLE DRONE: hidden WiFi 60:60:1F:12:34:56 (maker DJI) rssi -70
node: POSSIBLE DRONE "TELLO-5A3F21": rssi -52 (was -58), 2m 05s
```

The direction is given in two ways: a compass point and a bearing in degrees (0° = north,
clockwise). On the OLED screen `deg` stands in place of the ° sign. Without a known position of the
module the alert gives only the coordinates of the drone and the pilot.

### General requirements

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| N-01 | Privacy: the module neither stores nor sends data of devices that are not a detection; only counters remain of the rest of the traffic | M | Done | |
| N-02 | A drone broadcasting Remote ID within range is reported within 15 s | M | Done | At close range: 7.8 s at the slowest in 25 trials; the range is not measured |
| N-03 | With the scan on, free internal memory does not fall below 40 kB (readable with the `status` command) | M | Done | In the Bluetooth version 51 kB at the lowest; with the detector unit 39 kB in one night of version 0.7.0, hence MeshCore's queue of unread messages in external RAM from 0.8.0: 88 kB free, 82 kB at the lowest with the phone connecting |
| N-04 | With detection off, the WiFi radio is off and the module behaves like the ordinary firmware | M | Done | |
| N-06 | The Remote ID decoder does not depend on the hardware and has PC tests on reference frames | M | Done | |
| N-07 | `det selftest` passes reference frames through the whole path, from the decoder to the alert, without using the radio | S | Done | |
| N-08 | The module is in separate files, and the changes in MeshCore files are short hooks under `#ifdef` | M | Done | 49 lines in four files |
| N-09 | Reception is checked over the air with a test transmitter | M | Done | WiFi Beacon, NAN, Bluetooth 4 and a drone's network; without a real drone |

### Known limitations

- Without a detector unit the 2.4 GHz band only: a drone broadcasting Remote ID only in 5 GHz is
  invisible then. One that uses its own radio link is invisible either way. With a unit, a 5 GHz
  channel other than 149 is visited for a tenth of a second about every 4 s: a drone sending
  there five times a second was reported after 7 s at the median and after 36 s at the slowest
  of 16 trials.
- The range has not been measured in the field; the board's 2.4 GHz antenna is small.
- Remote ID data is declared by the drone itself and can be forged; the alert also gives the signal
  strength.
- The radio hops between channels: channel 6 is listened to for about a third of the time, each of
  the others for about 6 %.

## 3. WiFi attack detection

### Purpose

The module recognises typical attacks on WiFi networks within range by itself, without the phone,
and reports them on the `NodeCmd` channel, as it does drones. It uses the same listening as drone
detection and still transmits nothing.

### How it works

1. After the command `guard on` the module counts and analyses the WiFi management frames it
   receives anyway on channels 1–13.
2. It looks for patterns of attacks in them. The counting happens where the frames arrive from the
   radio, so a flood of thousands of frames neither takes up memory nor disturbs drone detection.
3. When it recognises an attack, it sends an **alert**: what is happening, which network it
   concerns, on which channel and with what signal strength. It reminds of an attack that goes on
   every 5 minutes, and after 30 s of quiet it sends a summary.
4. It works together with drone detection and independently of it: the radio listens while at least
   one of the two functions is on.

### What it detects and what it does not

| Attack | Detected | Notes |
|---|---|---|
| Forced disconnection of devices (deauthentication, disassociation) | Yes | The most common attack; also the opening move of capturing a password |
| Flood of fake networks (beacon flood) | Yes | Dozens of new networks within seconds, or many networks sent by one transmitter |
| Impersonating a chosen network (evil twin) | Yes | For up to 4 networks on the watch list: the name from an unknown transmitter, a known transmitter with weaker protection, a copy of a known transmitter's address next to the original |
| A transmitter answering to every network name asked for (karma) | Yes | One address under many network names; it is visible only while it has somebody to answer |
| Known attack tools by what they leave in their frames | Yes | A Pwnagotchi nearby, a tool's own network under its default name, a few fake networks of a tool, and a hint in the other alerts. Patterns from the tools' source code |
| Attacks on networks in the 5 GHz band | Only with a detector unit (chapter 6) | The Heltec's radio is 2.4 GHz only |
| Eavesdropping and other passive attacks | No | They transmit nothing |
| WPS cracking, attacks in data frames | No | The module analyses management frames only |
| Jamming with a signal that is not WiFi | No | It does not show as frames |

### Control

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| G-01 | `guard on` / `guard off` switches attack detection on and off; `guard` shows the state and counters | M | Done | `guard list` shows the attacks going on now |
| G-02 | `guard autostart on/off`: start after a restart, the setting is stored permanently | M | Done | |
| G-03 | Every kind of detection can be switched off separately, the setting is stored permanently | S | Planned | For false alarms in a given environment |
| G-04 | Works independently of drone detection: the radio listens while at least one of the functions is on; switching one off does not stop the other | M | Done | |

### Attacks recognised

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| G-10 | A series of forced disconnections concerning one network: an alert once a threshold of frames is passed within a short time | M | Done | Threshold: 10 frames heard within 5–10 s; 30 frames spread over many networks give a "many networks" alert. Repetitions of the same frame (same sequence number and retry flag) do not count towards the threshold |
| G-11 | A disconnection addressed to all devices of a network at once is reported at a lower threshold | M | Done | Threshold: 4 frames within 5–10 s |
| G-12 | Flood of fake networks: an alert when unusually many new networks appear within a short time | M | Done | Threshold: 20 new networks within 5–10 s, after 30 s of learning the surroundings |
| G-13 | Impersonating a watched network: the same name from an unknown transmitter address, or with weaker protection than remembered | M | Done | An alert from the first such frame, saying how the twin is protected compared with the real network. Each sign is reported and ends by itself. Protection is read from beacons and probe responses: open, WEP, WPA, WPA2, WPA3 (mixed WPA2/WPA3 counts as WPA2, "enhanced open" as open) |
| G-14 | A transmitter answering with many different network names (karma): an alert when one transmitter address gives at least 4 different network names within 60 s | S | Done | Beacons and probe responses are counted; a hidden name does not count. Works from the first second. The attack goes on while the address keeps changing its name. The alert says `karma` |
| G-15 | Flood of login attempts at one network | C | Planned | |
| G-16 | Known attack tools are recognised by what they leave in their frames; the patterns are in one source file that is easy to extend | S | Done | `firmware/src/guard/ToolPatterns.cpp`, with the source of every pattern. Tools: Pwnagotchi, ESP32 Marauder, ESP8266 Deauther, aireplay-ng, bettercap, and the default network names of four more |
| G-16a | A tool that shows itself is reported at once: a Pwnagotchi announcing itself, or a network under the name a tool gives the network it sets up for its own use | S | Done | Mentioned again every 30 minutes while it stays, and when it has not been heard for 3 minutes. Up to 4 at a time |
| G-16b | The alerts about disconnections and about floods of networks say which known tool the frames look like | S | Done | `…, reason 2, like ESP32 Marauder`. Only a hint: it says what the frames look like, not who sends them |
| G-17 | Flood of Bluetooth advertisements that cause pairing pop-ups | C | Planned | |
| G-18 | Many networks from one transmitter: an alert when at least 10 different networks heard within about 10 s carry the same clock in their beacons | S | Done | Works from the first second, also for a flood already going on when `guard` is switched on and for lists shorter than 20 networks. The alert says `from one transmitter` |
| G-19 | A few fake networks, too few for the flood rules: an alert when at least 3 networks announce themselves with a running number that stands still, or at least 3 names of one list of a known tool are heard, within 15 s | S | Done | Reported after 5 s, in which a real flood is reported by the flood rules instead. Goes on while 2 of them are heard |

### Watched networks

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| G-20 | `guard scan` shows the networks heard now: name, channel, signal strength, protection, number of transmitters | M | Done | The list comes after 10 s as an ordinary message: the 16 strongest networks. Names of other people's networks are shown only on this command and kept in memory until the next scan, never stored |
| G-21 | `guard watch <n>` adds a network from that list to the watched ones, together with all its transmitters heard at that moment; `guard watch` shows the list, `guard unwatch <n>` removes one | M | Done | Up to 4 networks, up to 8 transmitters each (a router and its repeaters). Watching a network that is on the list already takes it in anew |
| G-22 | The watch list is remembered and survives a restart and a loss of power | M | Done | In the same protected record as the settings of `guard`; a record written by version 0.3.0 is read as an empty list. Checked on the module by a restart; a loss of power during a save in the PC tests of the record |
| G-23 | Impersonating with a copied address: a watched transmitter heard with two different clocks in turns | S | Done | Every transmitter writes its own clock into its announcements (see G-18); a copy of its address has another. An alert after 3 returns to a clock heard before, each within 30 s of the one before. A router that restarts takes on new clocks and never goes back to the old one: it is not reported as a copy, also when it comes up with several new clocks within seconds (seen on 2026-12-16 at night, taken for a copy before version 0.8.0) |
| G-47 | A restart of a watched network is told as news, not as an attack | S | Done | A watched transmitter with a new clock that starts below 10 minutes was just switched on. One plain message per network (no alert: no screen, no buzzer), 10 s after the first of its transmitters came back and not again for 10 minutes: `WIFI: watched network "Home" restarted (2 transmitters started anew, … among them)` |
| G-24 | `guard learn <n>`: a watched network is taken in anew – the transmitters heard during the next 10 s and their protection replace what was remembered | S | Done | After adding a repeater or replacing the router, so that the alert does not come back. A network that is not heard keeps what was remembered |

### Alerts and the log

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| G-30 | The alert says: kind of attack, name and address of the network, channel, number of frames, signal strength | M | Done | The name and the channel are what the network announces in its beacons, when it was heard; a hidden or unheard network is given by its address and the channel its frames were heard loudest on. A name is shortened to 24 characters so that the alert stays one message. With a detector unit the board whose radio heard the network tells the other one. For disconnections it also gives the direction of the frames (`from the network`, `from devices`, `both ways`) and the reason code |
| G-31 | After the attack stops a summary comes: duration, total number of frames, strongest signal | M | Done | After 30 s of quiet; for disconnect frames after 10 minutes (G-46) |
| G-46 | Disconnect frames about one network that come in bursts with pauses are one attack: one alert at its start, reminders while it goes on, one summary with the number of bursts | M | Done | A burst within 10 minutes of the one before belongs to the attack; the summary comes after 10 minutes of quiet ("lasted 1h 15m in 92 bursts"). Seen on 2026-12-14: a router sent a device off every 50 s for 76 minutes, 184 alerts; on the bench with 4 bursts: one alert and one summary |
| G-32 | An attack that goes on does not bury the user in alerts: a reminder every 5 minutes (a tool nearby: every 30 minutes); a shared limit of 6 alerts per minute with drone detection | M | Done | The reminders were checked in the PC tests only |
| G-33 | `guard log` shows the latest events; the log survives a restart and a loss of power | S | Done | Logged: the beginning and the end of every attack and of every tool nearby, dated to its first and its last frame; an attack still going on when the guard stops (`guard off`, the work moving to the other board) with `not followed further (<why>)`; restarts of watched networks; `guard on`/`guard off` and every start of the detector. The text is that of the alert. Kept by the Heltec for the guard of either board: the unit sends its events over the link and keeps them until the Heltec has them (up to 32, also across a lost session). Up to 512 kB in 8 files of 64 kB, about 4000 entries; when they are full the oldest file is removed. Every entry has a checksum; damaged bytes are skipped when the files are read. Written 2 s after an event, at most once every 30 s. `guard log` – the newest 5 and the number of older ones, `guard log <n>` – the newest n (up to 50), `guard log <day>` – one day (`2026-12-16`, `12-16`, `today`, `yesterday`), `guard log clear`. Times in the zone of `time zone` (K-13); an entry from a time without the clock is dated from another entry of the same run, or shows the time since the start. Tried on the wired boards with the test transmitter: the beginning and the summary of a flood of disconnect frames from the unit, entries kept across a restart of the Heltec |
| G-48 | The counters of `guard` (disconnect frames, repetitions, attacks, alerts, time spent watching) survive like those of `det` (A-13); only `guard stats reset` sets them to zero | S | Done | `guard` shows since when they count, the time spent watching and the number of attacks; `guard stats` the totals also while the guard is off |
| G-49 | When the guard's log reaches 95% of its room, the user gets an alert | S | Done | `Guard log 95% full (486 of 512 kB): the oldest entries will be removed to make room ('guard log clear' empties it)`. Once; again after the oldest file was removed and the log filled up anew (about every 300 entries once it is full). PC tests only |
| G-34 | The alert shows on the OLED screen like drone alerts | M | Done | |

Examples:

```
node: WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 14 frames in 2 s, both ways, reason 7, rssi -48
node: WIFI ATTACK over: deauth flood on 02:47:55:41:52:44 ch 6, lasted 11s, 80 frames, from the network, reason 7, strongest rssi -50
node: WIFI ATTACK: network flood, 28 new networks in 3 s, mostly ch 11, rssi -40, e.g. "TEST-FLOOD-026"
node: WIFI ATTACK over: network flood, lasted 24s, 60 networks, mostly ch 11, strongest rssi -39
node: WIFI ATTACK: network flood, 12 networks from one transmitter, ch 11, rssi -36, e.g. "TEST-FLOOD-003"
node: WIFI ATTACK over: network flood, lasted 29s, 60 networks from one transmitter, ch 6, strongest rssi -48
node: WIFI ATTACK: karma, 02:47:55:43:00:01 gives 5 network names, ch 6, rssi -52, e.g. "TEST-KARMA-05", "TEST-KARMA-04"
node: WIFI ATTACK over: karma, 02:47:55:43:00:01, lasted 17s, 12 network names, ch 6, strongest rssi -50
node: WIFI TOOL: Pwnagotchi nearby, name "TEST-HELTEC", ch 6, rssi -34
node: WIFI TOOL: network "pwned" 02:47:55:44:00:01 ch 1, rssi -36, the default name of ESP8266 Deauther
node: WIFI TOOL gone: Pwnagotchi "TEST-HELTEC", seen for 14s, strongest rssi -34
node: WIFI ATTACK: fake networks, like ESP32 Marauder ("rick roll" list), 8 networks, ch 1, rssi -36, e.g. "08 and hurt you"
node: WIFI ATTACK: fake networks from a tool (frames numbered alike), 5 networks, ch 2, rssi -35, e.g. "TEST-FLOOD-003"
node: WIFI ATTACK: network flood, 15 networks from one transmitter, like ESP32 Marauder, ch 11, rssi -33, e.g. "TEST-FLOOD-052"
node: WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 18 frames in 3 s, both ways, reason 7, like aireplay-ng, rssi -34
node: WIFI ATTACK: evil twin of "TEST-WATCH": unknown transmitter 02:47:55:45:00:01 ch 6, rssi -34, open (yours: WPA2)
node: WIFI ATTACK: evil twin of "TEST-WATCH": unknown transmitter 02:47:55:45:00:01 ch 6, rssi -34, WPA2 like yours
node: WIFI ATTACK: evil twin of "TEST-WATCH": its transmitter 02:47:55:41:52:44 ch 6, rssi -34, is now open instead of WPA2
node: WIFI ATTACK: evil twin of "TEST-WATCH": copy of its transmitter 02:47:55:41:52:44 ch 2 (two clocks), rssi -35
node: WIFI ATTACK over: evil twin of "TEST-WATCH", lasted 28s, copy of transmitter 02:47:55:41:52:44 ch 2, strongest rssi -33
```

Watching a network (G-20…G-24):

```
> guard scan
node: Scanning for 10 s: the list follows
node: 1. "TEST-WATCH" ch 6, -34, WPA2
      2. "Cafe" ch 11, -50, WPA2, 2 transmitters
      3. "Guest" ch 2, -63, open
      guard watch <number> to watch one
> guard watch 1
node: Watching "TEST-WATCH": WPA2, 1 transmitter
> guard learn 1
node: Learning "TEST-WATCH" anew: listening for 10 s
node: Learned "TEST-WATCH": WPA2, 2 transmitters
```

How one transmitter is recognised (G-18): every beacon of a network carries the clock of its
transmitter. Independent access points each have their own clock, while one device pretending to be
many networks has a single shared one – on ESP32 chips, on which many such tools run, the clock is
written by the chip itself, whatever the program prepared. Measured: the networks of one
transmitter agree to the microsecond; the closest real networks differed by 8 ms. `guard` shows in
its state how many networks at most share one clock now (`most sharing a clock: 3`).

How a twin of a watched network is recognised (G-13, G-23). For a watched network the module
remembers its name, the addresses of its transmitters and its protection. Every announcement under
that name is compared with it, where the frames arrive from the radio. A twin set up next to the
real network has to differ in something: its address is not among the remembered ones (the usual
case), or it copies the address but announces the network as open (nobody but the owner knows the
password), or it copies everything – then the address is heard with two clocks in turns, the
router's and the copy's. Each of the three signs is followed by itself: it gets its own alert, its
own reminder and its own summary when it stops. `guard` shows the number of watched networks.

How karma is recognised (G-14): devices look for networks they know by calling them by name. An
ordinary access point answers only to its own name. A "karma" transmitter answers to every name, so
that the device connects to it by itself – so answers with one name after another come from a
single address. Measured in ordinary surroundings (5 minutes, 7 transmitters, 185 answers): every
transmitter gave exactly one name. Probe responses also enter the table of networks and the
recognition of one transmitter (G-18), so a karma that changes its address with every name is
reported as a flood of networks from one transmitter.

How known tools are recognised (G-16, G-19). Every frame carries a running number that its
transmitter counts up. Tools that send a prepared frame again and again leave the number of their
template in all of them: a network whose announcements keep one number is not a network but such a
tool, whichever it is, and a known number tells which. The patterns were taken from the tools'
published source code on 2026-12-04:

| Tool | What gives it away | Used for |
|---|---|---|
| Pwnagotchi | announces itself with beacons from the fixed address `de:ad:be:ef:de:ad`, without a network name, with a description of itself | `WIFI TOOL: Pwnagotchi nearby`, with the name the unit gives itself |
| ESP32 Marauder (also on the WiFi board of a Flipper Zero) | fake networks with the running number always 1740; disconnections with the number always 4095; the name lists "rick roll" (8 names) and "funny" (12) | hint in flood alerts; fake networks below the flood thresholds |
| ESP8266 Deauther | every deauthentication followed by a disassociation, reason code 1 | hint in disconnection alerts |
| aireplay-ng (also behind airgeddon, wifite) | deauthentications with reason code 7, in the name of the network and of the device in turn, or to all devices | hint |
| bettercap (the engine of a Pwnagotchi) | the same with reason code 6 | hint |
| Default names of the tools' own networks | `pwned` (ESP8266 Deauther), `MarauderOTA` (ESP32 Marauder), `ManagementAP` (ESP32 Wi-Fi Penetration Tool), `GhostNet` (Ghost ESP), `BruceNet` (Bruce), `NEMO Free WiFi` (M5 NEMO) | `WIFI TOOL: network "…"` |

A name of the "funny" list alone (e.g. `FBI Surveillance Van 4`) is also a popular real network
name: one or two of them cause nothing.

### General requirements

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| G-40 | The module only receives, also when detecting attacks | M | Done | |
| G-41 | A flood of frames does not worsen drone detection | M | Done | Trial: 300 frames/s on channel 6 together with the test drone – both alerts, the queue of drone frames at most 5 of 256 |
| G-42 | Tables in external memory; free internal memory in the Bluetooth version does not fall below 40 kB | M | Done | The table of 1024 networks takes 16 kB of external memory. Version 0.4.0 fell to 35 kB (Bluetooth version, both detections on, app connected): every function had added objects in internal memory, 14.7 kB above MeshCore alone. Since 0.4.1 the modules and the guard's counters live in external memory, 2.3 kB above MeshCore alone. Reading of 0.4.1, Bluetooth version with the app connected: 53 kB free, 47 kB at the lowest |
| G-43 | Logic independent of the hardware, with PC tests, including a test with random data | M | In progress | Grows with each further kind of attack. The random test also scans, watches, learns and feeds announcements of watched names from known and unknown transmitters |
| G-45 | After a disconnect frame the radio stays on its channel long enough for a flood to show itself, and nobody can use that to keep it on one channel | M | Done | The first deauthentication or disassociation frame holds the radio where it is for 2 s; after a hold it hops as usual for 20 s whatever arrives (at worst a tenth of its time is spent held); further frames do not lengthen a hold. On the Heltec and on the detector unit. Tried with 25 frames a second on channel 36, which the unit visits for a tenth of a second every 4 s: an alert in 8 of 8 trials, median 3.0 s, longest 3.5 s (without the hold: none within 45 s in 6 trials). A flood that begins during the 20 s after a hold: 8 of 8, about 9 s. Channels 6, 149 and 11: 12 of 12, 12 of 12 and 8 of 8, medians 1.5 s, 1.8 s and 3.8 s |
| G-44 | False-alarm trial: a night of work in ordinary surroundings without alerts, or with alerts that can be explained | M | Done | Two nights. The first, before the repetition rule of G-10: one alert about disconnections, explained and fixed. The second, version 0.4.1 with drone detection, the guard and two watched networks: no alert. Longer trials and other surroundings remain to be seen |

### Known limitations

- The radio hops between channels, so it hears part of the frames: a continuous attack is noticed
  within a few seconds (the first disconnect frame makes the radio stay on its channel for 2 s,
  G-45), single infrequent frames may slip by. The channel given in the alert is the
  channel of the loudest reception and at close range may be off by one.
- It cannot tell where the attacker is – there is only the signal strength.
- A router may disconnect a device by itself with a few frames; the thresholds are chosen not to
  report that, but a false alert is possible.
- The flood of fake networks recognised by the number of new networks (G-12): on the move through a
  town new networks appear all the time and the threshold may be passed without an attack; a flood
  from a fixed list that was already going on when `guard` was switched on is taken for the
  surroundings; a fixed list shorter than 20 networks does not pass the threshold. Recognition by
  the shared clock (G-18) has none of these limitations, but it was checked only for a transmitter
  on an ESP32; for tools on other hardware G-12 remains.
- G-18: an access point announcing 10 or more networks from one radio would be reported as a flood;
  a tool that writes a different, running clock into every fake network is not recognised this way.
- G-14: a "karma" transmitter speaks only when some device nearby is looking for networks, and the
  radio hopping between channels hears part of its answers – an alert needs four different names
  heard within a minute, so with little traffic an attack may go unnoticed. One such address is
  reported at a time (the next one after the first has ended), six are followed. An access point
  that gives four or more network names under one address would be reported as karma.
- G-16, G-19: the patterns come from the tools' source code and were tried only with the test
  transmitter, which was built from the same sources; none of the tools was at hand. Another version
  of a tool, or one changed by its user, may send differently: then the hint is missing, while the
  alerts about floods (G-10…G-18) do not depend on the patterns. Whether the ESP8266 leaves the
  running number of the Deauther's frames at zero is not known; its hint does not rely on it.
  A default network name can be changed with one setting, and anybody can name a network `pwned`.
  A Pwnagotchi hops through the channels as the module does: it may take a while until one of its
  announcements is heard.
- G-13, G-23: only networks on the watch list are compared, and without a detector unit only in
  the 2.4 GHz band – a twin on 5 GHz is not heard then. A twin that copies the name, the address and the protection of a network
  whose real transmitter is not within hearing (switched off, or far away) has one clock and is not
  recognised. Two clocks need both transmitters to be heard in turns, at least 3 returns within
  30 s each: it was checked with an access point from a computer and the copy next to it, not at the
  edge of the range. A router that changes its own address or lowers its protection (a guest
  mode, a firmware update) is reported until `guard learn`. A network with more than 8 transmitters
  within hearing keeps the 8 loudest; the others would be reported as unknown. A hidden network
  cannot be watched: it has no name to compare. `guard watch` and `guard learn` take in whatever
  announces the name at that moment, a twin included: they are for a moment without an alert.
- G-20: a scan lasts 10 s on hopping channels: a weak or rarely announcing network may be missing
  from the list or show fewer transmitters than it has; then `guard scan` again, or `guard learn`
  later. The protection shown is what the network announces, not a test of it.
- Checked only with the test transmitter, not with real attack tools.

## 4. Battery power (planned)

The device is meant to be portable: the battery is the basis and a solar panel only an addition.
The board has a battery connector and a charger of about 0.5 A, but no protection of the cell and
no cut-off at low voltage. The current drawn was measured (below): about 150 mA with detection
on, of which the GNSS module takes 24 mA and the LoRa radio in reception 15 mA.

| ID | Requirement | Prio | Status |
|---|---|---|---|
| Z-01 | At least 24 h of continuous work with detection on from one charge, also at −10 °C and after two years of battery use | M | Planned |
| Z-02 | The current drawn is measured in the modes: detection on, off, with and without GNSS, with and without the screen; the battery capacity follows from the result | M | Done (tables below), from the USB port; the measurement at the battery connector waits for the battery circuit |
| Z-03 | The battery has its own protection: short circuit, overcurrent, over-discharge and overcharge | M | Planned |
| Z-04 | Running flat does not end in a loop of restarts or in lost data: below a voltage threshold the module shuts down properly and does not come up until the voltage is back above a higher threshold | M | Planned |
| Z-05 | Before shutting down the module saves the log and sends an alert about the low battery; it warns earlier at two levels | M | Planned |
| Z-06 | `status` shows the state of the battery: voltage, estimated percentage and estimated remaining time of work | S | Planned |
| Z-07 | The device works normally while charging | M | Planned |
| Z-08 | Charging from USB-C with a charger built into the device (a ready-made module); a full charge in about 8 h | M | Planned |
| Z-09 | A solar panel with a USB output can top up the device in the field; it is not counted towards Z-01 | C | Planned |
| Z-10 | The battery is not charged below 0 °C: a hardware lock with a temperature sensor on the battery | M | Planned |
| Z-11 | The device can be switched off so that it does not drain the battery in storage | S | Planned |
| Z-12 | A loss and return of power lose no data: the log, the settings and the ignore list remain | M | Planned |

Z-12 is already met for the drone detection data (checked by disconnecting the power) and for the
contacts and channels (D-01, checked with resets over USB).

### Current drawn

Measured with a USB meter between a USB port of a PC and the board's USB port (5.06 V, about 100
samples a second, averages over 3 minutes or more), Heltec V4.3 with a GNSS module, Bluetooth
firmware, LoRa power set to 22 dBm. The figures include the losses of the board's own voltage
converter; from a battery the current is different, the power about the same.

| State | Current |
|---|---|
| MeshCore companion alone, phone disconnected | 109 mA |
| the same, phone connected | 105 mA |
| `det on` | 148 mA |
| `det on`, `guard on` | 149 mA |
| `det on`, `guard on`, phone connected | 146 mA |
| companion alone, GNSS off | 85 mA |
| `det on`, `guard on`, GNSS off | 123 mA |
| `det on`, `guard on`, GNSS off, LoRa off | 108 mA |

| Part | Current |
|---|---|
| Detection (WiFi and Bluetooth listening all the time) | 39 mA |
| Guard on top of detection | 1 mA |
| GNSS module | 24 mA |
| LoRa radio and its amplifiers in reception | 15 mA |
| Screen lit (about 15 s after a key press or a message) | 5 mA |
| LoRa transmission at 22 dBm | 565–570 mA for the 0.5 s of a message, 0.06 mAh each |

With the phone disconnected the board advertises itself over Bluetooth, which shows as brief
rises to 140–200 mA; they stop when the phone connects.

These tables are of version 0.6.0. Since the Bluetooth radio sleeps between its events (B-01) a
board that does not listen itself draws less: 67.5 mA with GNSS off on a board whose detection
ran on a detector unit, where 122 mA were measured in the same arrangement before. With `det`
or `guard` on nothing changed. The states without detection were not measured again on a board
without a detector unit.

GNSS is switched off in the MeshCore app, in the module's settings; this module adds no command
for it.

With a detector unit (chapter 6), both boards on the meter, Bluetooth firmware, GNSS off, phone
disconnected, averages over 3 minutes:

| State | Current |
|---|---|
| Heltec and unit, `det` and `guard` on | 205 mA |
| of that the Heltec: MeshCore, LoRa, Bluetooth for the phone, the WiFi receiver for the unit | 124.5 mA |
| of that the unit: WiFi in the 5 GHz band and Bluetooth (the difference) | 80.5 mA |
| the unit asleep (`det off`, `guard off`), on its own board | 2.6 mA |
| the Heltec while its radio does not listen (unit asleep, or the unit listening in both bands by itself) | 67.5 mA |

The Heltec's radio as the unit's receiver for 2.4 GHz costs 57 mA on the Heltec and 65 mA for the
two boards (140 mA before it, with one radio for both bands): the price of hearing every band
more of the time (C-03a). By the project's simple estimate (capacity at the 5 V side: 8.4 Ah with
new cells, 5.0 Ah at −10 °C after two years) 205 mA mean about 41 h and about 24 h; with the GNSS
module on (24 mA more, not measured together) about 37 h and about 22 h, which is below Z-01.

### LoRa switched off

The detector is first of all there to detect. When the communicator is not needed, the LoRa radio
can be put to sleep, which lengthens the time of work on a battery.

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| L-01 | `lora off` puts the LoRa radio and its amplifiers to sleep; the phone connection, the command channel, `det` and `guard` work as before | M | Done | |
| L-02 | `lora on` brings reception and transmission back without a restart of the board | M | Done | Tried with a second node: a message each way after `lora on`, also after a start with LoRa off; the transmission draws the same current as before |
| L-03 | `lora` shows the state: on or off, since when, autostart, how many messages and requests were refused | M | Done | |
| L-04 | `lora autostart on\|off` decides what holds after a restart; LoRa starts by default | M | Done | |
| L-05 | A message sent from the app while LoRa is off is not kept for later: the app gets an error at once, and a notice comes on the command channel | M | Done | The app shows that the message could not be sent. The notice `LoRa is OFF: message NOT sent. 'lora on' switches LoRa on` comes on the command channel, not on the channel the message was meant for; at most one every 10 s, several refusals in one |
| L-06 | Packets that MeshCore sends by itself (advertisements, acknowledgements) are dropped while LoRa is off, without messages and without errors | M | Done | `lora` shows their number |
| L-07 | `status` shows that LoRa is off in place of the radio figures; after a restart one message tells the state of LoRa, as `det` and `guard` tell theirs | S | Done | `LoRa started after reboot`, or `LoRa is OFF (lora autostart off): no mesh traffic. 'lora on' switches it on` |
| L-08 | At least 12 mA less than with LoRa on, measured | M | Done | 15 mA: 122.8 mA with LoRa on, 107.8 mA with LoRa off (Bluetooth firmware, `det` and `guard` on, GNSS off, phone disconnected, 3 minutes each) |
| L-09 | No changes in MeshCore's core files; the project's patch grows by a few lines in the files it already changes or in the board's variant file | M | Done | nine lines; the radio object of the Heltec V4 variant becomes a subclass with a switch |

Limits: while LoRa is off nothing is received, so messages sent to the module meanwhile are lost
to it (the mesh does not store them). A packet that is on its way out when `lora off` arrives is
let out first (up to 5 s). New radio settings from the app reach the sleeping radio and hold when
it is switched on.

### Bluetooth radio asleep

The Bluetooth controller of the ESP32-S3 keeps the radio powered all the time unless it is started
with its sleep switched on, and the Arduino libraries start it without. That costs about 55 mA
for nothing whenever the board does not listen for WiFi or Bluetooth itself: with a detector unit
doing the detection, or with detection switched off.

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| B-01 | The Bluetooth controller is started with its sleep switched on: the radio is powered only for what Bluetooth has to send or receive (advertising, the connection to the phone) | M | Done | The module starts the controller before MeshCore's Bluetooth code, which leaves a running controller as it is. Heltec with a detector unit, GNSS off, 3 minutes each: phone disconnected 67.5 mA (before: 122 mA), phone connected and idle 61–62 mA (before: 120 mA); Heltec and unit together 140.4 mA (before: 198.2 mA) |
| B-02 | While the board itself listens for Bluetooth (detection without a unit) the controller is kept awake, as before the change | M | Done | The WiFi receiver keeps the radio powered then anyway: 121 mA with and without the sleep. Remote ID over Bluetooth is received and raises its alert |
| B-03 | `bt sleep off` keeps the radio awake at once and is stored; after a restart the start of Bluetooth is left to MeshCore, exactly as without this module. `bt sleep on` brings the sleep back: at once in a run that started with it, otherwise after the next restart | M | Done | Measured: 121.5 mA right after `bt sleep off`, 122–124 mA after a restart with it, 67.5 mA again after `bt sleep on` and a restart |
| B-04 | `bt` shows whether the radio sleeps and, when it does not, why; `status` shows `BT sleep ON`, `OFF` or `NOT WORKING`. A controller that could not be started with its sleep is left to MeshCore's own start, and one alert says so | S | Done | The failed start: PC tests only |
| B-05 | No changes in MeshCore's files; the firmware can be built without it (`WITH_BT_SLEEP`) | M | Done | |
| B-06 | The connection to the phone and the detection work as before | M | Done | Tried: several connections and synchronisations in a row without a difference; the alert for Remote ID over Bluetooth on a board without a unit; a run of 60 hours with a detector unit and the phone connecting from time to time, without a restart and without a fault |

## 5. Test tools

They are not part of the firmware. They exist to check reception without a drone and without a real
attack. How to use them: [../tools/README.md](../tools/README.md).

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| T-01 | Test transmitter on a second Heltec V4: a separate, small program broadcasting Remote ID as WiFi Beacon, WiFi NAN and Bluetooth 4, with a simulated flight around a given position | M | Done | |
| T-02 | Bluetooth 4 test transmitter on a computer, for quick trials | S | Done | |
| T-03 | "Possible drone" test: an access point from a computer with a network name matching a drone pattern | S | Done | |
| T-04 | The transmitters use an openly test identifier (`TEST-…`) and work only for the time of the trials | M | Done | The transmitter broadcasts nothing without the `start` command and stops by itself after the given time |
| T-06 | The test transmitter can pretend to be a drone's network: it announces a network with a given name and address prefix, also with a hidden name | M | Done | |
| G-50 | The test transmitter sends test frames of attacks: disconnections, flood of networks, a network with a watched name, "karma" answers | M | Done | Disconnections, flood of networks, "karma" answers (12 `TEST-KARMA-…` names from one made-up address, to a made-up device), the traces of known tools: an announcement like a Pwnagotchi's (named `TEST-HELTEC`), the running numbers and the "rick roll" list of ESP32 Marauder, reason code and pairs of the ESP8266 Deauther; and for watched networks: its own network announced as WPA2 or open, and a second network under the same name from another address (made-up, or a given one). The frames concern only made-up networks nobody is connected to |
| G-51 | Test network to watch: an access point from a computer | S | Done | `tools/hotspot.ps1`: the Windows mobile hotspot under a test name; used as the real network whose address the test transmitter copies (G-23). Windows switches it off by itself after 5 minutes without a connected device |

## 6. Detector unit: an optional ESP32-C5

The Heltec listens in the 2.4 GHz band only and shares its processor and its radio between
MeshCore, the phone and the detection. An ESP32-C5 board (WiFi in 2.4 and 5 GHz, Bluetooth) wired
to the Heltec takes the detection over: the same code of the detector and of the guard runs on it,
and the Heltec is left with MeshCore, LoRa, the phone and the screen. The firmware of the Heltec is
always ready for the unit and never needs it.

With a unit the two radios share the air: the Heltec's listens in the 2.4 GHz band and hands what
it hears to the unit, the unit's own listens in the 5 GHz band and to Bluetooth, and the modules on
the unit see one radio.

| ID | Requirement | Prio | Status | Notes |
|---|---|---|---|---|
| C-01 | Without the unit the firmware of the Heltec works exactly as before | M | Done | A board that never had a unit calls for one for 5 s after its start, calls the unit's bootloader once (1.6 s) and then shuts the serial driver down until its next restart: all of that is over before its own detection starts. Nothing of the unit shows, not even in `help`. Measured without a unit, USB firmware, `det` and `guard` on: 110 kB of internal memory free, as with firmware that has no code for a unit |
| C-02 | A unit that is soldered in is found by itself when the Heltec starts; `status` and the command `unit` tell where the detection runs and the version of the unit's program | M | Done | The unit is announced with an alert naming its version. A board that has worked with a unit remembers that: when the unit does not answer (three tries of 15 s) the user gets an alert instead of a detector that silently lacks the 5 GHz band; `unit forget` tells the board that the unit was removed for good. Tried on the wired boards: the unit is at work a few seconds after the Heltec's start. The unit that is missed: PC tests only |
| C-03 | With the unit, the logic of detection (decoding, tracking, recognising attacks, the commands) runs on the unit; the Heltec keeps MeshCore, LoRa, the phone and the screen | M | Done | When a session begins the Heltec's detection modules stop, store what is not stored yet and leave the radio and the files alone; the unit's modules start in the state the Heltec's were in (at work or not, including a start by itself that was still to come) |
| C-03a | With the unit every radio is used for detection: WiFi 2.4 GHz – the Heltec; WiFi 5 GHz and Bluetooth – the unit | M | Done | The unit tells the Heltec's radio what to listen for and gets the frames for the drone detector, the counters and what the guard counts where the frames arrive (disconnect frames, new networks, traces of tools, watched networks, scans), fetched on request. The counting goes on while the Heltec's main loop stands still (5 to 7 s when MeshCore rewrites its contacts): it arrives late, nothing is lost. A Heltec whose radio cannot listen (its WiFi is the link to the app), or firmware on either board that does not know this, leaves both bands to the unit's radio. `unit` shows `this board's radio: listens for the unit (WiFi 2.4 GHz, guard)`. Measured with the test transmitter next to the boards, from its start to the alert, 16 trials each, an alert every time: Remote ID on channel 149 every 500 ms: median 0.7 s, longest 3.2 s (one radio for both bands: about 1.9 s and 9.7 s); channel 1 every 200 ms: 1.6 s and 2.4 s; channel 6 once a second: 0.7 s and 9.2 s; channel 36 every 200 ms: 7.1 s and 36 s. Internal memory of the Heltec, Bluetooth firmware with the phone connected: 43 kB at the least (limit of G-42: 40 kB). The Heltec's Bluetooth radio is not used for detection while a unit works: it sleeps between its events (B-01), which saves more than a second Bluetooth receiver would add |
| C-04 | Commands, answers and alerts look the same with and without the unit | M | Done | The same code on both sides. The unit runs a command channel of its own; a command typed in the app is handed over as text and carried out there, answers and alerts come back as text and reach the user the way the Heltec's own do. The alerts the unit raises are counted with the Heltec's own |
| C-05 | What has to last (settings, watched networks, ignore list, the logs, the counters) is kept once, on the Heltec, with and without the unit; working data (drones followed, counters, tables of networks) lives in the unit's memory | M | Done | The unit can be unplugged or replaced. When a session begins the Heltec sends the modules' files; the unit works on a copy in memory with the same code that reads and writes them on the Heltec; a write on the unit travels back in pieces and is stored only when the whole file has arrived; a write the Heltec cannot store is reported as an alert. Position and time are passed on every 5 s. The logs (A-08, A-12, G-33) are kept by the Heltec alone: the unit sends its entries over the link and keeps them until the Heltec has them; what a unit that vanished had not sent yet is missing, while the alerts themselves have reached the user. The counters of `det` and `guard` go on across sessions (A-13, G-48) |
| C-06 | When the unit falls silent the Heltec goes on alone within seconds and says so with an alert; the unit is restarted and takes the work back when it answers again | M | Done | Three seconds of silence, then the Heltec's modules go on in the state the unit last reported: what was at work works on, what the user had switched off stays off. Drones followed and attacks going on start anew, as after a restart. The silent unit gets 2 s to come back by itself (it then tells why it restarted, C-10); after that the Heltec restarts it by its enable pin. A session shorter than 5 minutes and a restart the unit does not come back from within 15 s count as failures: after three in a row the unit is left off until the Heltec restarts, with an alert. Tried on the wired boards: a unit that hangs is restarted and takes the work back, about 6 s in all; a unit whose power was cut for a moment, several times in a run of 60 hours, was taken back each time |
| C-07 | The serial link has frames with a checksum and a version; damaged data cannot hang either side | M | Done | 921600 b/s. Frames (byte stuffing, CRC-16) and messages that must arrive in order and once (acknowledged, sent again). The Heltec calls once a second, a unit that hears it joins; both say "still here" every second. The Heltec does not count its own standstill as silence of the unit, and the unit waits 20 s for a silent Heltec and goes on working meanwhile: a save of 350 contacts (6.7 s) leaves the session up. A unit that speaks another version of the link is reported once and not used. Tried on the wires: no error in 500 frames each at up to 4000000 b/s; sessions of an hour with the Heltec's radio lent to the unit: no session lost, no frame lost |
| C-08 | The unit listens to WiFi in the 5 GHz band (Remote ID, drones' networks, attacks) and to Bluetooth | M | Done | The 24 channels 36…165 of 20 MHz; channel 149, where Remote ID is sent in this band, every third step, the other 23 in turn (a round in about 4 s). Without the Heltec's radio one radio visits all 37 channels of both bands, a round in about 8 s. Bluetooth advertisements 20 ms out of every 102 ms. A scan and the watched networks cover both bands: a network put under watch by a Heltec alone is taken in anew once after the unit was added (`guard learn <n>`), or its 5 GHz transmitters are reported as an evil twin. Tried with the test transmitter: Remote ID in beacons and NAN frames on channel 149, a network that looks like a drone on channels 44 and 149, a flood of disconnect frames (G-45), Remote ID over Bluetooth (reported about 3 s after its start) |
| C-09 | The Heltec switches the unit off while detection is off | S | Done | The rule: a unit with nothing to do is off. When neither `det` nor `guard` is at work or about to start by itself, and no command for them has come for 30 s, the unit stores what it has not stored yet, the session is ended and the unit's enable pin is held low; the Heltec's own modules stay paused and its radio stays off. Any `det` or `guard` command wakes the unit, is kept until it is back and carried out there; 30 s later the unit is off again unless a module was put to work. No alerts; `unit` and `status` show `asleep`. A unit that is not back within 10 s is a lost unit (C-06). Measured on the unit's board: 2.6 mA asleep, 46.5 mA idle, 78 mA detecting; 2.6 s from a command to its answer, 3.2 s for `det on`. Tried on the hardware: switching off and waking, a start of the Heltec with both autostarts off, a restart of the Heltec while the unit sleeps. The unit that does not come back: PC tests only |
| C-10 | The unit tests itself when it starts and answers the Heltec only afterwards, with the result | M | Done | Why it last started (power, its own program, crash, watchdog, brownout), its external RAM, and each radio: the WiFi driver starts, listens and tunes to a channel of the 2.4 GHz band and to two of the 5 GHz band; the Bluetooth stack comes up and has an address. Nothing is listened to: what can be heard depends on the surroundings. A fault, or a restart that should not happen, is told with an alert (`Detector unit reports: self-test FAILED: wifi 5 GHz; last restart: power on`); `unit` shows the result at any time. A unit with a fault still takes the work it can do. Tried on the wired boards: the test takes 0.6 s (a unit that was switched off answers a command after 2.95 s instead of 2.6 s); a made-up fault, set from the unit's console, reaches the user as the alert and shows in `unit`. A radio that really fails: not tried, none was at hand |
| C-11 | The Heltec checks the build of the unit's program and brings it up to date itself | S | Done | One firmware file serves both boards: the Heltec's firmware carries the unit's program (about 0.9 MB) and writes it through the bootloader in the unit's ROM, over three wires of their own. A unit that runs another build, or one that answers only as a bootloader (it holds no program yet), gets the carried one, checked after writing, and is started; no USB cable to the unit is needed. At most three tries per run of the Heltec, each told with an alert; meanwhile and after three failures the Heltec detects alone. Tried on the wired boards: a unit with another build replaced in 22 s; an erased unit at work 34 to 40 s after the Heltec's start; a unit restarted in the middle of the writing (the second try succeeds); a standstill of the Heltec of 7 s in the middle of the writing only delays it. Three failed tries: PC tests only |
| C-12 | A unit in a socket: plugged in and taken out while the detector runs | C | Planned | An idea for later. The software side exists and is tested on a PC: with the policy "pluggable" the Heltec calls for a unit always, takes it when it appears and goes on alone when it is gone; one that keeps coming and going is left alone for 30 s, then twice as long each time, up to 5 minutes. Open: the socket itself, and noticing the removal faster than the 3 s of silence |
| C-13 | The unit receives Remote ID over Bluetooth 5 Long Range | S | Planned | The prebuilt Bluetooth stack of the unit's platform has no extended scan; needs a build of the stack with it |

### The unit's board and its wires

Tried with a Waveshare ESP32-C5-WIFI6-KIT (ESP32-C5 with 8 MB of external RAM). Six signal wires
and ground, a resistor of 1 kOhm in each signal wire; 10 to 15 cm of ribbon cable work at 921600 b/s
and above. The first three are the link; the other three are needed for the Heltec to write the
unit's program. Without them the unit has to be given its program over USB, and nothing else
changes.

| Wire | Heltec V4 | Unit (ESP32-C5) | For |
|---|---|---|---|
| R1 | GPIO47 | GPIO4 | link, Heltec to unit |
| R2 | GPIO48 | GPIO5 | link, unit to Heltec |
| R3 | GPIO33 | EN | restarting the unit and switching it off; the Heltec only pulls it low or lets go of it |
| R4 | GPIO43 | GPIO12 (the bootloader's receive line) | writing the unit's program |
| R5 | GPIO44 | GPIO11 (the bootloader's transmit line) | writing the unit's program |
| R6 | GPIO15 | GPIO28 (BOOT) | calling the bootloader |
| – | GND | GND | |

The drawing of the whole device, and what of it is built: [../hardware/README.md](../hardware/README.md).

The unit's program is in `firmware/unit_c5`; `scripts\unit_build.cmd` builds it and packs it for the
Heltec's firmware, which takes it in when it is there. The ESP32-C5 needs a newer PlatformIO than
MeshCore is built with: the script keeps one of its own in the project's `build` folder (several
gigabytes of tool chains at the first run) and leaves the other alone.

On this board a USB cable belongs into the socket marked "USB": the USB bridge of the socket marked
"UART", when powered, keeps the Heltec from restarting the unit by its enable pin.

## Out of scope

- reception in bands other than WiFi 2.4 and 5 GHz (5.8 GHz FPV video, ELRS) – needs additional hardware,
- locating the transmitter and any countermeasures,
- analysis of WiFi data frames,
- functions the MeshCore app already has (diagnostics of the MeshCore network, contact list etc.).
