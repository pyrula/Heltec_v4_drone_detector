"""Lists nearby MeshCore companion radios seen over Bluetooth LE (needs bleak)."""

import asyncio

from bleak import BleakScanner

NORDIC_UART_SERVICE = "6e400001-b5a3-f393-e0a9-e50e24dcca9e"


async def main():
    found = await BleakScanner.discover(timeout=12.0, return_adv=True)
    matches = 0
    for address, (device, advertisement) in found.items():
        name = advertisement.local_name or device.name or ""
        services = [uuid.lower() for uuid in advertisement.service_uuids]
        if name.startswith("MeshCore") or NORDIC_UART_SERVICE in services:
            matches += 1
            print(f"{name}  {address}  rssi {advertisement.rssi} dBm  services {services}")
    print(f"{len(found)} BLE devices seen, {matches} MeshCore")


asyncio.run(main())
