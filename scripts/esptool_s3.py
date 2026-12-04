"""esptool with the ESP32-S3 watchdog fix, for flashing over the chip's built-in USB.

PlatformIO ships esptool 4.5.1. On an ESP32-S3 connected through its USB serial/JTAG
port that version tries to switch off the RTC watchdog but writes to the wrong register
(offset 0x90 instead of 0x98). When the bootloader has armed that watchdog - which it
does whenever the application image is missing or damaged - the chip resets itself about
8 seconds into the upload, the USB device disappears and the upload fails half way.

This wrapper corrects the register, also puts the "super watchdog" into auto-feed, and
then runs the unmodified esptool. Use it exactly like esptool.py:

    python esptool_s3.py --chip esp32s3 --port COM3 write_flash 0x10000 firmware.bin
"""

import os
import sys

PACKAGE = os.path.join(os.path.expanduser("~"), ".platformio", "packages", "tool-esptoolpy")
sys.path.insert(0, PACKAGE)

import esptool  # noqa: E402
from esptool.targets.esp32s3 import ESP32S3ROM  # noqa: E402

RTC_BASE = 0x60008000
RTC_WDT_CONFIG0 = RTC_BASE + 0x98
RTC_WDT_WPROTECT = RTC_BASE + 0xB0
RTC_WDT_KEY = 0x50D83AA1
SWD_CONF = RTC_BASE + 0xB4
SWD_WPROTECT = RTC_BASE + 0xB8
SWD_KEY = 0x8F1D312A
SWD_AUTO_FEED = 1 << 31


def disable_watchdogs(self):
    if not self.uses_usb_jtag_serial():
        return
    self.write_reg(RTC_WDT_WPROTECT, RTC_WDT_KEY)
    self.write_reg(RTC_WDT_CONFIG0, 0)
    self.write_reg(RTC_WDT_WPROTECT, 0)

    self.write_reg(SWD_WPROTECT, SWD_KEY)
    self.write_reg(SWD_CONF, self.read_reg(SWD_CONF) | SWD_AUTO_FEED)
    self.write_reg(SWD_WPROTECT, 0)
    print("Watchdogs disabled for flashing over USB serial/JTAG")


ESP32S3ROM.disable_rtc_watchdog = disable_watchdogs

if __name__ == "__main__":
    esptool._main()
