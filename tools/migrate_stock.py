#!/usr/bin/env python3
"""Parse a 128 KB stock (V09.01.53) flash readback and extract the settings to migrate.

Rules: fw/ARCHITECTURE.md section 7, formats: re/firmware/STOCK_LOGIC.md section 5. Anything that is not
exactly the known Rivian configuration is refused (MigrationError) rather than guessed.

    migrate_stock.py READBACK.bin [--archive DIR] [--json]
"""
import argparse
import dataclasses
import hashlib
import json
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wtimage  # noqa: E402

DEVCFG_ADDR = (0x0801FC00, 0x0801F800)       # primary, mirror
DEVCFG_LEN = 0x84
CANPROF_ADDR = (0x0801EC00, 0x0801E400)
CANPROF_LEN = 0xE4

# Over-current table selected by cfg[0x7f] (STOCK_LOGIC section 2, .data 0x2000004a):
# counts, N consecutive 10 ms samples, blanking in 10 ms ticks. Index >= 4 uses the last entry.
OC_TABLE = {0: (1000, 2, 10), 1: (1200, 4, 15), 2: (1400, 6, 20), 3: (2300, 8, 80)}
OC_TABLE_DEFAULT = (1600, 8, 80)

# Profile 1 of the CAN profile = built-in vehicle-database entry 0xC3 (Rivian, ID 0x245, 500 k, byte 2).
_DOOR_MASKS = (0x40, 0x10, 0x04, 0x01)       # LT, RT, LB, RB
RIVIAN_PROFILE1 = (bytes([0xAA, 0x55, 0x01, 0x00, 0x45, 0x02, 0x00, 0x08]) + bytes(8)
                   + b"".join(bytes([0, 0, m, 0, 0, 0, 0, 0]) for m in _DOOR_MASKS) + bytes(8))
_PROFILE1_FIELDS = [(0, 2, "magic 0x55AA"), (2, 1, "flag"), (3, 1, "byte 3"), (4, 2, "door frame ID (0x245)"),
                    (6, 1, "bit-rate index (0 = 500k)"), (7, 1, "DLC"), (8, 8, "reference frame"),
                    (0x10, 8, "door frame LT"), (0x18, 8, "door frame RT"), (0x20, 8, "door frame LB"),
                    (0x28, 8, "door frame RB"), (0x30, 8, "aux signal")]
assert len(RIVIAN_PROFILE1) == 0x38


class MigrationError(ValueError):
    pass


@dataclasses.dataclass
class StockSettings:
    serial: str
    legacy_pin: bytes
    motor_reverse: int
    swap_sides: int
    retract_mode: int          # 0 = 1 s minimum dwell, 1 = 3 s after close
    oc_index: int
    disabled: bool
    runs_l: int
    runs_r: int
    timeouts_l: int
    timeouts_r: int
    stats: dict                # statistics seed: supply dV min/max, temp min/max, sleep days
    devcfg_raw: dict           # address -> raw record bytes (both copies, as read)
    canprof_raw: dict
    warnings: list

    @property
    def oc(self):
        counts, n, blank = OC_TABLE.get(self.oc_index, OC_TABLE_DEFAULT)
        return {"oc_counts": counts, "oc_hold_ms": n * 10, "oc_blank_ms": blank * 10}

    def config_overrides(self):
        """Fields of config blob v1 that come from the stock settings (the rest stay default)."""
        o = dict(mode=wtimage.MODES["disabled" if self.disabled else "auto"], bitrate_idx=0, **self.oc)
        o.update(dict(dwell_ms=1000, retract_delay_ms=0) if self.retract_mode == 0
                 else dict(dwell_ms=0, retract_delay_ms=3000))
        return o

    def summary(self):
        d = {f.name: getattr(self, f.name) for f in dataclasses.fields(self)
             if f.name not in ("devcfg_raw", "canprof_raw")}
        d["legacy_pin"] = self.legacy_pin.hex()
        d.update(self.oc)
        return d


def _read(img, addr, n):
    off = addr - wtimage.FLASH_BASE
    return bytes(img[off:off + n])


def _devcfg_ok(rec):
    return rec[0] == 0x55 and rec[0x83] == sum(rec[1:0x83]) & 0xFF


def _canprof_ok(rec):
    return struct.unpack_from("<H", rec)[0] == 0x55AA and rec[0xE3] == sum(rec[2:0xE3]) & 0xFF


def _pick(name, recs, ok, warnings):
    (pa, prim), (ma, mirr) = recs
    vp, vm = ok(prim), ok(mirr)
    if vp and vm:
        if prim != mirr:
            raise MigrationError(f"{name}: primary 0x{pa:08X} and mirror 0x{ma:08X} are both valid but differ "
                                 "(interrupted stock save?); refusing to guess which is current")
        return prim
    if not (vp or vm):
        raise MigrationError(f"{name}: neither 0x{pa:08X} nor 0x{ma:08X} has a valid magic/checksum")
    addr, rec = (pa, prim) if vp else (ma, mirr)
    warnings.append(f"{name}: only the copy at 0x{addr:08X} is valid; using it")
    return rec


def raw_records(img):
    return ({a: _read(img, a, DEVCFG_LEN) for a in DEVCFG_ADDR},
            {a: _read(img, a, CANPROF_LEN) for a in CANPROF_ADDR})


