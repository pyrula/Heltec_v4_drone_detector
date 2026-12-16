# Integrating the module with MeshCore

How to build, from this project and the official MeshCore, a companion firmware for the Heltec V4
with the detector module built in, and how to flash it.

## 1. How the two are joined

The module is a separate project. MeshCore is its dependency: it is fetched at a specific version,
and nothing from this project is copied into it apart from the two things described below.

| Item | Where in this project | What it does |
|---|---|---|
| Pinned MeshCore version | `firmware\meshcore\VERSION` | repository address, release tag (`companion-v1.19.0`) and its commit |
| Patch | `firmware\meshcore\hooks.patch` | 78 lines in `examples/companion_radio/MyMesh.cpp`, `MyMesh.h`, `DataStore.cpp` and `variants/heltec_v4/target.h`: four places where the companion calls the module, the places where it opens its contacts and channels files, the queue of unread messages in external RAM, and the type of the radio object |
| PlatformIO environments | `firmware\meshcore\variants\heltec_v4_detector\platformio.ini` | build definitions; it goes into `variants\` in MeshCore, because MeshCore reads every `variants\*\platformio.ini` by itself |
| Module code | `firmware\src\` | **stays where it is**; the environments file points at it with a relative path (`module_dir`) |

The whole patch is wrapped in `#ifdef WITH_CMD_CHANNEL` (in `target.h`: `#ifdef WITH_LORA_SWITCH`),
so the other MeshCore firmwares (repeater, plain companion) build from the same tree unchanged.

Build environments:

| Environment | Contents |
|---|---|
| `heltec_v4_companion_radio_ble_det` | Bluetooth companion + command channel + detector + guard + the link to an optional detector unit – **the project's firmware** |
| `heltec_v4_companion_radio_usb_det` | the same with the app over a USB cable – for tests from a computer |
| `heltec_v4_companion_radio_ble_cmd`, `…_usb_cmd` | the command channel alone, without the detector |

## 2. The automatic way (Windows)

