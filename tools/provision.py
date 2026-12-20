#!/usr/bin/env python3
"""Build the provisioning page, first config blob and data-region image for one board; store its key.

    provision.py --stock READBACK.bin [--key HEX | --reuse-key] [--out DIR] [--address MAC] [--keystore PATH]
    provision.py --no-stock --serial S --motor-reverse 0|1 --swap-sides 0|1 [...]

Outputs in DIR: prov_page.bin (flash at 0x08003000), data_region.bin (flash at 0x0801CC00),
config.bin (the 256 B blob, also inside data_region.bin), provision.json (summary, no key) and, with
--stock, stock/ (both raw copies of both stock records). The key is printed once, with a QR code of
wt1:<serial>:<keyhex>, and merged into the key store (fw/PROTOCOL_V2.md section 10).
"""
import argparse
import datetime
import hashlib
import json
import os
import re
import secrets
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import migrate_stock  # noqa: E402
import qrtext  # noqa: E402
import wtimage  # noqa: E402

DEFAULT_KEYSTORE = os.path.join("~", ".config", "wtctl", "devices.json")
_MAC_RE = re.compile(r"^[0-9A-F]{2}(:[0-9A-F]{2}){5}$")


class ProvisionError(Exception):
    pass


# ---- key store ------------------------------------------------------------------------------------------
def load_keystore(path):
    try:
        with open(path) as f:
            data = json.load(f)
    except FileNotFoundError:
        return {}
    if not isinstance(data, dict):
        raise ProvisionError(f"{path}: key store is not a JSON object")
    return data


