"""Host-tool tests: python3 -m unittest discover -s tools/tests -v (from the repo root)."""
import datetime
import hashlib
import io
import json
import os
import shutil
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
import zlib
from contextlib import redirect_stderr, redirect_stdout
from types import SimpleNamespace

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, TOOLS)
import migrate_stock  # noqa: E402
import mkrelease  # noqa: E402
import provision  # noqa: E402
import qrtext  # noqa: E402
import wtimage  # noqa: E402

REPO = os.path.dirname(TOOLS)
STOCK_DUMP = os.path.join(REPO, "re", "firmware", "dump", "wt1075n_stock_V09.01.53_gd32f103_128k.bin")
KEY = bytes(range(16))


def load_dump():
    if not os.path.exists(STOCK_DUMP):
        raise unittest.SkipTest(f"vendor dump not present ({STOCK_DUMP}); stock migration tests skipped")
    with open(STOCK_DUMP, "rb") as f:
        return bytearray(f.read())


def fix_devcfg_checksum(img, addr):
    o = addr - wtimage.FLASH_BASE
    img[o + 0x83] = sum(img[o + 1:o + 0x83]) & 0xFF


class TestImages(unittest.TestCase):
    def test_crc32_check_value(self):
        self.assertEqual(wtimage.crc32(b"123456789"), 0xCBF43926)

    def test_layout(self):
        self.assertEqual(wtimage.DATA_REGION_SIZE, 13 * 1024)
        self.assertEqual(wtimage.LOG_ADDR, wtimage.CFG_BANK_ADDR[1] + wtimage.CFG_BANK_SIZE)
        self.assertEqual(wtimage.LOG_ADDR + wtimage.LOG_PAGES * 1024, wtimage.FLASH_BASE + wtimage.FLASH_SIZE)

    def test_prov_page_round_trip(self):
        page = wtimage.build_prov_page(KEY, "WTTB01234567890", 1, 0, bytes([1, 2, 3, 4, 5, 6]), 4117, 3059, 988, 2433)
        self.assertEqual(len(page), 1024)
        self.assertEqual(page[:4], b"PRV1")
        self.assertEqual(page[6:8], b"\x75\x0d")
        self.assertEqual(page[24:40], b"WTTB01234567890\0")
        self.assertEqual(page[40:48], bytes([1, 0, 1, 2, 3, 4, 5, 6]))
        self.assertEqual(struct.unpack_from("<4I", page, 48), (4117, 3059, 988, 2433))
        self.assertEqual(set(page[64:1020]), {0xFF})
        self.assertEqual(struct.unpack_from("<I", page, 1020)[0], zlib.crc32(page[:1020]))
        p = wtimage.parse_prov_page(page)
        self.assertEqual((p["key"], p["serial"], p["motor_reverse"], p["runs_r"]), (KEY, "WTTB01234567890", 1, 3059))
        bad = bytearray(page)
        bad[30] ^= 1
        with self.assertRaises(wtimage.ImageError):
            wtimage.parse_prov_page(bad)

    def test_bad_serial(self):
        for s in ("", "A" * 17, "WT:1", "WT 1"):
            with self.assertRaises(wtimage.ImageError):
                wtimage.build_prov_page(KEY, s, 0, 0)

    def test_config_defaults(self):
        b = wtimage.build_config()
        self.assertEqual(len(b), 256)
        self.assertEqual(wtimage.validate_config(b), [])
        self.assertEqual(b[0:8], bytes([0x43, 0x46, 1, 0, 0, 1, 0, 0]))   # 'CF', v1, 256, auto, 500k
        self.assertEqual(b[8:10], (1000).to_bytes(2, "little"))
        self.assertEqual(b[10:12], (2600).to_bytes(2, "little"))
        self.assertEqual(b[12:14], (2300).to_bytes(2, "little"))
        self.assertEqual(b[26:28], (1800).to_bytes(2, "little"))
        self.assertEqual(b[28:32], bytes([20, 4, 0, 0]))
        self.assertEqual(b[32:48], bytes([0x45, 0x02, 2, 0xC0, 0x40, 0x80, 0, 1, 1, 0x0F, 2, 1, 0xF4, 0x01, 0, 0]))
        self.assertEqual(b[32 + 16 + 3], 0x30)                               # rule 1 (FR) mask
        self.assertEqual(b[32 + 16 + 6], 1)                                  # rule 1 side R
        self.assertEqual(b[32 + 48:32 + 54], bytes([0x45, 0x02, 2, 0x03, 0x01, 0x02]))   # rule 3 (RR)
        self.assertEqual(b[96:224], bytes(128))                              # rules 4..11 empty
        self.assertEqual(b[224:240], bytes([0x08, 0x02, 6, 2, 1, 0, 100, 0, 0xF4, 0x01, 0xDC, 0x05, 0, 0, 0, 0]))
        self.assertEqual(b[240:252], bytes(12))                              # options 0 + reserved
        self.assertEqual(struct.unpack_from("<I", b, 252)[0], zlib.crc32(b[:252]))

    def test_config_validation(self):
        good = wtimage.build_config()

        def mutate(off, val, fmt="B", fix_crc=True):
            b = bytearray(good)
            struct.pack_into("<" + fmt, b, off, val)
            if fix_crc:
                struct.pack_into("<I", b, 252, wtimage.crc32(b[:252]))
            return wtimage.validate_config(b)
        self.assertEqual(mutate(6, 3), [])
        for off, val, fmt in ((6, 4, "B"), (7, 3, "B"), (10, 3501, "H"), (26, 299, "H"), (26, 7201, "H"),
                              (28, 25, "B"), (29, 13, "B"), (32 + 6, 3, "B"), (32 + 7, 2, "B"), (227, 3, "B"),
                              (240, 4, "B")):
            self.assertTrue(mutate(off, val, fmt), (off, val))
        self.assertEqual(mutate(240, 1), [])
        self.assertEqual(mutate(240, 3), [])
        self.assertEqual(mutate(32 + 16 * 5 + 6, 9), [])                    # rule beyond n_rules not checked
        self.assertEqual(mutate(10, 2000, "H", fix_crc=False), ["bad crc32"])
        self.assertEqual(mutate(0, 0x4644, "H"), ["bad magic/version/size"])
        with self.assertRaises(wtimage.ImageError):
            wtimage.build_config(max_run_ms=4000)

    def test_data_region(self):
        cfg = wtimage.build_config(mode=3)
        r = wtimage.build_data_region(cfg)
        self.assertEqual(len(r), 13312)
        self.assertEqual(r[:256], cfg)
        self.assertEqual(set(r[256:]), {0xFF})