Needed: [Git](https://git-scm.com/download/win),
[PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/) (the `pio` command).

```
scripts\setup.cmd
scripts\build.cmd
scripts\flash.cmd -Port COM3
```

1. **`setup`** clones MeshCore `companion-v1.19.0` into the `meshcore\` folder of this project,
   checks that it is exactly the pinned commit, applies the patch and installs the environments
   file. It can be run as often as you like – what is already in place stays.
2. **`build`** calls `setup` and then PlatformIO. The result is in the `build\` folder:
   - `heltec_v4_detector_ble.bin`, `heltec_v4_detector_usb.bin` – the application alone,
   - `heltec_v4_detector_ble_full.bin`, `…_usb_full.bin` – the full image (bootloader, partition
     table, application).

   The first build downloads libraries and takes a few minutes per variant; later ones under a
   minute. `-Variant ble` or `-Variant usb` builds one variant, `-Clean` builds from scratch.
   The module itself is compiled anew for every variant, every time (see the warning in chapter 3).
3. **`flash`** – see chapter 5.

The `.cmd` files run the `.ps1` scripts of the same name; they are there so that PowerShell settings
need not be changed (by default Windows does not allow `.ps1` files to run).

MeshCore somewhere other than `meshcore\`: `scripts\setup.cmd -MeshCorePath D:\somewhere\MeshCore`
(and the same parameter for `build`). The clone must be on the same drive as the project.

## 3. The manual way (any system)

The same thing the scripts do. The commands are typed in the project folder. Checked on Windows;
not tried on Linux and macOS (the paths in the environments file are relative and written with
forward slashes, so they should need no changes).

```
git clone --depth 1 --branch companion-v1.19.0 https://github.com/meshcore-dev/MeshCore.git meshcore
git -C meshcore apply ../firmware/meshcore/hooks.patch
```

Copy the folder `firmware/meshcore/variants/heltec_v4_detector` into `meshcore/variants/`:

```
cp -r firmware/meshcore/variants/heltec_v4_detector meshcore/variants/
```

Build:

```
pio run -d meshcore -e heltec_v4_companion_radio_ble_det
```

Result: `meshcore/.pio/build/heltec_v4_companion_radio_ble_det/firmware.bin`. The full image
(`firmware-merged.bin` in the same folder) is made additionally by:

```
pio run -d meshcore -e heltec_v4_companion_radio_ble_det -t mergebin
```

**When you build more than one environment by hand, delete `meshcore/.pio/build/firmware` before
each build.** The module's sources lie outside the MeshCore project, and PlatformIO keeps their
object files in that one folder for all environments. The Bluetooth and the USB firmware are built
with different settings and lay out MeshCore's data differently; without the deletion an
environment links objects that another one compiled, with no error from the compiler or linker.
`scripts\build.cmd` does the deletion itself. As a second line of defence the module compares, at
its start, the layout it was compiled for with the one the firmware has, and stays switched off
when they differ (`status` then says `BUILD ERROR`, or the `NodeCmd` channel does not appear).

If MeshCore lies somewhere other than in `meshcore/` in this project, correct one line in the copied
file `meshcore/variants/heltec_v4_detector/platformio.ini` – the path to `firmware/src` counted
**from the MeshCore folder**:

```ini
[detector]
module_dir = ../firmware/src
```

## 4. What the patch changes

Four calls and one constant in `MyMesh.cpp`, declarations in `MyMesh.h`, the file names in
`DataStore.cpp`, and the class of the radio object in `variants/heltec_v4/target.h`.
Should the patch not fit a new version of MeshCore, they can be applied by hand:

| Place in `MyMesh.cpp` | Added | What for |
|---|---|---|
| `MyMesh::begin()`, after `_store->loadChannels(this);` | `setupCmdChannel();` | creating or finding the `NodeCmd` channel, starting the modules |
| `MyMesh::handleCmdFrame()`, sending text to a channel, the branch after the `txt_type` check | `else if (interceptCmdChannelMsg(channel_idx, text, len - i)) { writeOKFrame(); }` | text typed on the command channel is carried out locally and is **not transmitted** by the radio |
| `MyMesh::loop()`, after the CLI handling | `loopCmdChannel();` | the modules' work in the main loop |
| `MyMesh::handleCmdFrame()`, first line | `if (refuseWhileLoraOff(len)) return;` | with LoRa switched off (`lora off`) a request from the app that would transmit is answered with an error at once |
| top of the file, after `#include "MyMesh.h"` | `extern const size_t MYMESH_SIZE_AS_BUILT = sizeof(MyMesh);` | lets the module notice that it was compiled for another variant (`firmware\src\cmd_channel\BuildCheck.h`) |

`MyMesh.h` gains the declarations of these functions and of `deliverCmdChannelText()` and
`getOfflineQueueLen()`. Their bodies are in `firmware\src\cmd_channel\MyMeshCmdChannel.cpp` – the
only file of the module that reaches inside MeshCore (a second one, `SystemModule.cpp`, reads data
from it for the `status` command; `detector\DetectorSetup.cpp` takes the module's position and
clock).

The queue of messages the app has not fetched yet (`offline_queue`, about 177 bytes a message) is
an array inside the `MyMesh` object in MeshCore, so it sits in the internal RAM of the chip: 45 kB
for its 256 places on the Heltec V4, the RAM the radios and the module need most. The patch makes
it a pointer, `offline_queue_capacity` its length, and `MyMesh::begin()` allocates it: from the
external RAM (PSRAM) when the board has it and the build defines `OFFLINE_QUEUE_IN_EXTERNAL_RAM`,
else from the internal heap, and when even that fails 16 places. The project's build sets
`OFFLINE_QUEUE_IN_EXTERNAL_RAM` and 512 places (`OFFLINE_QUEUE_SIZE`, 90 kB of the 2 MB PSRAM).
The rules of the queue are MeshCore's: when it is full, the oldest channel message makes room.

In `DataStore.cpp` the contacts file (`/contacts3`) and the channels file (`/channels2`) are kept in
two copies that are written in turn, so that a restart in the middle of a save loses nothing
(how: `firmware\src\cmd_channel\TwinFile.h`):

| Place in `DataStore.cpp` | Changed | What for |
|---|---|---|
| top of the file | `#include "TwinFileHooks.h"`, or three empty macros without `WITH_CMD_CHANNEL` | the three functions below |
| `loadContacts()`, `loadChannels()` | the file name becomes `twinFileToRead("/contacts3")` (`"/channels2"`) | reads the copy that holds the latest complete save |
| `saveContacts()`, `saveChannels()` | the file name becomes `twinFileToWrite(...)` | writes the other copy, never the current one |
| the same two functions, after `file.close()` | `twinFileWritten("/contacts3", !host->getContactForSave(idx, c));` (channels: `getChannelForSave(channel_idx, ch)`) | the new copy becomes the current one, but only when everything was written |

The files keep MeshCore's format, and the first copy keeps MeshCore's file name, so firmware
without the module reads it as before (it may be one save behind). Which copy is current is noted
in the chip's settings area (NVS).

In `variants/heltec_v4/target.h`, after the include of `CustomSX1262Wrapper.h`, five lines make
the radio object (`radio_driver`) an object of the module's class `LoraSwitchRadio`
(`firmware\src\lora_switch\LoraSwitchRadio.h`), a subclass of MeshCore's own wrapper for the
SX1262:

```cpp
#ifdef WITH_LORA_SWITCH
  #include "LoraSwitchRadio.h"   // the same wrapper with a switch: 'lora off' puts the radio to sleep
  #undef WRAPPER_CLASS
  #define WRAPPER_CLASS LoraSwitchRadio
#endif
```

While LoRa is on, the subclass passes every call on unchanged. While it is off, the radio sleeps
and the subclass answers MeshCore itself: nothing received, nothing sent, and no sign of a stuck
radio that MeshCore would try to repair. This is the only part of the module tied to one board;
another board needs the same five lines in its own `target.h` and its own way of switching the
amplifiers off.

## 5. Flashing the Heltec

The module is connected with a USB cable; the port number shows in Device Manager (e.g. `COM3`).

| Situation | Command | What happens |
|---|---|---|
| The module already has MeshCore (an update) | `scripts\flash.cmd -Port COM3` | the application alone is written at address `0x10000`; settings, contacts, channels and the detector's data stay |
| A board with other firmware, or an empty one | `scripts\flash.cmd -Port COM3 -Full` | the full image is written from address `0`: bootloader, partition table, application |
| The USB variant instead of Bluetooth | add `-Variant usb` | |
| A file of your own | add `-File path\to\file.bin` | |

Practical notes:

- **`-Full` is not for updates.** The full image also overwrites the chip's small settings area
  (NVS, addresses `0x9000`–`0xDFFF`), which holds, among other things, the Bluetooth pairings –
  after such a flash the phone has to be paired again. The file system with MeshCore's data
  (identity, contacts, channels) is not written. After other firmware it is worth erasing the whole
  memory as well (`erase_flash` in esptool), because its data in the file system means nothing to
  MeshCore.
- `-Full` was not tried on the hardware (checked by comparison: the bootloader and the partition
  table in the image are byte for byte the same as on a working module, the application is the same
  as in the plain file).
- After flashing the module restarts by itself. If it does not answer, **press RST once** – this is
  sometimes needed.
- If flashing cannot start: hold PRG (BOOT), press RST, release PRG and run the command again.
- The script uses `scripts\esptool_s3.py`. It is PlatformIO's esptool with a fix for the built-in
  USB port of the ESP32-S3: without it the chip may restart halfway through flashing.
- Flashing restarts the module without warning it. MeshCore rewrites its contacts file in place,
  which takes seconds, so a restart at that moment shortens the list (seen during development:
  350 contacts before a series of flashes, about 160 after). From version 0.2.0 the module keeps
  the contacts and channels in two copies and this no longer happens; the very flash that brings
  in 0.2.0 over an older version is still unprotected.
- A full image (`-Full`) wipes the note that says which copy is current. MeshCore's own file is
  then read, which may be one save behind.

By hand (the same thing the script does):

```
python scripts/esptool_s3.py --chip esp32s3 --port COM3 --baud 460800 --before default_reset --after hard_reset write_flash 0x10000 build/heltec_v4_detector_ble.bin
```

where `python` is PlatformIO's Python (`~/.platformio/penv/Scripts/python.exe` on Windows).

## 6. After flashing

1. Connect with the MeshCore app as with an ordinary companion.
2. `NodeCmd` is on the list of channels. Type `help` on it.
3. `det on` and `guard on` switch detection on; `det autostart on` and `guard autostart on` make it
   start by itself after a restart.

## 7. Tests on a PC

Apart from the few files that glue it to the hardware and to MeshCore, the module's code depends
on nothing, so the tests need neither MeshCore nor the module:

```
scripts\test.cmd                    (Windows, through WSL)
bash scripts/run_tests.sh           (Linux, macOS, WSL)
```

Needed: `g++` and `git` (in WSL: `sudo apt install g++ git`). The googletest library is fetched by
itself into `third_party\`. The list of files compiled on the PC: `firmware\host_sources.txt`.

Further checks: `tools\analysis\strict_warnings.sh` (strict compiler warnings),
`tools\analysis\fuzz\run_fuzz.sh` (a long random test), `tools\analysis\fuzz\run_coverage.sh`
(test coverage).

## 8. Moving to a newer MeshCore version

1. In `firmware\meshcore\VERSION` enter the new tag and its commit
   (`git ls-remote https://github.com/meshcore-dev/MeshCore.git <tag>^{}` shows the commit).
2. `scripts\setup.cmd` – switches the `meshcore\` clone to that version and tries to apply the patch.
3. If the patch does not fit: apply the changes by hand (chapter 4) and save a new patch:

   ```
   git -C meshcore diff -- examples/companion_radio/DataStore.cpp examples/companion_radio/MyMesh.cpp examples/companion_radio/MyMesh.h variants/heltec_v4/target.h > firmware/meshcore/hooks.patch
   ```

   (the file must have Unix line ends; in PowerShell use `cmd /c "git ... > ..."` instead of `>`).
4. `scripts\build.cmd -Clean`, `scripts\test.cmd`, flashing and a trial on the module.
5. Commit: `firmware\meshcore\VERSION`, possibly `hooks.patch` and fixes to the module's code.

## 9. When something does not work

| Symptom | Cause and way out |
|---|---|
| `setup`: "hooks.patch does not fit this MeshCore" | the files `MyMesh.cpp`/`MyMesh.h`/`DataStore.cpp` in the clone were changed, or it is another MeshCore version. `git -C meshcore checkout -- examples/companion_radio` undoes the changes; then `setup` again |
| `setup`: "is at another version and has changes of its own" | the clone has changes of its own. Keep them, or run `scripts\setup.cmd -Force` |
| `build`: cannot find `MyMesh.h` or the module's files | wrong `module_dir` path in `meshcore\variants\heltec_v4_detector\platformio.ini`; `setup` writes it anew |
| `flash`: "does not exist" | `scripts\build.cmd` first |
| No port or no answer after flashing | press RST |
| `status` says `BUILD ERROR`, or the `NodeCmd` channel is missing after a build by hand | object files of another environment were linked in: delete `meshcore/.pio/build/firmware` and build again (chapter 3) |
| `test`: no `g++` or `git` | in WSL: `sudo apt install g++ git` |

## 10. The detector unit's program

The firmware of the Heltec is the same with and without a detector unit (an ESP32-C5 board wired
to it, see the [README](../README.md#detector-unit-optional)). What differs is whether it carries
the unit's program:

```
scripts\unit_build.cmd
scripts\build.cmd
```

1. **`unit_build`** builds `firmware\unit_c5` – the module's own sources once more, for the
   ESP32-C5 – and packs the result as `build\unit_c5_image.bin`. The ESP32-C5 needs a newer
   PlatformIO than MeshCore is built with; the script sets one up in `build\c5_tools` at its first
   run (several gigabytes) and leaves the one MeshCore uses alone.
2. **`build`** takes the image in when it is there (`firmware\meshcore\embed_unit_image.py`, about
   0.9 MB of the application); its output says whether it did. The firmware then writes the program into
   a unit that holds none or another build of it, over the wires R4…R6, and takes only a unit that
   runs exactly that build. Without the image the firmware is built as before and takes a unit
   with whatever program it has.

Build `unit_build` again whenever the module's sources changed: the two boards are meant to run
the same code. Another image than the default one: the environment variable `UNIT_IMAGE`.

By hand, for a board without the wires R4…R6, the unit's program can be flashed over the unit's
own USB socket:

```
set PLATFORMIO_CORE_DIR=<project>\build\c5_tools\home
build\c5_tools\venv\Scripts\pio.exe run -d firmware\unit_c5 -t upload --upload-port COMx
```

Build flags of the Heltec's firmware that concern the unit: `WITH_DETECTOR_UNIT` (the link, on
GPIO47 and GPIO48, the unit's enable pin on GPIO33; the pins can be changed with `PIN_UNIT_TX`,
`PIN_UNIT_RX`, `PIN_UNIT_EN`, `PIN_UNIT_BOOT_TX`, `PIN_UNIT_BOOT_RX`, `PIN_UNIT_BOOT`) and
`WITH_UNIT_IMAGE` (set by the build when the image is there).
