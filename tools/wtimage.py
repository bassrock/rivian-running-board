"""Flash images shared by the host tools: layout constants, provisioning page, config blob v1, data region.

Normative source: fw/PROTOCOL_V2.md section 7. All multi-byte fields are little-endian.
"""
import struct
import zlib

# ---- flash layout (PROTOCOL_V2 section 7) -------------------------------------------------------------
FLASH_BASE = 0x08000000
FLASH_SIZE = 128 * 1024
PAGE_SIZE = 1024

PROV_ADDR = 0x08003000                 # page 12
SLOT_A_ADDR = 0x08003400               # pages 13..63, trailer 0x0800FC00
SLOT_B_ADDR = 0x08010000               # pages 64..114, trailer 0x0801C800
SLOT_ADDR = {0: SLOT_A_ADDR, 1: SLOT_B_ADDR}
SLOT_MAX_IMAGE = 50 * 1024
CFG_BANK_ADDR = (0x0801CC00, 0x0801D400)   # pages 115-116, 117-118
CFG_BANK_SIZE = 2 * PAGE_SIZE
LOG_ADDR = 0x0801DC00                  # pages 119..127
LOG_PAGES = 9
DATA_REGION_ADDR = CFG_BANK_ADDR[0]
DATA_REGION_SIZE = FLASH_BASE + FLASH_SIZE - DATA_REGION_ADDR   # 13 KB
SRAM_TOP_SP = 0x20004FF0               # initial SP must be <= this (handoff block above)

HW_ID = 0x0D75                         # 3445, "WT1075N"

PROV_MAGIC = 0x31565250                # 'PRV1'
PROV_VERSION = 1
PROV_SIZE = PAGE_SIZE

CFG_MAGIC = 0x4643                     # 'CF'
CFG_VERSION = 1
CFG_SIZE = 256
CFG_MAX_RULES = 12

MODES = {"auto": 0, "manual": 1, "observe": 2, "disabled": 3}


def crc32(data):
    """CRC-32/ISO-HDLC (zlib), the only CRC32 used by the protocol."""
    return zlib.crc32(bytes(data)) & 0xFFFFFFFF


class ImageError(ValueError):
    pass


def check_serial(serial):
    """Serial = stock BLE name: printable ASCII, 1..16 chars, no ':' (it is the QR field separator)."""
    if not isinstance(serial, str) or not 1 <= len(serial) <= 16:
        raise ImageError(f"serial must be 1..16 characters, got {serial!r}")
    if not all(0x21 <= ord(c) <= 0x7E for c in serial) or ":" in serial:
        raise ImageError(f"serial must be printable ASCII without spaces or ':', got {serial!r}")
    return serial


# ---- provisioning page ----------------------------------------------------------------------------------
_PROV_HDR = struct.Struct("<IHH16s16sBB6sIIII")   # 64 bytes


def build_prov_page(key, serial, motor_reverse, swap_sides, legacy_pin=b"\xff" * 6,
                    runs_l=0, runs_r=0, timeouts_l=0, timeouts_r=0):
    key = bytes(key)
    if len(key) != 16:
        raise ImageError("key must be 16 bytes")
    check_serial(serial)
    if motor_reverse not in (0, 1) or swap_sides not in (0, 1):
        raise ImageError("motor_reverse and swap_sides must be 0 or 1")
    legacy_pin = bytes(legacy_pin)
    if len(legacy_pin) != 6:
        raise ImageError("legacy_pin must be 6 bytes")
    hdr = _PROV_HDR.pack(PROV_MAGIC, PROV_VERSION, HW_ID, key, serial.encode("ascii"),
                         motor_reverse, swap_sides, legacy_pin, runs_l, runs_r, timeouts_l, timeouts_r)
    body = hdr + b"\xff" * (PROV_SIZE - 4 - len(hdr))
    return body + struct.pack("<I", crc32(body))


def parse_prov_page(page):
    page = bytes(page)
    if len(page) != PROV_SIZE:
        raise ImageError(f"provisioning page must be {PROV_SIZE} bytes")
    (magic, version, hw_id, key, serial, rev, swap, pin,
     rl, rr, tl, tr) = _PROV_HDR.unpack_from(page)
    if magic != PROV_MAGIC or version != PROV_VERSION or hw_id != HW_ID:
        raise ImageError("provisioning page: bad magic/version/hw_id")
    if struct.unpack_from("<I", page, 1020)[0] != crc32(page[:1020]):
        raise ImageError("provisioning page: bad crc32")
    return {"key": key, "serial": serial.rstrip(b"\0").decode("ascii"), "motor_reverse": rev,
            "swap_sides": swap, "legacy_pin": pin, "runs_l": rl, "runs_r": rr,
            "timeouts_l": tl, "timeouts_r": tr}