class TestTrailer(unittest.TestCase):
    def test_trailer(self):
        import hashlib
        import hmac
        key = bytes(range(16))
        img = bytes((i * 7) & 0xFF for i in range(0x800))
        t = wtimage.build_trailer(img, key, seq=3)
        self.assertEqual(len(t), 1024)
        magic, seq, size, crc = struct.unpack_from("<IIII", t, 0)
        self.assertEqual((magic, seq, size, crc), (0x54534E49, 3, 0x800, wtimage.crc32(img)))
        self.assertEqual(t[16:48], hmac.new(key, img, hashlib.sha256).digest())
        self.assertEqual(t[48:0x46], b"\xff" * (0x46 - 48))
        self.assertEqual(t[0x46:0x48], b"\0\0")
        self.assertEqual(t[0x48:], b"\xff" * (1024 - 0x48))
        u = wtimage.build_trailer(img, key, confirmed=False)
        self.assertEqual(u[0x46:0x48], b"\xff\xff")
        with self.assertRaises(wtimage.ImageError):
            wtimage.build_trailer(img + b"\0", key)
        with self.assertRaises(wtimage.ImageError):
            wtimage.build_trailer(img, key, seq=0)


class TestMigration(unittest.TestCase):
    def setUp(self):
        self.img = load_dump()

    def test_stock_values(self):
        m = migrate_stock.parse_readback(self.img)
        self.assertRegex(m.serial, r"^WTTB\d{11}$")  # real serial comes from the local (untracked) dump
        self.assertEqual(m.legacy_pin, bytes([1, 2, 3, 4, 5, 6]))
        self.assertEqual((m.motor_reverse, m.swap_sides, m.retract_mode, m.oc_index, m.disabled), (1, 0, 0, 3, False))
        self.assertEqual((m.runs_l, m.runs_r, m.timeouts_l, m.timeouts_r), (4117, 3059, 988, 2433))
        self.assertEqual(m.stats, {"supply_min_dv": 108, "supply_max_dv": 151, "temp_min_c": -1, "temp_max_c": 53,
                                   "sleep_days": 276})
        self.assertEqual(m.warnings, [])
        self.assertEqual(m.config_overrides(), dict(mode=0, bitrate_idx=0, oc_counts=2300, oc_hold_ms=80,
                                                    oc_blank_ms=800, dwell_ms=1000, retract_delay_ms=0))

    def refused(self, img, text):
        with self.assertRaises(migrate_stock.MigrationError) as cm:
            migrate_stock.parse_readback(img)
        self.assertIn(text, str(cm.exception))

    def test_bad_checksum_both_copies(self):
        for a in migrate_stock.DEVCFG_ADDR:
            self.img[a - wtimage.FLASH_BASE + 0x83] ^= 0xFF
        self.refused(self.img, "neither")

    def test_one_bad_copy_warns(self):
        self.img[migrate_stock.CANPROF_ADDR[0] - wtimage.FLASH_BASE + 0xE3] ^= 1
        m = migrate_stock.parse_readback(self.img)
        self.assertEqual(len(m.warnings), 1)
        self.assertIn("0x0801E400", m.warnings[0])

    def test_copies_differ(self):
        a = migrate_stock.DEVCFG_ADDR[1]
        self.img[a - wtimage.FLASH_BASE + 0x38] += 1
        fix_devcfg_checksum(self.img, a)
        self.refused(self.img, "differ")

    def test_wrong_motor_type(self):
        for a in migrate_stock.DEVCFG_ADDR:
            self.img[a - wtimage.FLASH_BASE + 0x82] = 2
            fix_devcfg_checksum(self.img, a)
        self.refused(self.img, "motor type")

    def test_other_checks(self):
        for off, val, text in ((0x52, 1, "aux"), (0x56, 0xC3, "database"), (0x50, 1, "profile 2"),
                               (0x5A, 2, "retract"), (0x01, 0, "settings-valid"), (0x04, 0, "serial")):
            img = bytearray(self.img)
            for a in migrate_stock.DEVCFG_ADDR:
                img[a - wtimage.FLASH_BASE + off] = val
                fix_devcfg_checksum(img, a)
            self.refused(img, text)

    def test_wrong_can_profile(self):
        for off, val, text in ((0x12, 0x80, "LT"), (0x04, 0x46, "ID"), (0x06, 1, "bit-rate"), (0x31, 1, "aux")):
            img = bytearray(self.img)
            for a in migrate_stock.CANPROF_ADDR:
                o = a - wtimage.FLASH_BASE
                img[o + off] = val
                img[o + 0xE3] = sum(img[o + 2:o + 0xE3]) & 0xFF
            self.refused(img, text)

    def test_disabled_and_retract_mode_1(self):
        for a in migrate_stock.DEVCFG_ADDR:
            o = a - wtimage.FLASH_BASE
            self.img[o + 0x4C] |= 0x10
            self.img[o + 0x5A] = 1
            self.img[o + 0x7F] = 0
            fix_devcfg_checksum(self.img, a)
        o = migrate_stock.parse_readback(self.img).config_overrides()
        self.assertEqual(o, dict(mode=3, bitrate_idx=0, oc_counts=1000, oc_hold_ms=20, oc_blank_ms=100,
                                 dwell_ms=0, retract_delay_ms=3000))
        self.assertEqual(wtimage.validate_config(wtimage.build_config(**o)), [])

    def test_archive(self):
        with tempfile.TemporaryDirectory() as d:
            paths = migrate_stock.archive_records(self.img, d)
            self.assertEqual(len(paths), 4)
            with open(os.path.join(d, "stock_devcfg_0801FC00.bin"), "rb") as f:
                self.assertEqual(f.read(), bytes(self.img[0x1FC00:0x1FC84]))


