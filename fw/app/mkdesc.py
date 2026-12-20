#!/usr/bin/env python3
"""Post-link step: fill the image descriptor's size field (PROTOCOL_V2.md section 7) and check limits.

usage: mkdesc.py <image.bin> <slot 0|1>
"""
import struct
import sys

DESC_OFFSET, DESC_MAGIC, HW_ID, SLOT_IMAGE_MAX = 0x200, 0x4D495457, 0x0D75, 51200


def main():
    path, slot = sys.argv[1], int(sys.argv[2])
    img = bytearray(open(path, "rb").read())
    if len(img) > SLOT_IMAGE_MAX:
        sys.exit(f"{path}: {len(img)} bytes > {SLOT_IMAGE_MAX} (50 KB slot)")
    if len(img) % 2:
        img += b"\xff"
    magic, hw_id, s = struct.unpack_from("<IHB", img, DESC_OFFSET)
    if magic != DESC_MAGIC or hw_id != HW_ID or s != slot:
        sys.exit(f"{path}: descriptor at 0x200 missing or wrong (magic {magic:#x}, hw {hw_id:#x}, slot {s})")
    struct.pack_into("<I", img, DESC_OFFSET + 16, len(img))
    open(path, "wb").write(img)
    print(f"{path}: {len(img)} bytes of {SLOT_IMAGE_MAX}, slot {'AB'[slot]}")


if __name__ == "__main__":
    main()