# ---- config blob v1 -------------------------------------------------------------------------------------
_CFG_HDR_FIELDS = ("magic", "version", "size", "mode", "bitrate_idx", "dwell_ms", "max_run_ms", "oc_counts",
                   "oc_hold_ms", "oc_blank_ms", "dead_ms", "weld_counts", "min_supply_dv", "silent_ms",
                   "silent_open_retract_s", "max_deploys_per_min", "n_rules", "retract_delay_ms")
_CFG_HDR = struct.Struct("<3H2B10H2BH")           # offsets 0..31
_RULE_FIELDS = ("id", "byte", "mask", "v_open", "v_closed", "side", "csum", "ctr_byte", "ctr_mask",
                "debounce", "enabled", "timeout_ms", "reserved")
_RULE = struct.Struct("<H10BHH")                   # 16 bytes
_SPEED_FIELDS = ("id", "byte", "len", "big_endian", "enabled", "scale_x100", "deploy_max_kph_x100",
                 "retract_above_kph_x100")
_SPEED = struct.Struct("<H4B3H4x")                 # 16 bytes
OFF_RULES, OFF_SPEED, OFF_OPTIONS, OFF_CRC = 32, 224, 240, 252
assert _CFG_HDR.size == OFF_RULES and _RULE.size == 16 and _SPEED.size == 16

SIDE_L, SIDE_R, SIDE_NONE = 0, 1, 2


def default_rules():
    """Rules 0..3: 0x245 byte 2, FL/FR/RL/RR 2-bit fields (open = 01, closed = 10)."""
    rules = []
    for shift, side in ((6, SIDE_L), (4, SIDE_R), (2, SIDE_L), (0, SIDE_R)):
        rules.append(dict(id=0x245, byte=2, mask=3 << shift, v_open=1 << shift, v_closed=2 << shift,
                          side=side, csum=1, ctr_byte=1, ctr_mask=0x0F, debounce=2, enabled=1,
                          timeout_ms=500, reserved=0))
    return rules


def default_config():
    return dict(magic=CFG_MAGIC, version=CFG_VERSION, size=CFG_SIZE, mode=MODES["auto"], bitrate_idx=0,
                dwell_ms=1000, max_run_ms=2600, oc_counts=2300, oc_hold_ms=80, oc_blank_ms=800, dead_ms=200,
                weld_counts=600, min_supply_dv=105, silent_ms=2000, silent_open_retract_s=1800,
                max_deploys_per_min=20, n_rules=4, retract_delay_ms=0, rules=default_rules(),
                speed=dict(id=0x208, byte=6, len=2, big_endian=1, enabled=0, scale_x100=100,
                           deploy_max_kph_x100=500, retract_above_kph_x100=1500),
                options=0)


def build_config(cfg=None, **overrides):
    """Config dict (default_config() + overrides) -> 256-byte blob with crc32. Validated before returning."""
    c = default_config() if cfg is None else dict(cfg)
    unknown = set(overrides) - set(c)
    if unknown:
        raise ImageError(f"unknown config fields: {sorted(unknown)}")
    c.update(overrides)
    rules = list(c["rules"])
    if len(rules) > CFG_MAX_RULES:
        raise ImageError("too many rules")
    blob = bytearray(CFG_SIZE)
    _CFG_HDR.pack_into(blob, 0, *(c[f] for f in _CFG_HDR_FIELDS))
    for i, r in enumerate(rules):
        _RULE.pack_into(blob, OFF_RULES + 16 * i, *(r.get(f, 0) for f in _RULE_FIELDS))
    _SPEED.pack_into(blob, OFF_SPEED, *(c["speed"][f] for f in _SPEED_FIELDS))
    blob[OFF_OPTIONS] = c["options"]
    struct.pack_into("<I", blob, OFF_CRC, crc32(blob[:OFF_CRC]))
    errors = validate_config(blob)
    if errors:
        raise ImageError("invalid config: " + "; ".join(errors))
    return bytes(blob)


def parse_config(blob):
    blob = bytes(blob)
    if len(blob) != CFG_SIZE:
        raise ImageError(f"config blob must be {CFG_SIZE} bytes")
    c = dict(zip(_CFG_HDR_FIELDS, _CFG_HDR.unpack_from(blob)))
    c["rules"] = [dict(zip(_RULE_FIELDS, _RULE.unpack_from(blob, OFF_RULES + 16 * i)))
                  for i in range(CFG_MAX_RULES)]
    c["speed"] = dict(zip(_SPEED_FIELDS, _SPEED.unpack_from(blob, OFF_SPEED)))
    c["options"] = blob[OFF_OPTIONS]
    c["crc32"] = struct.unpack_from("<I", blob, OFF_CRC)[0]
    return c


