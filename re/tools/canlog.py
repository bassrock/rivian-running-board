#!/usr/bin/env -S uv run --script
# /// script
# dependencies = ["pyserial"]
# ///
"""Listen-only CAN logger for a CANable 2.0 running the patched LISTEN-ONLY firmware.

  ./canlog.py /dev/cu.usbmodemXXXX out.log [seconds] [S6]
Each line: <unix_time> <raw slcan frame>; status every 5 s on stdout.
"""
import serial, sys, time
port, out = sys.argv[1], sys.argv[2]
secs = float(sys.argv[3]) if len(sys.argv) > 3 else 300
rate = sys.argv[4] if len(sys.argv) > 4 else 'S6'
s = serial.Serial(port, 115200, timeout=0.2)
def cmd(c, wait=0.2):
    s.write(c.encode() + b'\r'); time.sleep(wait); return s.read(65536)
cmd('C')
# Stock canable2-fw ignores M1 (can_enable forces normal mode), so only run on our
# patched firmware (re/canable2-fw, built with GIT_REMOTE=LISTEN-ONLY), which can't transmit.
ver = cmd('V')
if b'LISTEN-ONLY' not in ver:
    sys.exit(f'adapter firmware is not the listen-only build ({ver!r}); not opening')
if b'\x07' in cmd(rate):
    sys.exit('adapter refused bitrate; not opening')
cmd('O')
t0 = time.time(); last = t0; n = 0; ids = set(); tail = b''
with open(out, 'a') as f:
    try:
        while time.time() - t0 < secs:
            tail += s.read(65536)
            *lines, tail = tail.split(b'\r')
            now = time.time()
            for l in lines:
                if not l: continue
                n += 1
                f.write(f'{now:.4f} {l.decode(errors="replace")}\n')
                if l[:1] in b'tdb': ids.add(l[1:4])
                elif l[:1] in b'TDB': ids.add(l[1:9])
            if now - last >= 5:
                f.flush(); print(f't={now-t0:5.0f}s frames={n} ids={len(ids)}', flush=True); last = now
    finally:
        cmd('C'); s.close()
        print(f'done frames={n} ids={len(ids)} err={cmd("E") if False else ""}', flush=True)