def parse_readback(img):
    img = bytes(img)
    if len(img) != wtimage.FLASH_SIZE:
        raise MigrationError(f"readback must be exactly {wtimage.FLASH_SIZE} bytes, got {len(img)}")
    warnings = []
    dev_raw, prof_raw = raw_records(img)
    cfg = _pick("device config", list(dev_raw.items()), _devcfg_ok, warnings)
    prof = _pick("CAN profile", list(prof_raw.items()), _canprof_ok, warnings)

    # CAN profile: profile 1 must be exactly the Rivian database entry 0xC3. Profiles 2-4 are not migrated.
    bad = [f"{name} at 0x{o:02X} is {prof[o:o + n].hex()} (expected {RIVIAN_PROFILE1[o:o + n].hex()})"
           for o, n, name in _PROFILE1_FIELDS if prof[o:o + n] != RIVIAN_PROFILE1[o:o + n]]
    if bad:
        raise MigrationError("CAN profile is not the known Rivian entry: " + "; ".join(bad))

    # Device config.
    def must(cond, msg):
        if not cond:
            raise MigrationError("device config: " + msg)
    must(cfg[0x01] == 1, f"settings-valid flag 0x01 = {cfg[0x01]} (stock would ignore 0x50.., values unknown)")
    must(cfg[0x82] == 0, f"motor type 0x82 = {cfg[0x82]}, only 0 (current sense) is supported (no hall)")
    must(cfg[0x52] == 0, f"aux-signal deploy 0x52 = {cfg[0x52]}, must be 0")
    must(cfg[0x50] == 0, f"CAN profile 2 select 0x50 = {cfg[0x50]}, must be 0")
    must(cfg[0x55:0x59] == bytes(4), f"vehicle database select 0x55..0x58 = {cfg[0x55:0x59].hex()}, must be 0")
    for off, name in ((0x51, "motor reverse"), (0x54, "swap sides"), (0x5A, "retract mode")):
        must(cfg[off] in (0, 1), f"{name} 0x{off:02X} = {cfg[off]}, expected 0 or 1")
    field = cfg[0x04:0x14]
    raw_serial = field.split(b"\0", 1)[0]
    try:
        serial = wtimage.check_serial(raw_serial.decode("ascii"))
    except (UnicodeDecodeError, wtimage.ImageError):
        raise MigrationError(f"device config: serial field 0x04..0x13 is not a valid name: {field!r}") from None
    if cfg[0x7F] not in OC_TABLE:
        warnings.append(f"over-current index {cfg[0x7F]} >= 4: stock uses the fallback entry {OC_TABLE_DEFAULT}")

    runs_l, runs_r, to_l, to_r = struct.unpack_from("<4I", cfg, 0x38)
    flags = struct.unpack_from("<I", cfg, 0x4C)[0]
    stats = {"supply_min_dv": cfg[0x28], "supply_max_dv": cfg[0x29],
             "temp_min_c": struct.unpack_from("b", cfg, 0x2A)[0], "temp_max_c": struct.unpack_from("b", cfg, 0x2B)[0],
             "sleep_days": struct.unpack_from("<H", cfg, 0x2C)[0]}
    return StockSettings(serial=serial, legacy_pin=cfg[0x1C:0x22], motor_reverse=cfg[0x51], swap_sides=cfg[0x54],
                         retract_mode=cfg[0x5A], oc_index=cfg[0x7F], disabled=bool(flags & 0x10),
                         runs_l=runs_l, runs_r=runs_r, timeouts_l=to_l, timeouts_r=to_r, stats=stats,
                         devcfg_raw=dev_raw, canprof_raw=prof_raw, warnings=warnings)


def archive_records(img, directory):
    """Write both copies of both stock records (raw, whatever their validity) plus an index. Returns paths."""
    os.makedirs(directory, exist_ok=True)
    dev_raw, prof_raw = raw_records(img)
    index, paths = {}, []
    for kind, recs in (("devcfg", dev_raw), ("canprof", prof_raw)):
        for addr, rec in recs.items():
            name = f"stock_{kind}_{addr:08X}.bin"
            path = os.path.join(directory, name)
            with open(path, "wb") as f:
                f.write(rec)
            index[name] = {"address": f"0x{addr:08X}", "length": len(rec),
                           "sha256": hashlib.sha256(rec).hexdigest()}
            paths.append(path)
    index["readback_sha256"] = hashlib.sha256(bytes(img)).hexdigest()
    with open(os.path.join(directory, "stock_records.json"), "w") as f:
        json.dump(index, f, indent=2)
        f.write("\n")
    return paths


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("readback", help="128 KB SWD flash readback of the stock unit")
    ap.add_argument("--archive", metavar="DIR", help="write the raw stock records to DIR")
    ap.add_argument("--json", action="store_true", help="print the result as JSON")
    a = ap.parse_args(argv)
    with open(a.readback, "rb") as f:
        img = f.read()
    if a.archive:
        archive_records(img, a.archive)   # before validation: a refused readback is still worth keeping
        print(f"archived stock records to {a.archive}", file=sys.stderr)
    try:
        s = parse_readback(img)
    except MigrationError as e:
        print(f"REFUSED: {e}", file=sys.stderr)
        return 2
    for w in s.warnings:
        print(f"warning: {w}", file=sys.stderr)
    d = s.summary()
    d["config_overrides"] = s.config_overrides()
    if a.json:
        print(json.dumps(d, indent=2))
    else:
        for k, v in d.items():
            print(f"{k:18} {v}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