def validate_config(blob):
    """Return a list of problems (empty = valid): the CFG_COMMIT checks, integrity first, then ranges."""
    blob = bytes(blob)
    if len(blob) != CFG_SIZE:
        return [f"length {len(blob)} != {CFG_SIZE}"]
    c = parse_config(blob)
    if c["magic"] != CFG_MAGIC or c["version"] != CFG_VERSION or c["size"] != CFG_SIZE:
        return ["bad magic/version/size"]
    if c["crc32"] != crc32(blob[:OFF_CRC]):
        return ["bad crc32"]
    errs = []

    def need(ok, msg):
        if not ok:
            errs.append(msg)
    # Same checks as the firmware (fw/app/core/config.c cfg_check, PROTOCOL_V2.md section 7).
    def rng(name, lo, hi):
        need(lo <= c[name] <= hi, f"{name} {c[name]} outside {lo}..{hi}")
    need(c["mode"] <= 3, f"mode {c['mode']} > 3")
    need(c["bitrate_idx"] <= 2, f"bitrate_idx {c['bitrate_idx']} > 2")
    rng("dwell_ms", 0, 10000)
    rng("max_run_ms", 500, 3500)
    rng("oc_counts", 0, 2300)
    rng("oc_hold_ms", 5, 80)
    rng("oc_blank_ms", 0, 800)
    rng("dead_ms", 200, 2000)
    rng("weld_counts", 100, 4095)
    rng("min_supply_dv", 90, 150)
    rng("silent_ms", 500, 10000)
    if c["silent_open_retract_s"] != 0:      # 0 = never
        rng("silent_open_retract_s", 300, 7200)
    rng("max_deploys_per_min", 1, 24)
    need(c["n_rules"] <= CFG_MAX_RULES, f"n_rules {c['n_rules']} > {CFG_MAX_RULES}")
    rng("retract_delay_ms", 0, 10000)
    for i, r in enumerate(c["rules"][:min(c["n_rules"], CFG_MAX_RULES)]):
        need(r["id"] <= 0x7FF, f"rule {i}: id 0x{r['id']:x} > 0x7FF")
        need(r["byte"] <= 7, f"rule {i}: byte {r['byte']} > 7")
        need(r["side"] <= 2, f"rule {i}: side {r['side']} > 2")
        need(r["csum"] <= 1, f"rule {i}: csum {r['csum']} > 1")
        need(r["ctr_byte"] <= 7, f"rule {i}: ctr_byte {r['ctr_byte']} > 7")
        need(r["debounce"] <= 50, f"rule {i}: debounce {r['debounce']} > 50")
        need(r["enabled"] <= 1, f"rule {i}: enabled {r['enabled']} > 1")
        need(50 <= r["timeout_ms"] <= 10000, f"rule {i}: timeout_ms {r['timeout_ms']} outside 50..10000")
    sp = c["speed"]
    need(sp["id"] <= 0x7FF, f"speed rule id 0x{sp['id']:x} > 0x7FF")
    need(sp["len"] in (1, 2), f"speed rule len {sp['len']} not 1 or 2")
    need(sp["byte"] + sp["len"] <= 8, "speed rule field past byte 7")
    need(sp["big_endian"] <= 1 and sp["enabled"] <= 1, "speed rule big_endian/enabled not 0/1")
    need(c["options"] & ~3 == 0, f"options 0x{c['options']:02x}: only bits 0-1 are defined")
    return errs


# ---- slot trailer (first install over SWD) ---------------------------------------------------------------
INST_MAGIC = 0x54534E49                # 'INST'


def build_trailer(image, key, seq=1, confirmed=True):
    """1 KB trailer page for an image installed over SWD: install record (as FINISH writes it), tries unused,
    confirmed flag 0x0000 if confirmed (a bench/first install is known good), bad unset."""
    import hmac as _hmac
    import hashlib as _hashlib
    image = bytes(image)
    if len(bytes(key)) != 16:
        raise ImageError("key must be 16 bytes")
    if not 0x220 <= len(image) <= SLOT_MAX_IMAGE or len(image) % 2:
        raise ImageError(f"image length {len(image)} not even or outside 0x220..{SLOT_MAX_IMAGE}")
    if seq < 1:
        raise ImageError("seq starts at 1")
    tag = _hmac.new(bytes(key), image, _hashlib.sha256).digest()
    page = bytearray(b"\xff" * PAGE_SIZE)
    struct.pack_into("<IIII", page, 0, INST_MAGIC, seq, len(image), crc32(image))
    page[16:48] = tag
    if confirmed:
        struct.pack_into("<H", page, 0x46, 0)
    return bytes(page)


# ---- data region (config banks + event log) -----------------------------------------------------------
def build_data_region(config_blob):
    """13 KB image for 0x0801CC00..0x0801FFFF: config bank 0 slot 0 = blob, everything else erased (0xFF)."""
    if validate_config(config_blob):
        raise ImageError("refusing to place an invalid config blob")
    img = bytearray(b"\xff" * DATA_REGION_SIZE)
    img[:CFG_SIZE] = config_blob
    return bytes(img)