def write_private(path, data):
    """Atomically replace path with data (bytes), mode 0600, creating the directory (0700) if needed."""
    d = os.path.dirname(os.path.abspath(path))
    os.makedirs(d, mode=0o700, exist_ok=True)
    fd, tmp = tempfile.mkstemp(dir=d, prefix=".tmp-", suffix=os.path.basename(path))
    try:
        os.fchmod(fd, 0o600)
        with os.fdopen(fd, "wb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
    except BaseException:
        if os.path.exists(tmp):
            os.unlink(tmp)
        raise
    os.chmod(path, 0o600)


def store_key(path, serial, key, address=None, now=None):
    """Merge one device into the key store, keeping other devices and unknown fields."""
    store = load_keystore(path)
    entry = dict(store.get(serial) or {})
    entry.update(key=key.hex(), hw_id=wtimage.HW_ID,
                 provisioned=(now or datetime.datetime.now(datetime.timezone.utc)).isoformat(timespec="seconds"))
    entry["address"] = address if address is not None else entry.get("address")
    store[serial] = entry
    write_private(path, (json.dumps(store, indent=2, sort_keys=True) + "\n").encode())
    return entry


def qr_payload(serial, key):
    return f"wt1:{serial}:{key.hex()}"


# ---- main -----------------------------------------------------------------------------------------------
def choose_key(args, serial, store):
    existing = (store.get(serial) or {}).get("key")
    if args.key:
        try:
            key = bytes.fromhex(args.key)
        except ValueError:
            key = b""
        if len(key) != 16:
            raise ProvisionError("--key must be 32 hex digits")
    elif args.reuse_key:
        if not existing:
            raise ProvisionError(f"--reuse-key: no key for {serial} in {args.keystore}")
        key = bytes.fromhex(existing)
    else:
        key = secrets.token_bytes(16)
    if existing and existing != key.hex() and not args.replace_key:
        raise ProvisionError(f"{args.keystore} already has a different key for {serial}; use --reuse-key, "
                             "or --replace-key if that board will be reflashed with the new one")
    return key


def build(args):
    """Returns (serial, key, outputs dict name -> bytes, summary dict)."""
    warnings = []
    if args.stock:
        with open(args.stock, "rb") as f:
            img = f.read()
        m = migrate_stock.parse_readback(img)       # raises MigrationError
        warnings += m.warnings
        serial = m.serial
        prov_fields = dict(motor_reverse=m.motor_reverse, swap_sides=m.swap_sides, legacy_pin=m.legacy_pin,
                           runs_l=m.runs_l, runs_r=m.runs_r, timeouts_l=m.timeouts_l, timeouts_r=m.timeouts_r)
        cfg_over = m.config_overrides()
        stock = m.summary()
    else:
        serial = wtimage.check_serial(args.serial)
        prov_fields = dict(motor_reverse=args.motor_reverse, swap_sides=args.swap_sides)
        cfg_over, stock, img = {}, None, None
    store = load_keystore(args.keystore)
    key = choose_key(args, serial, store)
    prov = wtimage.build_prov_page(key, serial, **prov_fields)
    cfg = wtimage.build_config(**cfg_over)
    region = wtimage.build_data_region(cfg)
    outputs = {"prov_page.bin": prov, "data_region.bin": region, "config.bin": cfg}
    summary = {
        "serial": serial, "hw_id": wtimage.HW_ID, "address": args.address,
        "flash": {"prov_page.bin": f"0x{wtimage.PROV_ADDR:08X}", "data_region.bin": f"0x{wtimage.DATA_REGION_ADDR:08X}"},
        "provisioning": {k: (v.hex() if isinstance(v, bytes) else v) for k, v in prov_fields.items()},
        "config": {k: v for k, v in wtimage.parse_config(cfg).items() if k != "rules"},
        "stock": stock, "warnings": warnings,
        "sha256": {k: hashlib.sha256(v).hexdigest() for k, v in outputs.items()},
    }
    return serial, key, outputs, summary, img


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--stock", metavar="READBACK.bin", help="fresh 128 KB SWD readback of the stock unit")
    src.add_argument("--no-stock", action="store_true", help="provision without a readback (simulator, spares)")
    ap.add_argument("--serial")
    ap.add_argument("--motor-reverse", type=int, choices=[0, 1])
    ap.add_argument("--swap-sides", type=int, choices=[0, 1])
    k = ap.add_mutually_exclusive_group()
    k.add_argument("--key", metavar="HEX", help="use this 128-bit key instead of a random one")
    k.add_argument("--reuse-key", action="store_true", help="reuse the key stored for this serial")
    ap.add_argument("--replace-key", action="store_true", help="allow replacing a different stored key")
    ap.add_argument("--out", metavar="DIR", help="output directory (default provision-<serial>)")
    ap.add_argument("--address", help="BLE address, e.g. 00:10:80:12:34:56")
    ap.add_argument("--keystore", default=DEFAULT_KEYSTORE)
    ap.add_argument("--invert-qr", action="store_true", help="QR for light-background terminals")
    a = ap.parse_args(argv)
    a.keystore = os.path.expanduser(a.keystore)
    if a.no_stock and (a.serial is None or a.motor_reverse is None or a.swap_sides is None):
        ap.error("--no-stock needs --serial, --motor-reverse and --swap-sides")
    if a.stock and (a.serial or a.motor_reverse is not None or a.swap_sides is not None):
        ap.error("--serial/--motor-reverse/--swap-sides come from the readback with --stock")
    if a.address is not None:
        a.address = a.address.upper()
        if not _MAC_RE.match(a.address):
            ap.error("--address must look like 00:10:80:12:34:56")

    try:
        serial, key, outputs, summary, img = build(a)
    except (migrate_stock.MigrationError, wtimage.ImageError, ProvisionError) as e:
        print(f"REFUSED: {e}", file=sys.stderr)
        return 2
    out = a.out or f"provision-{serial}"
    os.makedirs(out, mode=0o700, exist_ok=True)
    if img is not None:
        migrate_stock.archive_records(img, os.path.join(out, "stock"))
    for name, data in outputs.items():
        write_private(os.path.join(out, name), data)    # prov_page.bin holds the key
    with open(os.path.join(out, "provision.json"), "w") as f:
        json.dump(summary, f, indent=2)
        f.write("\n")
    store_key(a.keystore, serial, key, a.address)

    for w in summary["warnings"]:
        print(f"warning: {w}", file=sys.stderr)
    print(f"serial   {serial}")
    print(f"key      {key.hex()}")
    print(f"outputs  {os.path.abspath(out)}  (prov_page.bin @ 0x{wtimage.PROV_ADDR:08X}, "
          f"data_region.bin @ 0x{wtimage.DATA_REGION_ADDR:08X})")
    print(f"keystore {a.keystore}")
    print(qrtext.render(qrtext.encode(qr_payload(serial, key), "M"), invert=a.invert_qr))
    print(qr_payload(serial, key))
    return 0


if __name__ == "__main__":
    sys.exit(main())