class TestProvision(unittest.TestCase):
    def test_keystore_merge(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "sub", "devices.json")
            os.makedirs(os.path.dirname(path))
            with open(path, "w") as f:
                json.dump({"OTHER": {"key": "aa" * 16, "x": 1}, "S1": {"key": "bb" * 16, "note": "keep"}}, f)
            now = datetime.datetime(2026, 12, 19, 12, 0, tzinfo=datetime.timezone.utc)
            provision.store_key(path, "S1", KEY, "00:10:80:12:34:56", now=now)
            provision.store_key(path, "S2", KEY)
            self.assertEqual(stat.S_IMODE(os.stat(path).st_mode), 0o600)
            with open(path) as f:
                s = json.load(f)
            self.assertEqual(s["OTHER"], {"key": "aa" * 16, "x": 1})
            self.assertEqual(s["S1"], {"key": KEY.hex(), "note": "keep", "address": "00:10:80:12:34:56",
                                       "hw_id": 3445, "provisioned": "2026-12-19T12:00:00+00:00"})
            self.assertIsNone(s["S2"]["address"])
            self.assertEqual(os.listdir(os.path.dirname(path)), ["devices.json"])   # no temp files left

    def run_cli(self, *args):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = provision.main(list(args))
        return rc, out.getvalue(), err.getvalue()

    def test_no_stock_cli(self):
        with tempfile.TemporaryDirectory() as d:
            ks, out = os.path.join(d, "ks", "devices.json"), os.path.join(d, "out")
            rc, so, _ = self.run_cli("--no-stock", "--serial", "SIM0001", "--motor-reverse", "0", "--swap-sides", "1",
                                     "--key", KEY.hex(), "--out", out, "--keystore", ks)
            self.assertEqual(rc, 0)
            self.assertIn(f"wt1:SIM0001:{KEY.hex()}", so)
            self.assertIn("\u2588", so)
            with open(os.path.join(out, "prov_page.bin"), "rb") as f:
                p = wtimage.parse_prov_page(f.read())
            self.assertEqual((p["key"], p["swap_sides"]), (KEY, 1))
            with open(os.path.join(out, "provision.json")) as f:
                self.assertNotIn(KEY.hex(), f.read())
            # a different key for the same serial is refused, reuse works
            rc, _, err = self.run_cli("--no-stock", "--serial", "SIM0001", "--motor-reverse", "0", "--swap-sides",
                                      "1", "--out", out, "--keystore", ks)
            self.assertEqual(rc, 2)
            self.assertIn("different key", err)
            rc, so, _ = self.run_cli("--no-stock", "--serial", "SIM0001", "--motor-reverse", "0", "--swap-sides",
                                     "1", "--reuse-key", "--out", out, "--keystore", ks)
            self.assertEqual(rc, 0)
            self.assertIn(KEY.hex(), so)

    def test_stock_cli(self):
        load_dump()
        with tempfile.TemporaryDirectory() as d:
            ks, out = os.path.join(d, "devices.json"), os.path.join(d, "out")
            rc, so, _ = self.run_cli("--stock", STOCK_DUMP, "--out", out, "--keystore", ks,
                                     "--address", "00:10:80:12:34:56")
            self.assertEqual(rc, 0)
            with open(ks) as f:
                store = json.load(f)
                self.assertEqual(len(store), 1)
                entry = next(iter(store.values()))
            self.assertEqual(entry["address"], "00:10:80:12:34:56")
            self.assertIn(entry["key"], so)
            with open(os.path.join(out, "prov_page.bin"), "rb") as f:
                p = wtimage.parse_prov_page(f.read())
            self.assertEqual((p["motor_reverse"], p["runs_l"], p["timeouts_r"], p["legacy_pin"]),
                             (1, 4117, 2433, bytes([1, 2, 3, 4, 5, 6])))
            with open(os.path.join(out, "data_region.bin"), "rb") as f:
                region = f.read()
            with open(os.path.join(out, "config.bin"), "rb") as f:
                self.assertEqual(region[:256], f.read())
            self.assertEqual(region[:256], wtimage.build_config())   # stock unit = all defaults
            self.assertEqual(len(os.listdir(os.path.join(out, "stock"))), 5)


