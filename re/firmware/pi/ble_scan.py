import asyncio
from bleak import BleakScanner
async def main():
    devs = await BleakScanner.discover(timeout=8, return_adv=True)
    for d,(dev,adv) in devs.items():
        su = adv.service_uuids or []
        if any("ffe0" in u.lower() for u in su) or (dev.name and ("WT" in dev.name or "BT" in dev.name)):
            print(d, dev.name, adv.rssi, su)
asyncio.run(main())
