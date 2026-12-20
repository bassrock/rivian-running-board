#!/usr/bin/env -S uv run --script
# /// script
# dependencies = ["pyserial"]
# ///
"""Bus-activity probe for the LISTEN-ONLY-DIAG CANable firmware. Never transmits.
Reports frames received plus FDCAN protocol errors per bitrate, so 'idle wires' can be
told apart from 'traffic we can't decode'."""
import serial, sys, time, re
LEC = {0: 'none', 1: 'stuff', 2: 'form', 3: 'ack', 4: 'bit1', 5: 'bit0', 6: 'crc', 7: '-'}
ACT = {0: 'sync', 1: 'idle', 2: 'rx', 3: 'tx'}
s = serial.Serial(sys.argv[1], 115200, timeout=0.1)
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 6
def cmd(c, w=0.15):
    s.write(c.encode() + b'\r'); time.sleep(w); return s.read(65536)
cmd('C')
if b'LISTEN-ONLY-DIAG' not in cmd('V'): sys.exit('needs LISTEN-ONLY-DIAG firmware')
plan = [('S6', 'Y2')] * int(sys.argv[3]) if len(sys.argv) > 3 else [(r, y) for r in ['S6', 'S5', 'S8', 'S4', 'S7', 'S3'] for y in (['Y2', 'Y5'] if r == 'S6' else ['Y2'])]
names = {'S3': '100k', 'S4': '125k', 'S5': '250k', 'S6': '500k', 'S7': '800k', 'S8': '1M'}
for r, y in plan:
    cmd('C'); cmd(r); cmd(y); cmd('O')
    frames = 0; errs = {}; acts = {}; rec_max = 0; t0 = time.time(); buf = b''
    while time.time() - t0 < secs:
        buf += cmd('E', 0.25)
        for line in buf.split(b'\r'):
            m = re.search(rb'PSR=([0-9A-F]+) ECR=([0-9A-F]+)', line)
            if m:
                psr, ecr = int(m[1], 16), int(m[2], 16)
                l = LEC[psr & 7]; d = LEC[(psr >> 8) & 7]
                for e in (l, d):
                    if e not in ('-', 'none'): errs[e] = errs.get(e, 0) + 1
                a = ACT[(psr >> 3) & 3]; acts[a] = acts.get(a, 0) + 1
                rec_max = max(rec_max, (ecr >> 8) & 0x7F)
            elif line[:1] in b'tTdDbBrR': frames += 1
        buf = b''
    cmd('C')
    print(f'{names[r]:>5} data={y}: frames={frames:5d} errors={errs or "none"} state={acts} rx_err_count_max={rec_max}', flush=True)
s.close()