def fake_image(slot, version=0x010203, git=0xDEADBEEF, size=1024, length=None, **over):
    img = bytearray(b"\xff" * (length or size))
    struct.pack_into("<II", img, 0, 0x20004FF0, wtimage.SLOT_ADDR[slot] + 0x101)
    d = dict(magic=mkrelease.DESC_MAGIC, hw_id=wtimage.HW_ID, slot=slot, version=version, git=git, size=size)
    d.update(over)
    mkrelease.DESC.pack_into(img, 0x200, d["magic"], d["hw_id"], d["slot"], 0, d["version"], d["git"], d["size"])
    return bytes(img)


class TestRelease(unittest.TestCase):
    def build(self, d, a, b):
        for name, img in (("app_slotA.bin", a), ("app_slotB.bin", b)):
            with open(os.path.join(d, name), "wb") as f:
                f.write(img)
        return mkrelease.make_release(d, os.path.join(d, "out"))

    def test_release(self):
        with tempfile.TemporaryDirectory() as d:
            a, b = fake_image(0), fake_image(1, size=1100)
            path, manifest = self.build(d, a, b)
            self.assertTrue(path.endswith("wt-fw-1.2.3.zip"))
            with open(path, "rb") as f:
                first = f.read()
            with zipfile.ZipFile(path) as z:
                self.assertEqual(z.namelist(), ["app_slotA.bin", "app_slotB.bin", "manifest.json"])
                m = json.loads(z.read("manifest.json"))
                self.assertEqual(z.read("app_slotB.bin"), b)
            self.assertEqual(m, {"version": "1.2.3", "git": "deadbeef", "hw_id": 3445, "slots": {
                "A": {"file": "app_slotA.bin", "size": 1024, "sha256": hashlib.sha256(a).hexdigest()},
                "B": {"file": "app_slotB.bin", "size": 1100, "sha256": hashlib.sha256(b).hexdigest()}}})
            self.build(d, a, b)
            with open(path, "rb") as f:
                self.assertEqual(f.read(), first)                     # deterministic

    def test_release_refusals(self):
        cases = [(fake_image(0, magic=0), fake_image(1)), (fake_image(0, hw_id=1), fake_image(1)),
                 (fake_image(1), fake_image(1)), (fake_image(0, length=999), fake_image(1)),
                 (fake_image(0), fake_image(1, git=1)), (fake_image(0), fake_image(1, version=0x010204)),
                 (fake_image(0), fake_image(0))]
        for a, b in cases:
            with tempfile.TemporaryDirectory() as d, self.assertRaises(mkrelease.ReleaseError):
                self.build(d, a, b)


