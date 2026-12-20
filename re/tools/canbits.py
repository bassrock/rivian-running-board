#!/usr/bin/env python3
"""Find CAN bits that toggle a few times in a canlog.py capture (door-like signals).
  canbits.py capture.log [min_toggles] [max_toggles]"""
import sys, collections
path = sys.argv[1]; lo = int(sys.argv[2]) if len(sys.argv) > 2 else 2; hi = int(sys.argv[3]) if len(sys.argv) > 3 else 40
DLC = [0,1,2,3,4,5,6,7,8,12,16,20,24,32,48,64]
last = {}; flips = collections.defaultdict(list); count = collections.Counter(); t0 = None
for line in open(path):
    try: ts, f = line.split()
    except ValueError: continue
    ts = float(ts); t0 = t0 or ts
    k = f[0]
    if k in 'tdb': cid, rest = f[1:4], f[4:]
    elif k in 'TDB': cid, rest = f[1:9], f[9:]
    else: continue
    n = DLC[int(rest[0], 16)] if k in 'dDbB' else int(rest[0])
    data = bytes.fromhex(rest[1:1 + 2 * n])
    cid = int(cid, 16); count[cid] += 1
    v = int.from_bytes(data, 'big'); nb = len(data) * 8
    if cid in last and last[cid][1] == nb:
        x = v ^ last[cid][0]
        while x:
            b = x.bit_length() - 1
            flips[(cid, b, nb)].append((ts - t0, (v >> b) & 1))
            x &= ~(1 << b)
    last[cid] = (v, nb)
rows = []
for (cid, b, nb), ev in flips.items():
    if lo <= len(ev) <= hi:
        byte, bit = (nb - 1 - b) // 8, b % 8
        rows.append((cid, byte, bit, len(ev), ' '.join(f'{t:.1f}{"↑" if s else "↓"}' for t, s in ev[:14])))
for r in sorted(rows): print(f'0x{r[0]:03X} byte{r[1]} bit{r[2]} toggles={r[3]:3d}  {r[4]}')
print(f'# ids={len(count)} frames={sum(count.values())}', file=sys.stderr)
