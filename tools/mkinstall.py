#!/usr/bin/env python3
"""Build the trailer page for installing an app image over SWD (first install, or bench recovery).

    mkinstall.py --image fw/app/build/app_slotA.bin --slot A (--serial S [--keystore PATH] | --key HEX)
                 [--seq 1] [--unconfirmed] --out trailer_A.bin

Flash the image at the slot base (A 0x08003400, B 0x08010000) and the trailer at the slot's trailer page
(A 0x0800FC00, B 0x0801C800). The install record is what a DFU FINISH would write (fw/PROTOCOL_V2.md
section 7): seq, size, crc32, HMAC-SHA256(K, image), magic. By default the confirmed flag is set too.
"""
import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wtimage  # noqa: E402

TRAILER = {"A": 0x0800FC00, "B": 0x0801C800}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--image", required=True)
    ap.add_argument("--slot", required=True, choices=("A", "B"))
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--serial")
    g.add_argument("--key")
    ap.add_argument("--keystore", default=os.path.expanduser("~/.config/wtctl/devices.json"))
    ap.add_argument("--seq", type=int, default=1)
    ap.add_argument("--unconfirmed", action="store_true")
    ap.add_argument("--out", required=True)
    a = ap.parse_args(argv)
    img = open(a.image, "rb").read()
    if a.key:
        key = bytes.fromhex(a.key)
    else:
        store = json.load(open(a.keystore))
        if a.serial not in store:
            sys.exit(f"serial {a.serial} not in {a.keystore}")
        key = bytes.fromhex(store[a.serial]["key"])
    trailer = wtimage.build_trailer(img, key, a.seq, not a.unconfirmed)
    with open(a.out, "wb") as f:
        f.write(trailer)
    print(f"{a.out}: trailer for slot {a.slot} at 0x{TRAILER[a.slot]:08X} (image {len(img)} B, seq {a.seq}, "
          f"{'unconfirmed' if a.unconfirmed else 'confirmed'})")


if __name__ == "__main__":
    main()
