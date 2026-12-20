import asyncio, os, sys, time
from bleak import BleakClient
ADDR = "00:10:80:12:34:56"
CH = "0000ffe1-0000-1000-8000-00805f9b34fb"
async def run(client, n, gap):
    rx = bytearray()
    client._cb = lambda s, d: rx.extend(d)
    sent = bytearray()
    t0 = time.time()
    for i in range(n):
        pkt = bytes([(i + j) & 0xFF for j in range(20)])
        sent += pkt
        await client.write_gatt_char(CH, pkt, response=False)
        if gap: await asyncio.sleep(gap)
    for _ in range(50):
        if len(rx) >= len(sent): break
        await asyncio.sleep(0.1)
    dt = time.time() - t0
    ok = rx[:len(sent)] == sent
    print(f"gap={gap*1000:.0f}ms sent={len(sent)} echoed={len(rx)} exact={ok} {len(rx)/dt:.0f} B/s")
async def main():
    async with BleakClient(ADDR, timeout=20) as c:
        print("mtu", c.mtu_size)
        await c.start_notify(CH, lambda s, d: c._cb(s, d))
        for gap in (0.03, 0.01, 0.0):
            await run(c, 1000, gap)
asyncio.run(main())
