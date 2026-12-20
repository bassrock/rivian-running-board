#!/usr/bin/env python3
"""Dump ATT writes / notifications from an Android btsnoop_hci.log, annotated with the WT protocol."""
import struct, sys, datetime

ATT_OPS = {0x12: "WRITE_REQ", 0x52: "WRITE_CMD", 0x1B: "NOTIFY", 0x1D: "INDICATE", 0x0B: "READ_RSP",
           0x0A: "READ_REQ", 0x09: "READ_BY_TYPE_RSP", 0x11: "READ_BY_GROUP_RSP", 0x13: "WRITE_RSP"}
EPOCH = datetime.datetime(2000, 1, 1) - datetime.timedelta(microseconds=0x00E03AB44A676000 - 0x00DCDDB30F2F8000)


def frames(path):
    d = open(path, "rb").read()
    assert d[:8] == b"btsnoop\0"
    p = 16
    while p + 24 <= len(d):
        olen, ilen, flags, _drops, ts = struct.unpack(">IIIIq", d[p:p + 24])
        yield flags, ts, d[p + 24:p + 24 + ilen]
        p += 24 + ilen


def describe(v: bytes):
    if len(v) < 16 or v[0] not in (0x55, 0xAA):
        return ""
    t, i = v[1], v[2]
    n = 16 if t >= 16 else 12
    if len(v) < 4 + n:
        return ""
    data = v[3:3 + n]
    ok = v[3 + n] == (t + i + sum(data)) & 0xFF
    kind = {0: "read", 1: "write", 2: "opt", 3: "get", 18: "optII"}.get(t, f"t{t}")
    return f"  [{kind} {i}] sum={'ok' if ok else 'BAD'}"


def main(path):
    reasm = {}
    t0 = None
    for flags, ts, pkt in frames(path):
        if not pkt or pkt[0] != 0x02:  # H4 ACL only
            continue
        h, ln = struct.unpack("<HH", pkt[1:5])
        handle, pb = h & 0x0FFF, (h >> 12) & 0x3
        payload = pkt[5:5 + ln]
        key = (handle, flags & 1)
        if pb in (0, 2):
            reasm[key] = payload
        else:
            reasm[key] = reasm.get(key, b"") + payload
        buf = reasm[key]
        if len(buf) < 4:
            continue
        l2len, cid = struct.unpack("<HH", buf[:4])
        if len(buf) < 4 + l2len:
            continue
        del reasm[key]
        if cid != 4:
            continue
        att = buf[4:4 + l2len]
        op = att[0]
        if op not in ATT_OPS:
            continue
        t0 = t0 or ts
        direction = "<<" if flags & 1 else ">>"
        if op in (0x12, 0x52, 0x1B, 0x1D):
            ah = struct.unpack("<H", att[1:3])[0]
            v = att[3:]
            print(f"{(ts - t0) / 1e6:8.3f} {direction} {ATT_OPS[op]:9s} h=0x{ah:04x} {v.hex(' ')}{describe(v)}")
        else:
            print(f"{(ts - t0) / 1e6:8.3f} {direction} {ATT_OPS[op]:9s} {att[1:].hex(' ')}")


if __name__ == "__main__":
    main(sys.argv[1])
