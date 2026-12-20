#!/usr/bin/env python3
"""Package app_slotA.bin + app_slotB.bin into wt-fw-<x.y.z>.zip (fw/PROTOCOL_V2.md section 9).

    mkrelease.py [--build fw/app/build] [--out DIR]

Checks each image descriptor (offset 0x200): magic, hw_id, slot, size == file length, and that both
images carry the same version and git hash. The zip is deterministic (fixed timestamps and order).
"""
import argparse
import hashlib
import json
import os
import struct
import sys
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wtimage  # noqa: E402

DESC_OFFSET = 0x200
DESC = struct.Struct("<IHBBIII12x")       # magic, hw_id, slot, reserved, version, git, size, reserved[12]
DESC_MAGIC = 0x4D495457                   # 'WTIM'
SLOTS = (("A", 0, "app_slotA.bin"), ("B", 1, "app_slotB.bin"))
ZIP_TIME = (1980, 1, 1, 0, 0, 0)


class ReleaseError(ValueError):
    pass


def version_str(v):
    return f"{v >> 16}.{(v >> 8) & 0xFF}.{v & 0xFF}"


def parse_descriptor(img, slot, name="image"):
    if len(img) < DESC_OFFSET + DESC.size:
        raise ReleaseError(f"{name}: too short for a descriptor")
    magic, hw_id, dslot, _, version, git, size = DESC.unpack_from(img, DESC_OFFSET)
    problems = []
    if magic != DESC_MAGIC:
        problems.append(f"magic 0x{magic:08X}")
    if hw_id != wtimage.HW_ID:
        problems.append(f"hw_id 0x{hw_id:04X}")
    if dslot != slot:
        problems.append(f"slot {dslot}, expected {slot}")
    if size != len(img):
        problems.append(f"size {size} != file length {len(img)}")
    if not DESC_OFFSET + DESC.size <= len(img) <= wtimage.SLOT_MAX_IMAGE:
        problems.append(f"length {len(img)} outside 0x220..{wtimage.SLOT_MAX_IMAGE}")
    sp, reset = struct.unpack_from("<II", img, 0)
    base = wtimage.SLOT_ADDR[slot]
    if not 0x20000000 < sp <= wtimage.SRAM_TOP_SP:
        problems.append(f"initial SP 0x{sp:08X}")
    if not (reset & 1 and base <= reset & ~1 < base + len(img)):
        problems.append(f"reset vector 0x{reset:08X} not a Thumb address inside slot at 0x{base:08X}")
    if problems:
        raise ReleaseError(f"{name}: " + "; ".join(problems))
    return {"version": version, "git": git, "size": size}


def make_release(build_dir, out_dir):
    images, descs = {}, {}
    for letter, slot, fname in SLOTS:
        with open(os.path.join(build_dir, fname), "rb") as f:
            images[letter] = f.read()
        descs[letter] = parse_descriptor(images[letter], slot, fname)
    a, b = descs["A"], descs["B"]
    if (a["version"], a["git"]) != (b["version"], b["git"]):
        raise ReleaseError(f"slot images differ: A {version_str(a['version'])}/{a['git']:08x}, "
                           f"B {version_str(b['version'])}/{b['git']:08x}")
    version = version_str(a["version"])
    manifest = {"version": version, "git": f"{a['git']:08x}", "hw_id": wtimage.HW_ID,
                "slots": {letter: {"file": fname, "size": len(images[letter]),
                                   "sha256": hashlib.sha256(images[letter]).hexdigest()}
                          for letter, _, fname in SLOTS}}
    os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(out_dir, f"wt-fw-{version}.zip")
    entries = [(fname, images[letter]) for letter, _, fname in SLOTS]
    entries.append(("manifest.json", (json.dumps(manifest, indent=2) + "\n").encode()))
    with zipfile.ZipFile(path, "w") as z:
        for name, data in entries:
            zi = zipfile.ZipInfo(name, ZIP_TIME)
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.create_system = 3
            zi.external_attr = 0o644 << 16
            z.writestr(zi, data, compresslevel=9)
    return path, manifest


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--build", default=os.path.join("fw", "app", "build"))
    ap.add_argument("--out", help="output directory (default: the build directory)")
    a = ap.parse_args(argv)
    try:
        path, manifest = make_release(a.build, a.out or a.build)
    except (ReleaseError, OSError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 2
    print(f"{path}  version {manifest['version']} git {manifest['git']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