class TestQR(unittest.TestCase):
    def test_rs_known_answers(self):
        # ISO/IEC 18004 Annex I: "01234567", version 1-M
        data = [16, 32, 12, 86, 97, 128, 236, 17, 236, 17, 236, 17, 236, 17, 236, 17]
        self.assertEqual(qrtext.rs_ecc(data, 10), [165, 36, 212, 193, 237, 54, 199, 135, 44, 85])
        # thonky.com tutorial: "HELLO WORLD", version 1-M
        data = [32, 91, 11, 120, 209, 114, 220, 77, 67, 64, 236, 17, 236, 17, 236, 17]
        self.assertEqual(qrtext.rs_ecc(data, 10), [196, 35, 39, 119, 235, 215, 231, 226, 93, 23])

    def test_format_and_version_info(self):
        table = {"L": ["111011111000100", "111001011110011", "111110110101010", "111100010011101",
                       "110011000101111", "110001100011000", "110110001000001", "110100101110110"],
                 "M": ["101010000010010", "101000100100101", "101111001111100", "101101101001011",
                       "100010111111001", "100000011001110", "100111110010111", "100101010100000"]}
        for ec, rows in table.items():
            for mask, bits in enumerate(rows):
                self.assertEqual(qrtext.format_bits(ec, mask), int(bits, 2), (ec, mask))
        self.assertEqual(qrtext.version_bits(7), 0b000111110010010100)
        self.assertEqual(qrtext.version_bits(10), 0b001010010011010011)

    def test_structure(self):
        payload = "wt1:WTTB01234567890:" + KEY.hex()
        m = qrtext.encode(payload)
        self.assertEqual(len(m), 33)                                  # 52 bytes -> version 4-M
        finder = [[max(abs(r - 3), abs(c - 3)) != 2 for c in range(7)] for r in range(7)]
        for r0, c0 in ((0, 0), (0, 26), (26, 0)):
            self.assertEqual([row[c0:c0 + 7] for row in m[r0:r0 + 7]], finder)
        self.assertEqual([m[6][i] for i in range(8, 25)], [i % 2 == 0 for i in range(8, 25)])
        self.assertTrue(m[33 - 8][8])                                 # dark module
        self.assertEqual([[m[r][c] for c in range(24, 29)] for r in range(24, 29)],   # alignment pattern at (26, 26)
                         [[max(abs(r - 2), abs(c - 2)) != 1 for c in range(5)] for r in range(5)])
        # both format copies agree and decode to EC level M with some mask
        a = [m[8][c] for c in (0, 1, 2, 3, 4, 5, 7, 8)] + [m[r][8] for r in (7, 5, 4, 3, 2, 1, 0)]
        b = [m[r][8] for r in range(32, 25, -1)] + [m[8][c] for c in range(25, 33)]
        self.assertEqual(a, b)
        fmt = int("".join("1" if x else "0" for x in a), 2)
        self.assertIn(fmt, [qrtext.format_bits("M", k) for k in range(8)])
        text = qrtext.render(m)
        self.assertEqual(len(text.splitlines()), (33 + 8 + 1) // 2)
        self.assertTrue(all(len(line) == 41 for line in text.splitlines()))

    def test_capacity_selection(self):
        self.assertEqual(len(qrtext.encode("x" * 14, "M")), 21)
        self.assertEqual(len(qrtext.encode("x" * 15, "M")), 25)
        self.assertEqual(len(qrtext.encode("x" * 17, "L")), 21)
        with self.assertRaises(ValueError):
            qrtext.encode("x" * 300, "M")

    @unittest.skipUnless(os.environ.get("WT_QR_SWIFT") and shutil.which("swift"),
                         "set WT_QR_SWIFT=1 on macOS to decode with CoreImage (slow)")
    def test_decode_with_coreimage(self):
        with tempfile.TemporaryDirectory() as d:
            cases = []
            for i, (v, ec, mask) in enumerate((v, ec, k) for v in (1, 4, 7, 10) for ec in "LM" for k in range(8)):
                text = ("wt1:SER%d:" % i + KEY.hex() * 20)[:qrtext.capacity(v, ec)]
                write_png(qrtext.encode(text, ec, v, mask), os.path.join(d, f"{i}.png"))
                cases.append(text)
            script = os.path.join(d, "dec.swift")
            with open(script, "w") as f:
                f.write(SWIFT_DECODER)
            out = subprocess.run(["swift", script, d, str(len(cases))], capture_output=True, text=True, check=True)
            self.assertEqual(out.stdout.splitlines(), cases)


def write_png(m, path, scale=6, quiet=4):
    n, size = len(m), (len(m) + 2 * quiet) * scale
    rows = b"".join(b"\0" + bytes(0 if 0 <= y // scale - quiet < n and 0 <= x // scale - quiet < n
                                  and m[y // scale - quiet][x // scale - quiet] else 255 for x in range(size))
                    for y in range(size))

    def chunk(t, data):
        return struct.pack(">I", len(data)) + t + data + struct.pack(">I", zlib.crc32(t + data))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 0, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


SWIFT_DECODER = """
import CoreImage
let dir = CommandLine.arguments[1], n = Int(CommandLine.arguments[2])!
let det = CIDetector(ofType: CIDetectorTypeQRCode, context: CIContext(),
                     options: [CIDetectorAccuracy: CIDetectorAccuracyHigh])!
for i in 0..<n {
  let img = CIImage(contentsOf: URL(fileURLWithPath: "\\(dir)/\\(i).png"))!
  print((det.features(in: img).first as? CIQRCodeFeature)?.messageString ?? "<none>")
}
"""


if __name__ == "__main__":
    unittest.main()
