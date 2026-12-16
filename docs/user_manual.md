# User manual

For the owner of a Heltec V4 that already runs MeshCore with this module (version 0.7.0). How to
build and flash it is in the [README](../README.md); how it is built inside, with every limit and
measurement, in the [requirements](requirements.md). Polish version:
[user_manual_pl.md](user_manual_pl.md).

1. [What the device does](#1-what-the-device-does)
2. [First steps](#2-first-steps)
3. [Drone detection](#3-drone-detection)
4. [WiFi attack detection](#4-wifi-attack-detection)
5. [The detector unit (optional)](#5-the-detector-unit-optional)
6. [Saving battery](#6-saving-battery)
7. [The status report](#7-the-status-report)
8. [After a restart](#8-after-a-restart)
9. [When something is not as expected](#9-when-something-is-not-as-expected)
10. [All commands](#10-all-commands)

## 1. What the device does

The board stays what it was: a MeshCore companion that works with the MeshCore app on the phone.
The module adds two watchers that use the board's WiFi and Bluetooth radio, which MeshCore itself
does not need:

- **`det` – drone detection.** It listens for the Remote ID that drones broadcast (identifier,
  position, height, position of the pilot) and for WiFi networks typical of drones.
- **`guard` – WiFi attack detection.** It recognises forced disconnections, floods of fake
  networks, "karma" transmitters, known attack tools and somebody pretending to be a network you
  chose to watch.

Both only listen: the module never transmits on WiFi and sends no Bluetooth scan requests. Both
work without the phone: what they find waits in the message queue and shows on the board's screen.

An optional second board, the **detector unit**, adds the 5 GHz band (chapter 5).

What it cannot do:

| Not detected | Why |
|---|---|
| Drones that broadcast Remote ID only in the 5 GHz band | the board's own radio is 2.4 GHz: detected only with the detector unit (chapter 5) |
| Drones that broadcast Remote ID only over Bluetooth 5 Long Range | Bluetooth 4 reception only |
| Drones without Remote ID that use their own radio link (DJI OcuSync, FPV, ELRS) | the WiFi/Bluetooth chip cannot receive such signals |
| Attacks on 5 GHz networks | detected only with the detector unit (chapter 5) |
| Passive eavesdropping, jamming | nothing to hear in WiFi frames |

Reception was tried with a test transmitter and reference frames, not with a real drone or a real
attack tool. The range has not been measured.

## 2. First steps

### The command channel

After the first start with this firmware a channel named **`NodeCmd`** appears in the app, next to
your other channels. It is a private line between the app and your own board:

- What you type there is carried out as a command. It is **not** transmitted over LoRa.
- Answers and alerts arrive on the same channel, from the sender `node`.
- Commands are taken only from your connected app, never from the radio.
- Letter case does not matter, and a leading `/` or `!` is accepted: `det on`, `Det On` and
  `/det on` are the same.

Try it:

```
> ping
node: pong
> help
node: Commands:
      help - this list
      ping - check the channel
      ...
```

`testalert` sends a trial alert after 10 s (`testalert 30`: after 30 s). Disconnect the app in the
meantime to see how an alert shows on the board's screen and waits for the phone.

### Where alerts go

| The phone is | What happens to an alert |
|---|---|
| connected | it arrives on `NodeCmd` at once |
| disconnected | it shows on the board's screen and waits in MeshCore's message queue; the app fetches it at the next connection |

At most 6 alerts go out per minute, for drones and attacks together, so that a busy place cannot
fill the queue. Nothing is dropped for good: what did not fit goes out a little later.

### A sensible first setup

```
> det autostart on
> guard autostart on
> det on
> guard on
```

With autostart both watchers start by themselves after every restart (a few seconds after the
board). Without it they are off after a restart: listening all the time costs current.

Set the position of the board in the app (or let its GPS find it): alerts about drones then give
the distance and the direction.

### Time zone

The board's clock keeps UTC (the app and the GPS set it so); the logs and the counters show their
times in the zone set here. By default that is UTC.

| Command | Effect |
|---|---|
| `time zone` | the zone and the local time now |
| `time zone eu +1` | UTC+1 with summer time as in the EU (UTC+2 from the last Sunday of March to the last Sunday of October): Poland and most of Central Europe |
| `time zone +2`, `time zone -3:30` | a fixed offset |
| `time zone utc` | back to UTC |

```
> time zone eu +1
node: Time zone set to UTC+1 with EU summer time: now 2026-12-16 19:43 (UTC+1)
```

The zone is stored and survives a restart. Only what is shown changes: the logs keep UTC, so
older entries are shown in the new zone as well.

## 3. Drone detection

### Switching it on

| Command | Effect |
|---|---|
| `det on`, `det off` | start and stop listening |
| `det autostart on` / `off` | start by itself after a restart (default: off) |
| `det` | the state |
| `det stats` | the counters, also while detection is off |
| `det stats reset` | the counters back to zero |

```
> det
node: detect ON, autostart on, running 2h 10m
      counting since 2026-12-14 18:02 UTC, detecting 1d 21h
      wifi: 1451260 frames, 921200 beacons, 9/s
      ble: 2187780 adverts, 18/s
      rid: 0 decoded, 0 rejected
      now: 0 drones | alerts: 0
      queue: peak 3 of 256
```

- `running`: since `det on` or the last start.
- `counting since … UTC, detecting …`: the counters below go on across restarts, losses of power
  and the work moving to the detector unit; only `det stats reset` sets them to zero. `detecting`
  is the time detection was on since then. The time is shown in the zone set with `time zone`
  (chapter 2), with its offset. A count begun while the clock was not set shows
  `counting for … (clock not set)` and gets its date once the clock is set (from the phone or
  GPS); one from an earlier run without the clock says `counting since before …`.
- `wifi`, `ble`: how much was received and examined; the number per second is of now. Numbers
  that grow mean the radio hears.
- `rid`: Remote ID messages read, and messages rejected as damaged.
- `now`: drones followed at this moment; `alerts`: alerts sent.

The counters are written to flash every 5 minutes while detection is on and when it stops; with a
detector unit, the unit hands them to the Heltec every 10 s. A loss of power of the whole device
can cost the last 5 minutes of counting.

### A drone with Remote ID

```
node: DRONE 1581F5FJD239N00A (RID WiFi+BLE) rssi -71
      drone 52.22970,21.01220 height 84 m, 6.0 m/s
      310 m NE (42°) of you | pilot 450 m N (355°)
```

| Part | Meaning |
|---|---|
| `1581F5FJD239N00A` | the identifier the drone broadcasts (its serial number or a registration). `noID-…` with part of its address: the identifier has not been heard yet |
| `RID WiFi+BLE` | how it was heard: `WiFi`, `BLE` or both |
| `rssi -71` | signal strength in dBm; closer to zero is stronger. −40 is very near, −90 at the edge of reception |
| `drone …, height …, … m/s` | position, height above the take-off point and speed, as the drone says them |
| `310 m NE (42°) of you` | distance and direction from the board to the drone: compass point and bearing (0° north, clockwise). Shown when the board knows its own position |
| `pilot …` or `takeoff …` | the same for the pilot, or for the take-off point, whichever the drone broadcasts |

The data is what the drone declares about itself; it can be false. The signal strength is the
board's own measurement.

While the drone is heard, a short update comes once a minute, and a note when it is gone (90 s
without a signal):

```
node: DRONE 1581F5FJD239N00A: 180 m E (93°), height 60 m, rssi -64
node: DRONE 1581F5FJD239N00A lost after 4m 10s, closest 120 m
```

`det update 120` changes the interval of the updates (10–3600 s), `det update off` switches them
off; the first alert and the "lost" note always come.

### A possible drone

Some drones have no Remote ID but are controlled over WiFi. The module knows the network names
and the makers of such models (DJI, Ryze Tello, Parrot, Skydio, 3DR, camera toys):

```
node: POSSIBLE DRONE: WiFi "TELLO-5A3F21" (DJI Tello) rssi -58
node: POSSIBLE DRONE: hidden WiFi 60:60:1F:12:34:56 (maker DJI) rssi -70
node: POSSIBLE DRONE "TELLO-5A3F21": rssi -52 (was -58), 2m 05s
node: POSSIBLE DRONE "TELLO-5A3F21" lost after 49s, strongest rssi -50
```

"Possible", because any device of such a maker and any network named like a drone match. There
is no position: a signal that grows stronger is the only hint that it comes closer.

- `det possible off` switches these alerts off (Remote ID is not affected).
- A permanent false source, such as a neighbour's camera from a drone maker: find its number on
  `det list`, then `det ignore <number>`. `det ignore` shows the ignored ones (up to 8),
  `det ignore clear` empties the list.

### Lists

```
> det list
node: 1. 1581F5FJD239N00A 180 m E (93°), height 60 m, rssi -64, 2s ago
      2. possible "TELLO-5A3F21" (DJI Tello) rssi -58, 5s ago
> det list 1
node: 1581F5FJD239N00A multirotor, airborne
      RID WiFi+BLE ch 6, rssi -64, tracked 3m 12s, last 2s ago
      drone 52.22970,21.01220 height 60 m, 6.0 m/s, 93 deg
      pilot 52.22850,21.01100
      180 m E (93°) of you | pilot 450 m N (355°)
      operator FRA-OP-1234567
```

`det list` – what is heard now (up to 8 objects); `det list <n>` – everything known about one.

### The log of detections

Every detection is also written to a log in the board's flash memory, which survives restarts
and losses of power: the first alert about every drone and possible drone (whole, with its
position, even when the limit on alerts held the alert back), the note that it is gone, and what
was still heard when detection stopped. The updates every minute are not logged. The time is
when it happened: the first frame of the drone, and for the "lost" note its last one.

```
> det log
node: det log: 4 entries, 1 of 512 kB (0%), times UTC
      12-16 18:05:37 Detector started, det autostart on
      12-16 18:04:24 DRONE TEST-HELTEC-0001 lost after 13s, closest 21.0 km
      12-16 18:04:10 DRONE TEST-HELTEC-0001 (RID WiFi) rssi -54
      drone 52.23105,21.01232 height 60 m, 8.0 m/s
      21.0 km SE (155°) of you | takeoff 21.2 km SE (155°)
      +1 older: 'det log <n>' (up to 50) or 'det log <day>'
```

| Command | Effect |
|---|---|
| `det log` | the newest 5 entries and how many older ones there are |
| `det log <n>`, `det log all` | the newest n entries, up to 50; `all`: 50 |
| `det log <day>` | the entries of one day: `2026-12-16`, `12-16`, `today`, `yesterday` (days of the zone of `time zone`; the last three need the clock set) |
| `det log clear` | removes all of it |

- `(not followed further: det off)` – the drone was still heard when detection was switched off
  (or the work moved to the other board, or possible drones were switched off).
- `POSSIBLE DRONE "…" is a drone with Remote ID` – a possible drone that identified itself; the
  next entry is its alert as a drone.
- The log works like the guard's log (chapter 4): up to 512 kB of its own, about 3000 drone
  alerts; an alert at 95%; then the oldest eighth is removed whenever room is needed. Times are in
  the zone of `time zone`. With a detector unit the log is kept by the Heltec.

### Checking that it works

`det selftest` passes stored sample frames through the whole path, from the decoder to the
alert, without using the radio:

```
> det selftest
node: selftest OK
      ble ok, wifi beacon ok, wifi nan ok
      damaged frame rejected
      possible drone ok
      sample alert:
      ...
```

It does not check the radio. For that, look at the `wifi` and `ble` counters of `det`: they must
grow.

### Less used

| Command | Effect |
|---|---|
| `det wifi off`, `det ble off` (and `on`) | listen with one of the two only; at least one stays on |
| `det ch` | WiFi frames received per channel |

The settings (autostart, update interval, possible drones, choice of radio, ignore list) are
stored and survive a restart. `det on` itself is not stored: that is what autostart is for.

## 4. WiFi attack detection

### Switching it on

| Command | Effect |
|---|---|
| `guard on`, `guard off` | start and stop |
| `guard autostart on` / `off` | start by itself after a restart (default: off) |
| `guard` | the state |
| `guard list` | attacks going on now and attack tools nearby |
| `guard stats`, `guard stats reset` | the counters, also while the guard is off; back to zero |
| `guard log` | the log of attacks (see below) |

`guard` and `det` are independent: the radio listens while at least one of them is on.

```
> guard
node: guard ON, autostart on, running 2h 10m
      counting since 2026-12-14 18:02 UTC, watching 1d 21h, attacks 3
      disconnect frames: 1791 (0 to all devices), repeats: 33
      networks heard: 43, most sharing a clock: 1
      attacks now: 0 | tools nearby: 0 | alerts: 9
      watched networks: 2
```

A few disconnect frames are normal: routers send them too. The counting line and the counters
behave as those of `det` (`guard stats reset` sets them to zero); `networks heard` and `most
sharing a clock` are of the current run. `(learning)` after `networks heard` means the first 30 s,
in which the guard gets to know the surroundings.

### What the alerts mean

Every alert says what happens, to which network or from which address, on which channel and how
strong the signal is. An attack that goes on is mentioned again every 5 minutes
(`WIFI ATTACK goes on: …`); 30 s after it stopped a summary comes (`WIFI ATTACK over: …`).
Disconnect frames often come in bursts with pauses, for example from a router that keeps sending
one device off: bursts within 10 minutes of each other count as one attack, and its summary comes
after 10 minutes of quiet, with their number (`lasted 1h 15m in 92 bursts`). Where the network
was heard announcing itself, the alert gives its name in quotes and the channel it is on.

| Alert begins with | What is happening | What you can do |
|---|---|---|
| `WIFI ATTACK: deauth flood on "<network>" <address> ch 6, 14 frames in 2 s, …` | Somebody sends frames that throw devices off the network with that address. The usual first step of capturing a WiFi password, or plain disruption | If it is your network: expect dropped connections. Routers and devices with "protected management frames" (part of WPA3, optional in WPA2) ignore such frames |
| `WIFI ATTACK: network flood, 28 new networks in 3 s, …` or `… 12 networks from one transmitter, …` | One device announces dozens of networks that do not exist | A nuisance; do not connect to networks you do not know |
| `WIFI ATTACK: fake networks, like ESP32 Marauder (…), 8 networks, …` | A few fake networks with the fingerprint of a known tool | as above |
| `WIFI ATTACK: karma, <address> gives 5 network names, …` | One transmitter answers to every network name that phones nearby ask for, so that they connect to it by themselves | Switch off automatic joining of open networks you used once; do not log in anywhere over a network that "appeared by itself" |
| `WIFI ATTACK: evil twin of "<your network>": …` | Somebody announces a network under the name of one you watch (see below) | Do not type the WiFi password into anything that asks for it; check which transmitter your devices are on |
| `WIFI TOOL: Pwnagotchi nearby, …`, `WIFI TOOL: network "pwned" …` | A known attack tool shows itself: a Pwnagotchi, or the network a tool sets up under its default name | Somebody nearby carries such a tool; by itself it is not an attack |

Details that can follow in an alert:

- `to all devices`, `both ways`, `from the network`: whom the disconnections were addressed to.
- `reason 7`: the reason code written in the frames.
- `like aireplay-ng`, `like ESP32 Marauder`: what the frames look like. A hint, not proof: it
  names the pattern, not the sender.
- `e.g. "TEST-FLOOD-026"`: one of the names heard.
- `open (yours: WPA2)`, `WPA2 like yours`: how the twin is protected compared with your network.

The module cannot tell where the transmitter is; the signal strength is all there is.

### The log of attacks

Everything the guard found is also written to a log in the board's flash memory, which survives
restarts and losses of power: the beginning and the end of every attack and of every attack tool
nearby, attacks still going on when the guard stopped following them, restarts of watched networks,
`guard on` / `guard off`, and every start of the device. The text is that of the alert; the time
is when it happened (the end of an attack: its last frame, although the summary comes later).

```
> guard log
node: guard log: 37 entries, 5 of 512 kB (0%), times UTC
      12-16 16:18:11 WIFI ATTACK over: deauth flood on 02:47:55:41:52:44 ch 6, lasted 3s, 73 frames, …
      12-16 16:18:08 WIFI ATTACK: deauth flood on 02:47:55:41:52:44 ch 6, 40 frames in 1 s, …
      12-16 15:43:04 Guard ON
      12-16 15:43:01 Guard OFF
      12-16 15:37:52 Detector started, guard autostart on
      +32 older: 'guard log <n>' (up to 50) or 'guard log <day>'
```

| Command | Effect |
|---|---|
| `guard log` | the newest 5 entries and how many older ones there are |
| `guard log <n>` | the newest n entries, up to 50 |
| `guard log <day>` | the entries of one day: `2026-12-16`, `12-16`, `today`, `yesterday` (days of the zone of `time zone`; the last three need the clock set) |
| `guard log clear` | removes all of it |

- `not followed further (guard off): …` – the attack was still going on when the guard was
  switched off (or the work moved to the other board): what was known of it at that moment.
- `[clock not set, up 2h 13m]` instead of a date: the entry comes from a time when the clock was
  not set, and nothing of that run tells the date; the time since that start is shown instead.
- The log holds up to 512 kB, about 4000 entries. When it is 95% full an alert says so; after that
  the oldest eighth of the log is removed whenever room is needed, and the log goes on.
- With a detector unit the log is still kept by the Heltec: the unit sends its entries over the
  wires and keeps them until they have arrived.
- Entries are written 2 s after an event, at most once every 30 s: a loss of power in that moment
  can cost the latest ones (the alerts themselves have reached you).

### Watching your own network

The guard can watch up to 4 networks for an "evil twin": a transmitter that uses the same name
to lure your devices. For each one it remembers the name, the addresses of its transmitters (up
to 8: router, repeaters, mesh points) and how it is protected.

1. Stand where the board will work and scan:

   ```
   > guard scan
   node: Scanning for 10 s: the list follows
   node: 1. "HomeNet" ch 6, -34, WPA2
         2. "Cafe" ch 11, -50, WPA2, 2 transmitters
         3. "Guest" ch 2, -63, open
         guard watch <number> to watch one
   ```

2. Choose yours by its number:

   ```
   > guard watch 1
   node: Watching "HomeNet": WPA2, 1 transmitter
   ```

3. `guard watch` without a number shows the watched networks, `guard unwatch <n>` removes one.

From then on an alert comes when the name is announced by a transmitter that was not there, when
a known transmitter suddenly announces weaker protection, or when a known address is heard from
two devices in turns.

**After you change your network** – a new router, an added repeater or mesh point, a changed
security setting – take the network in anew, or its new parts will be reported:

```
> guard learn 1
node: Learning "HomeNet" anew: listening for 10 s
node: Learned "HomeNet": WPA2, 2 transmitters
```

Scan and learn at a moment without alerts: they take in whatever announces the name then. A scan
listens for 10 s on hopping channels, so a weak transmitter can be missed; if the number of
transmitters looks too small, run `guard learn` again. Without a detector unit only the 2.4 GHz
band is heard: the 5 GHz side of your router is neither learned nor watched (with a unit it is:
chapter 5). A hidden network cannot be watched.

The list of other people's networks is shown only on `guard scan` and is not stored.

### When an alert can be false

- A router that disconnects a device by itself sends a few such frames. The thresholds are set
  above that, but a false alert is possible.
- On the move through a town new networks appear all the time; many at once can pass for a flood.
- Your own network after a change that the guard was not told about (`guard learn`).
- An access point that announces ten or more networks from one radio, or four or more names
  under one address, would be reported as a flood or as karma.

## 5. The detector unit (optional)

A second small board (an ESP32-C5) can be wired to the Heltec inside the device. It takes the
detection over and adds the **5 GHz band**; the Heltec keeps MeshCore, LoRa, the phone and the
screen. Nothing has to be set up: the Heltec finds the unit when it starts, writes the unit's
program into it when it holds none or an older one, and from then on `det` and `guard` run on the
unit. How to wire one: the [README](../README.md#detector-unit-optional).

For you nothing changes in the commands. What you will notice:

- **More is heard.** Remote ID and drones' networks in the 5 GHz band, attacks on 5 GHz networks,
  and both bands more of the time: while the unit listens in the 5 GHz band and to Bluetooth, the
  Heltec's own radio listens in the 2.4 GHz band for it.
- **`det` has one more line**, `wifi 5 GHz: 2686 frames`, and `guard scan` lists the networks of
  both bands.
- **Messages about the unit** on `NodeCmd`:

  | Message | Meaning |
  |---|---|
  | `Detector unit connected (0.7.0): detection runs on the unit` | the unit took the work over; `det` and `guard` go on as they were |
  | `Detector unit lost: detection continues on this board` | the unit fell silent; the Heltec detects alone (2.4 GHz only) and restarts the unit, which takes the work back when it answers |
  | `Detector unit: writing its program into it (try 1 of 3). Detection runs on this board meanwhile.` then `Detector unit: program written in 22 s, starting it` | after a firmware update of the Heltec, or with a new unit: the unit gets the program that belongs to this firmware |
  | `Detector unit does not answer: detection runs on this board. If the unit was removed: unit forget` | a board that had a unit does not find it after its start: check the wires, or send `unit forget` if it was removed for good |
  | `Detector unit FAILED 3 times in a row: switched off until this board restarts, …` | the unit keeps failing; the Heltec works alone. Restart the board to try again |
  | `Detector unit reports: …` | the unit's self-test found a fault, or the unit restarted for a reason that should not happen (crash, watchdog, voltage drop) |

- **`unit`** tells where the unit is:

  ```
  > unit
  node: unit: 0.7.0, connected 2h 10m
        self-test OK, last restart: power on, psram 8192 k
        this board's radio: listens for the unit (WiFi 2.4 GHz, guard)
  ```

  The last line says whether the Heltec's own radio helps the unit. `not asked for` means that
  detection is off; `NOT used (…)` that the radio could not start – the unit then listens in both
  bands by itself.

- **With `det` and `guard` both off the unit is switched off** after half a minute, to save
  battery; `unit` and `status` then show `asleep`. The next `det` or `guard` command wakes it by
  itself and is answered about 3 s later than usual.

**Watched networks after adding a unit.** A network that was put under watch before the unit was
there is known by its 2.4 GHz transmitters only. Its 5 GHz transmitters would now be reported as
an evil twin: send `guard learn <n>` once for each watched network.

Limits: Remote ID over Bluetooth 5 Long Range is still not received. In the 5 GHz band channel
149 (where Remote ID is sent) is listened to a third of the time; any other 5 GHz channel only for
a tenth of a second about every 4 s, so a drone there is reported after several seconds, sometimes
after half a minute.

## 6. Saving battery

Measured at the board's USB port (5 V), Bluetooth firmware, GNSS module fitted:

| State | Current |
|---|---|
| companion alone | 109 mA |
| `det on`, `guard on` | 149 mA |
| companion alone, GNSS off | 85 mA |
| `det on`, `guard on`, GNSS off | 123 mA |
| `det on`, `guard on`, GNSS off, LoRa off | 108 mA |

What can be switched off:

- **GNSS** (24 mA): in the MeshCore app, in the settings of the board. Set the position by hand
  then, so that drone alerts keep their distances.
- **LoRa** (15 mA), when you need the detector and not the communicator:

  | Command | Effect |
  |---|---|
  | `lora off` | the LoRa radio sleeps: no mesh traffic at all. The phone connection, `NodeCmd`, `det` and `guard` work as before |
  | `lora on` | back on, without a restart |
  | `lora` | the state, and how much was not sent meanwhile |
  | `lora autostart off` / `on` | whether LoRa is on after a restart (default: on) |

  While LoRa is off nothing is received: messages sent to you in that time are lost to this
  board. A message you send from the app is refused at once; the app shows an error and
  `NodeCmd` says `LoRa is OFF: message NOT sent. 'lora on' switches LoRa on`.

- **Detection itself** (39 mA): `det off` and `guard off` when it is not needed.

With a detector unit (chapter 5), GNSS off, both boards together: 205 mA with `det` and `guard`
on, about 70 mA with both off (the unit is switched off then).

The Bluetooth radio sleeps between its events by itself; nothing has to be switched on for that.
Should the connection to the phone ever misbehave, `bt sleep off` keeps the radio awake (about
55 mA more whenever the board does not listen itself) and `bt sleep on` brings the sleep back,
after a restart when the message says so. `bt` shows the state.

A LoRa transmission at 22 dBm draws about 570 mA for half a second. The time of work on a
battery has not been measured yet.

## 7. The status report

```
> status
node: module 0.7.0 | MeshCore v1.19.0 (3 Dec 2026)
      LoRa ON, BT sleep ON, det ON, guard ON
      unit: 0.7.0, connected 9h 14m
      up 0d 09:15, bat 4.12 V
      last restart: power on
      previous run: at least 2d 03h, heap min 47 k, stack min 4332, alerts 0
      noise -92 dBm, last rx -98 dBm / snr 6.5
      rx 1520 (err 14), tx 31, tx air 16 s
      contacts 181, unread queue 0
      saves: contacts 3 (copy b, 3.9 s), channels 0 (copy a)
      heap free 53 k, min 47 k | stack min 4552
      psram free 1887 k of 2045 k
```

| Line | Meaning |
|---|---|
| `module … \| MeshCore …` | version of this module and of the MeshCore firmware it is built into |
| `LoRa ON, BT sleep ON, det ON, guard ON` | what is switched on now |
| `unit: …` | only on a board with a detector unit: its program version and whether it is `connected`, `asleep` (detection is off), `lost`, or being given its program |
| `up …, bat …` | time since the start; battery voltage |
| `last restart` | why the board last started: `power on` (also the reset button and a firmware upload), `supply voltage dropped (brownout)`, `firmware crash`, `watchdog (firmware hung)`, … |
| `previous run` | how the run before that restart went: its length, the least free memory and stack, the number of alerts. Noted every quarter of an hour, hence "at least" |
| `noise`, `last rx` | LoRa: noise level, signal of the last packet. With LoRa off this line says so instead |
| `rx`, `tx`, `tx air` | LoRa packets received (with errors), sent, and the time on air |
| `contacts`, `unread queue` | MeshCore's contacts; messages waiting for the phone |
| `saves` | how often contacts and channels were saved since the start, which of the two copies is current, how long the last save took |
| `heap`, `stack`, `psram` | free memory. Internal memory (`heap`) is the scarce one: it should stay above 40 k |

## 8. After a restart

The board tells on `NodeCmd` what it started with:

```
node: Detect started after reboot: wifi scanning, ble scanning
node: Guard started after reboot
node: LoRa started after reboot
```

- `det` and `guard` start by themselves only with their autostart on.
- On a board with a detector unit the unit takes the work over a few seconds later:
  `Detector unit connected (0.7.0): detection runs on the unit`, followed by `Detect started: …`
  and `Guard started` from the unit. After a firmware update the unit is given its program
  first, which takes half a minute.
- With `lora autostart off` the message is
  `LoRa is OFF (lora autostart off): no mesh traffic. 'lora on' switches it on`.
- After a restart that should not happen (voltage drop, crash, watchdog) one alert names the
  cause: `Module restarted: supply voltage dropped (brownout)`.
- `Stored contacts: a restart cut the last save short. The copy from before that save is in use.`
  – the restart came while MeshCore was writing its contact list. Nothing is damaged: the list
  from before that save is used.

What is kept across a restart and a loss of power: all settings of `det`, `guard` and `lora`,
the ignore list, the watched networks, the detection log, the guard's log, the counters of `det`
and `guard` (up to the last 5 minutes), and the summary of the previous run. The counters of
`status` start from zero.

## 9. When something is not as expected

| What you see | What to do |
|---|---|
| No `NodeCmd` channel in the app | It is created at the first start of this firmware: reconnect the app so that it reads the channels again |
| `Unknown command '…'. Send 'help'.` | A typing error, or the message went to `NodeCmd` by mistake |
| `Busy: a command was dropped, send it again.` | Several commands came faster than they could be carried out: send it again |
| An answer comes late | MeshCore pauses for a few seconds whenever it saves its contact list; the command is carried out after that |
| `Detect NOT started: …`, `wifi: unavailable (…)`, `ble: unavailable (…)` | The radio did not start; the text in brackets says why. `det off`, `det on`; if it stays, restart the board |
| No alert about a drone you can see | Is `det` on (`status`)? Do the counters of `det` grow? Does the drone broadcast Remote ID on 2.4 GHz at all (see chapter 1)? `det selftest` checks the rest |
| An alert without distance and direction | The board does not know where it is: set the position in the app or wait for GPS |
| First `DRONE noID-…`, then the same drone with its identifier | The first Bluetooth message carried no identifier yet; the two become one object |
| Several alerts at once after connecting the phone | They waited in the queue while the phone was away |
| `evil twin` alerts about your own network | The network changed (repeater, new router, security setting), or a detector unit was added and now hears its 5 GHz transmitters: `guard learn <n>` |
| `WIFI: watched network "…" restarted (…)` | Not an alert: the router of a watched network was switched on again (a restart, an update by the provider at night). Nothing to do |
| `Detector unit does not answer: …` | The unit is not found after the start: check its wires and its power. If it was removed for good: `unit forget` |
| `Detector unit lost: …`, again and again | The unit restarts or hangs: `unit` shows why it last restarted. A weak supply shows as `brownout` |
| `Detector unit is waking up: send the command again.` | Three commands came while the unit, switched off with detection off, was starting: send the last one again |
| `Scan FAILED: the second radio did not answer; try again` | The part of the list heard by the Heltec's own radio did not arrive in time: `guard scan` again |
| `LoRa is OFF: message NOT sent` | `lora on` |
| `storage: a damaged file was ignored`, `(NOT saved: storage error)` | A stored file of the module could not be read or written; the defaults are in use. Set the setting again; if it repeats, flash the firmware again |
| `heap min` in `status` below 40 k | Internal memory is running short: please report it in the project's issues, with the whole `status` |
| `last restart: supply voltage dropped (brownout)` | The power supply gave way: another charger, cable or battery |

## 10. All commands

Typed on the `NodeCmd` channel.

| Command | What it does |
|---|---|
| `help` | the list of commands |
| `ping` | answers `pong` |
| `status` | the report of chapter 7 |
| `testalert [seconds]` | a trial alert after that time (default 10 s) |
| `time zone`, `time zone eu +1`, `time zone +h`, `time zone utc` | the zone of the times shown; EU summer time; a fixed offset; UTC (default) |
| **Drone detection** | |
| `det` | state and counters |
| `det on`, `det off` | start, stop |
| `det autostart on\|off` | start after a restart |
| `det list` | drones heard now |
| `det list <n>` | everything about drone `n` of the list |
| `det log`, `det log <n>`, `det log <day>`, `det log clear` | the log of detections: newest 5; newest n (up to 50, `all`: 50); one day; empty it |
| `det stats`, `det stats reset` | the counters since they were last reset; back to zero |
| `det update <seconds>\|off` | interval of the updates about a drone (10–3600 s, default 60) |
| `det possible on\|off` | alerts about WiFi networks that look like a drone |
| `det ignore <n>`, `det ignore`, `det ignore clear` | do not report possible drone `n` any more; the ignored ones; empty that list |
| `det selftest` | check of the decoder and of the alert |
| `det wifi on\|off`, `det ble on\|off` | listen with one radio source only |
| `det ch` | WiFi frames per channel |
| **WiFi attack detection** | |
| `guard` | state and counters |
| `guard on`, `guard off` | start, stop |
| `guard autostart on\|off` | start after a restart |
| `guard list` | attacks going on now, attack tools nearby |
| `guard stats`, `guard stats reset` | the counters since they were last reset; back to zero |
| `guard log`, `guard log <n>`, `guard log <day>`, `guard log clear` | the log of attacks: newest 5; newest n (up to 50); one day; empty it |
| `guard scan` | the WiFi networks heard now (the list comes after 10 s) |
| `guard watch <n>` | watch network `n` of the last scan |
| `guard watch` | the watched networks |
| `guard unwatch <n>` | stop watching network `n` |
| `guard learn <n>` | take watched network `n` in anew |
| **LoRa** | |
| `lora` | state |
| `lora on`, `lora off` | LoRa radio on, off (off saves battery; no mesh traffic) |
| `lora autostart on\|off` | LoRa on after a restart (default on) |
| **Bluetooth** | |
| `bt` | does the Bluetooth radio sleep between its events |
| `bt sleep on\|off` | the sleep on, off (default on; off keeps the radio awake and uses more battery) |
| **Detector unit** (only on a board that has one) | |
| `unit` | where the unit is, what its self-test found, whether this board's radio listens for it |
| `unit forget` | the unit was removed for good: do not miss it at the next start |
