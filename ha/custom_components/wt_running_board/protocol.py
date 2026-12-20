# Vendored from tools/wtctl/wtctl/protocol.py by tools/sync_ha_protocol.sh (repo rev cad2b52).
# Do not edit here: change the source and re-run the script.
"""WT open firmware BLE protocol v2: pure codec.

Normative reference: fw/PROTOCOL_V2.md. This module has no I/O and no third-party
dependencies (stdlib only) so it can be vendored by the Home Assistant integration.
All integers little-endian, all structs packed.
"""

from __future__ import annotations

import hashlib
import hmac as _hmac
import io
import json
import struct
import zipfile
from dataclasses import asdict, dataclass, field, fields, replace
from enum import IntEnum
from typing import Any, ClassVar

# --------------------------------------------------------------------------- constants

SERVICE_UUID = "0000ffe0-0000-1000-8000-00805f9b34fb"
CHAR_UUID = "0000ffe1-0000-1000-8000-00805f9b34fb"
NAME_PREFIX = "WTTB"

PROTO_MAJOR = 2
PROTO_MINOR = 0
HW_ID = 0x0D75

BLE_CHUNK = 20  # bytes per ATT write
BLE_GAP_S = 0.030  # minimum spacing between writes

MAX_PAYLOAD = 136
TAG_LEN = 4
RAW_MIN = 2 + TAG_LEN + 2  # type, seq, tag, crc
RAW_MAX = RAW_MIN + MAX_PAYLOAD  # 144
WIRE_MAX = RAW_MAX + 2  # COBS overhead (1) + delimiter (1)

DIR_CLIENT = 0x43  # 'C'
DIR_DEVICE = 0x44  # 'D'
CTR_WINDOW = 16
ZERO_TAG = b"\x00" * TAG_LEN

PAGE_SIZE = 1024
FRAG_SIZE = 128
FRAGS_PER_PAGE = PAGE_SIZE // FRAG_SIZE
MAX_IMAGE = 51200
MAX_PAGES = MAX_IMAGE // PAGE_SIZE  # 50
DESCRIPTOR_OFFSET = 0x200
DESCRIPTOR_MAGIC = 0x4D495457  # 'WTIM'
IMAGE_MIN_SIZE = 0x220

# Request timeouts (seconds), section 4.
TIMEOUT_DEFAULT = 1.5
RETRIES = 3


class MsgType(IntEnum):
    HELLO = 0x01
    AUTH = 0x02
    STATUS = 0x03
    MOVE = 0x04
    STOP = 0x05
    SET_MODE = 0x06
    CFG_GET = 0x07
    CFG_SET = 0x08
    CFG_COMMIT = 0x09
    LOG_READ = 0x0B
    BUS_HEALTH = 0x0C
    CAN_CENSUS = 0x0D
    CAN_SUBSCRIBE = 0x0E
    CAN_SNAPSHOT = 0x0F
    FW_INFO = 0x10
    CONFIRM = 0x11
    ENTER_DFU = 0x12
    REBOOT = 0x13
    SUBSCRIBE_STATUS = 0x14
    WAKE_TIMELINE = 0x15
    DFU_INFO = 0x20
    PAGE_CRCS = 0x21
    DATA = 0x22
    PAGE_END = 0x23
    FINISH = 0x24
    BOOT = 0x25
    EVT_EVENT = 0xC0
    EVT_STATUS = 0xC1
    EVT_CAN_RECORDS = 0xC2
    ERR = 0xFF


LONG_TIMEOUT_TYPES = {
    MsgType.CFG_COMMIT,
    MsgType.SET_MODE,
    MsgType.CONFIRM,
    MsgType.PAGE_END,
    MsgType.PAGE_CRCS,
}


def request_timeout(t: int) -> float:
    """Retransmission timeout for a request type (section 4)."""
    if t == MsgType.FINISH:
        return 6.0
    if t in LONG_TIMEOUT_TYPES:
        return 3.0
    return TIMEOUT_DEFAULT


def is_notification(t: int) -> bool:
    return 0xC0 <= t <= 0xCF


def is_response(t: int) -> bool:
    return t == MsgType.ERR or (0x80 <= t < 0xC0)


class ErrCode(IntEnum):
    UNSUPPORTED = 1
    AUTH = 2
    BAD_ARG = 3
    BUSY = 4
    STATE = 5
    FLASH = 6
    LOCKED = 7
    TOO_BIG = 8


class Mode(IntEnum):
    AUTO = 0
    MANUAL = 1
    OBSERVE = 2
    DISABLED = 3


class MotorState(IntEnum):
    UNKNOWN = 0
    DEPLOYING = 1
    DEPLOYED = 2
    RETRACTING = 3
    RETRACTED = 4
    FAULT = 5


class Fault(IntEnum):
    NONE = 0
    WELD = 1
    RATE = 2


class EndReason(IntEnum):
    NONE = 0
    TIMER = 1
    OVERCURRENT = 2
    STOP = 3
    INHIBIT = 4
    REVERSE = 5


class DoorState(IntEnum):
    INVALID = 0
    OPEN = 1
    CLOSED = 2
    INVALID3 = 3


class Direction(IntEnum):
    DEPLOY = 1
    RETRACT = 2


SIDE_LEFT = 0x01
SIDE_RIGHT = 0x02
SIDE_BOTH = 0x03
SIDES = {"left": SIDE_LEFT, "right": SIDE_RIGHT, "both": SIDE_BOTH}

CAP_APP = 1 << 0
CAP_DFU = 1 << 1
CAP_CAN_SUBSCRIBE = 1 << 2
CAP_CAN_SNAPSHOT = 1 << 3
CAP_EVENT_LOG = 1 << 4

CFG_COMMIT_WRITE = 0
CFG_COMMIT_DISCARD = 1
CFG_COMMIT_DEFAULTS = 2
CFG_REASONS = {0: "ok", 1: "crc/magic/version/size", 2: "range", 3: "flash"}

PAGE_END_STATUS = {0: "ok", 1: "missing frags", 2: "crc", 3: "flash"}
FINISH_STATUS = {0: "ok", 1: "tag", 2: "descriptor", 3: "vectors", 4: "flash"}

EVENT_TYPES = {
    1: "BOOT",
    2: "DOOR",
    3: "MOVE_START",
    4: "MOVE_END",
    5: "FAULT",
    6: "CAN_SILENT",
    7: "MODE",
    8: "CFG",
    9: "OTA",
    10: "SLEEP",
    11: "WAKE",
    12: "RULE_STALE",
    13: "SNAPSHOT",
    14: "TIMELINE",
    15: "TIMELINE_ID",
    16: "TIMELINE_DOOR",
}

# MOVE_START b: why the move started
MOVE_CAUSES = {0: "door", 1: "command", 2: "CAN-silent rule", 3: "reversal", 4: "boot recovery", 5: "speed rule"}
# SLEEP a
SLEEP_REASONS = {1: "bus idle"}
# WAKE a
WAKE_SOURCES = {0: "PA0", 1: "RTC listen heard traffic", 2: "reset/boot", 3: "CAN RX edge"}
# SNAPSHOT a, CAN_SNAPSHOT status `reason` (black box triggers; 0 = manual capture)
SNAP_REASONS = {
    0: "manual",
    1: "move by CAN-silent rule",
    2: "door rule timed out while deployed",
    3: "checksum/counter failure burst",
    4: "retract within 10 s of wake",
}
U16_NONE = 0xFFFF  # saturated "none" in WAKE latencies

RESET_REASONS = {
    0: "unknown",
    1: "power-on/brown-out",
    2: "reset pin",
    3: "software",
    4: "independent watchdog",
    5: "window watchdog",
    6: "low-power",
}

BITRATES = {0: 500_000, 1: 250_000, 2: 125_000}
DOOR_NAMES = ("FL", "FR", "RL", "RR")

# --------------------------------------------------------------------------- errors


class ProtocolError(Exception):
    """Malformed data."""


class FrameError(ProtocolError):
    """Bad COBS, length or CRC."""


class AuthError(ProtocolError):
    """Tag does not verify."""


# --------------------------------------------------------------------------- checksums


def crc16_ccitt_false(data: bytes, crc: int = 0xFFFF) -> int:
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else (crc << 1)
            crc &= 0xFFFF
    return crc


def crc32(data: bytes, crc: int = 0) -> int:
    """CRC-32/ISO-HDLC (zlib). Implemented here to stay dependency- and zlib-free."""
    crc ^= 0xFFFFFFFF
    for b in data:
        crc = _CRC32_TABLE[(crc ^ b) & 0xFF] ^ (crc >> 8)
    return crc ^ 0xFFFFFFFF


def _make_crc32_table() -> list[int]:
    table = []
    for i in range(256):
        c = i
        for _ in range(8):
            c = (c >> 1) ^ 0xEDB88320 if c & 1 else c >> 1
        table.append(c)
    return table


_CRC32_TABLE = _make_crc32_table()


def rivian_crc8(data: bytes) -> int:
    """CRC-8 poly 0x1D, init 0, no xorout (CAN checksum profile 1)."""
    crc = 0
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1D) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


def hmac_sha256(key: bytes, msg: bytes) -> bytes:
    return _hmac.new(key, msg, hashlib.sha256).digest()


# --------------------------------------------------------------------------- COBS


def cobs_encode(data: bytes) -> bytes:
    """Standard COBS: no trailing code byte after a final full (0xFF) block."""
    out = bytearray([0])
    code_idx = 0
    code = 1
    after_full_block = False
    for b in data:
        after_full_block = False
        if b == 0:
            out[code_idx] = code
            code_idx = len(out)
            out.append(0)
            code = 1
        else:
            out.append(b)
            code += 1
            if code == 0xFF:
                out[code_idx] = code
                code_idx = len(out)
                out.append(0)
                code = 1
                after_full_block = True
    if after_full_block:
        out.pop()
    else:
        out[code_idx] = code
    return bytes(out)


def cobs_decode(data: bytes) -> bytes:
    out = bytearray()
    i = 0
    n = len(data)
    while i < n:
        code = data[i]
        if code == 0:
            raise FrameError("zero byte inside COBS block")
        i += 1
        end = i + code - 1
        if end > n:
            raise FrameError("COBS block overruns input")
        chunk = data[i:end]
        if 0 in chunk:
            raise FrameError("zero byte inside COBS block")
        out += chunk
        i = end
        if code != 0xFF and i < n:
            out.append(0)
    return bytes(out)


# --------------------------------------------------------------------------- framing


@dataclass
class Frame:
    type: int
    seq: int
    payload: bytes
    tag: bytes = ZERO_TAG
    ctr: int | None = None  # counter that verified the tag (None = zero-tag / unverified)

    @property
    def zero_tag(self) -> bool:
        return self.tag == ZERO_TAG


def encode_raw(t: int, seq: int, payload: bytes, tag: bytes) -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ProtocolError(f"payload too long ({len(payload)} > {MAX_PAYLOAD})")
    if len(tag) != TAG_LEN:
        raise ProtocolError("tag must be 4 bytes")
    body = bytes([t & 0xFF, seq & 0xFF]) + bytes(payload) + bytes(tag)
    return body + struct.pack("<H", crc16_ccitt_false(body))


def decode_raw(raw: bytes) -> Frame:
    if not RAW_MIN <= len(raw) <= RAW_MAX:
        raise FrameError(f"bad raw length {len(raw)}")
    body, crc = raw[:-2], struct.unpack("<H", raw[-2:])[0]
    if crc16_ccitt_false(body) != crc:
        raise FrameError("bad CRC")
    return Frame(body[0], body[1], bytes(body[2:-TAG_LEN]), bytes(body[-TAG_LEN:]))


def wire(raw: bytes) -> bytes:
    return cobs_encode(raw) + b"\x00"


class Deframer:
    """Splits a byte stream on 0x00 and yields decoded raw frames (COBS undone, CRC checked)."""

    def __init__(self) -> None:
        self._buf = bytearray()
        self.bad = 0
        self.good = 0

    def reset(self) -> None:
        self._buf.clear()

    def feed(self, data: bytes) -> list[Frame]:
        frames: list[Frame] = []
        for b in data:
            if b != 0:
                self._buf.append(b)
                if len(self._buf) > WIRE_MAX * 2:  # garbage without delimiter
                    self._buf.clear()
                    self.bad += 1
                continue
            chunk = bytes(self._buf)
            self._buf.clear()
            if not chunk:
                continue  # empty frame
            try:
                frames.append(decode_raw(cobs_decode(chunk)))
                self.good += 1
            except FrameError:
                self.bad += 1
        return frames


# --------------------------------------------------------------------------- session


def derive_session_key(key: bytes, cn: bytes, dn: bytes) -> bytes:
    return hmac_sha256(key, b"s" + cn + dn)


def device_nonce(key: bytes, cn: bytes, n: int, entropy: bytes) -> bytes:
    return hmac_sha256(key, b"n" + cn + struct.pack("<I", n) + entropy)[:8]


def compute_tag(ks: bytes, direction: int, ctr: int, t: int, seq: int, payload: bytes) -> bytes:
    msg = bytes([direction]) + struct.pack("<I", ctr & 0xFFFFFFFF) + bytes([t & 0xFF, seq & 0xFF]) + payload
    return hmac_sha256(ks, msg)[:TAG_LEN]


class Session:
    """Per-session counter and tag state for one endpoint.

    role "client" sends with dir 'C' and receives 'D'; role "device" the opposite.
    """

    def __init__(self, key: bytes, role: str = "client") -> None:
        if len(key) != 16:
            raise ValueError("device key must be 16 bytes")
        if role not in ("client", "device"):
            raise ValueError("role must be client or device")
        self.key = bytes(key)
        self.role = role
        self.tx_dir = DIR_CLIENT if role == "client" else DIR_DEVICE
        self.rx_dir = DIR_DEVICE if role == "client" else DIR_CLIENT
        self.ks: bytes | None = None
        self.tx_ctr = 0
        self.last_rx = 0
        self.lost = 0  # frames skipped in the rx counter window, cumulative per session

    @property
    def established(self) -> bool:
        return self.ks is not None

    def start(self, cn: bytes, dn: bytes) -> None:
        self.ks = derive_session_key(self.key, cn, dn)
        self.tx_ctr = 0
        self.last_rx = 0
        self.lost = 0

    def clear(self) -> None:
        self.ks = None
        self.tx_ctr = 0
        self.last_rx = 0
        self.lost = 0

    def sign(self, t: int, seq: int, payload: bytes) -> bytes:
        if self.ks is None:
            raise AuthError("no session")
        self.tx_ctr += 1
        return compute_tag(self.ks, self.tx_dir, self.tx_ctr, t, seq, payload)

    def verify(self, t: int, seq: int, payload: bytes, tag: bytes) -> int:
        """Return the accepted counter or raise AuthError. Updates last_rx on success."""
        if self.ks is None:
            raise AuthError("no session")
        for ctr in range(self.last_rx + 1, self.last_rx + CTR_WINDOW + 1):
            if _hmac.compare_digest(compute_tag(self.ks, self.rx_dir, ctr, t, seq, payload), tag):
                self.lost += ctr - self.last_rx - 1
                self.last_rx = ctr
                return ctr
        raise AuthError("tag does not verify")

    def encode(self, t: int, seq: int, payload: bytes = b"", *, zero_tag: bool = False) -> bytes:
        """Build wire bytes for one frame (tagged unless zero_tag)."""
        tag = ZERO_TAG if zero_tag else self.sign(t, seq, payload)
        return wire(encode_raw(t, seq, payload, tag))

    def accept(self, frame: Frame) -> Frame:
        frame.ctr = self.verify(frame.type, frame.seq, frame.payload, frame.tag)
        return frame


# --------------------------------------------------------------------------- message structs


class Msg:
    """Base for fixed-layout messages. Subclasses set FMT and dataclass fields in order."""

    FMT: ClassVar[str] = ""

    def encode(self) -> bytes:
        return struct.pack("<" + self.FMT, *[getattr(self, f.name) for f in fields(self)])  # type: ignore[arg-type]

    @classmethod
    def decode(cls, payload: bytes):
        size = struct.calcsize("<" + cls.FMT)
        if len(payload) < size:
            raise ProtocolError(f"{cls.__name__}: payload {len(payload)} < {size}")
        return cls(*struct.unpack_from("<" + cls.FMT, payload))  # type: ignore[call-arg]

    def to_dict(self) -> dict[str, Any]:
        d = asdict(self)  # type: ignore[call-overload]
        return {k: (v.hex() if isinstance(v, bytes) else v) for k, v in d.items()}


@dataclass
class Empty(Msg):
    FMT: ClassVar[str] = ""


@dataclass
class Ok(Msg):
    FMT: ClassVar[str] = "B"
    ok: int = 0


@dataclass
class Err(Msg):
    FMT: ClassVar[str] = "BB"
    req_type: int = 0
    code: int = 0

    @property
    def name(self) -> str:
        try:
            return ErrCode(self.code).name
        except ValueError:
            return f"code {self.code}"


@dataclass
class HelloReq(Msg):
    cn: bytes = b"\x00" * 8

    def encode(self) -> bytes:
        if len(self.cn) != 8:
            raise ProtocolError("cn must be 8 bytes")
        return bytes(self.cn)

    @classmethod
    def decode(cls, payload: bytes) -> HelloReq:
        if len(payload) < 8:
            raise ProtocolError("HELLO: short")
        return cls(bytes(payload[:8]))


@dataclass
class HelloResp(Msg):
    FMT: ClassVar[str] = "8sBBBIHII16s"
    dn: bytes = b"\x00" * 8
    proto_major: int = PROTO_MAJOR
    proto_minor: int = PROTO_MINOR
    mode: int = 0
    caps: int = 0
    hw_id: int = HW_ID
    fw_version: int = 0
    git: int = 0
    serial_raw: bytes = b"\x00" * 16

    @property
    def serial(self) -> str:
        return self.serial_raw.split(b"\x00", 1)[0].decode("ascii", "replace")

    @classmethod
    def make(cls, dn: bytes, serial: str, **kw: Any) -> HelloResp:
        return cls(dn=dn, serial_raw=serial.encode()[:16].ljust(16, b"\x00"), **kw)

    def to_dict(self) -> dict[str, Any]:
        d = super().to_dict()
        d["serial"] = self.serial
        d["fw_version_str"] = version_str(self.fw_version)
        return d


@dataclass
class MoveReq(Msg):
    FMT: ClassVar[str] = "BBB"
    side_mask: int = SIDE_BOTH
    dir: int = Direction.DEPLOY
    force: int = 0


@dataclass
class StopReq(Msg):
    FMT: ClassVar[str] = "B"
    side_mask: int = SIDE_BOTH


@dataclass
class SetModeReq(Msg):
    FMT: ClassVar[str] = "B"
    mode: int = 0


@dataclass
class CfgGetReq(Msg):
    FMT: ClassVar[str] = "HB"
    offset: int = 0
    length: int = 128


@dataclass
class CfgGetResp(Msg):
    offset: int = 0
    data: bytes = b""

    def encode(self) -> bytes:
        return struct.pack("<H", self.offset) + bytes(self.data)

    @classmethod
    def decode(cls, payload: bytes) -> CfgGetResp:
        if len(payload) < 2:
            raise ProtocolError("CFG_GET: short")
        return cls(struct.unpack_from("<H", payload)[0], bytes(payload[2:]))


@dataclass
class CfgSetReq(Msg):
    offset: int = 0
    data: bytes = b""

    def encode(self) -> bytes:
        if not 1 <= len(self.data) <= 128 or self.offset + len(self.data) > 256:
            raise ProtocolError("CFG_SET: bad range")
        return struct.pack("<H", self.offset) + bytes(self.data)

    @classmethod
    def decode(cls, payload: bytes) -> CfgSetReq:
        if len(payload) < 3:
            raise ProtocolError("CFG_SET: short")
        return cls(struct.unpack_from("<H", payload)[0], bytes(payload[2:]))


@dataclass
class CfgCommitReq(Msg):
    FMT: ClassVar[str] = "B"
    action: int = CFG_COMMIT_WRITE


@dataclass
class CfgCommitResp(Msg):
    FMT: ClassVar[str] = "BB"
    ok: int = 0
    reason: int = 0


@dataclass
class LogReadReq(Msg):
    FMT: ClassVar[str] = "IB"
    from_seq: int = 0
    max: int = 7


@dataclass
class LogRecord(Msg):
    FMT: ClassVar[str] = "IIBBHI"
    time_s: int = 0
    seq: int = 0
    type: int = 0
    side: int = 0
    a: int = 0
    b: int = 0

    SIZE: ClassVar[int] = 16

    @property
    def type_name(self) -> str:
        return EVENT_TYPES.get(self.type, f"T{self.type}")

    # -- typed views of `b` for the record types that pack several values into it
    @property
    def wake_frame_ms(self) -> int | None:
        """WAKE: ms from the wake to the first CAN frame (None = none within 65.5 s)."""
        v = self.b & 0xFFFF
        return None if v == U16_NONE else v

    @property
    def wake_door_ms(self) -> int | None:
        """WAKE: ms from the wake to the first valid door reading (None = none within 65.5 s)."""
        v = self.b >> 16
        return None if v == U16_NONE else v

    @property
    def raw_door_bytes(self) -> list[int]:
        """CAN_SILENT: last accepted raw door byte of rules 0..3."""
        return [(self.b >> (8 * i)) & 0xFF for i in range(4)]

    def details(self) -> dict[str, Any]:
        """Decoded fields for the newer record types (for JSON output and UIs); {} for the others."""
        t = self.type
        if t == 3:
            return {"dir": _enum_name(Direction, self.a), "cause": MOVE_CAUSES.get(self.b, self.b)}
        if t == 6:
            return {"lost": bool(self.a), "raw_door_bytes": self.raw_door_bytes}
        if t == 10:
            return {"reason": SLEEP_REASONS.get(self.a, self.a), "ms_since_last_frame": self.b}
        if t == 11:
            return {
                "source": WAKE_SOURCES.get(self.a, self.a),
                "first_frame_ms": self.wake_frame_ms,
                "first_door_ms": self.wake_door_ms,
            }
        if t == 12:
            return {
                "rule": self.side,
                "stale": bool(self.a),
                "door": _enum_name(DoorState, self.b & 0xFF),
                "raw": (self.b >> 8) & 0xFF,
            }
        if t == 13:
            return {"reason": SNAP_REASONS.get(self.a, self.a), "frames": self.b}
        if t == 14:
            return {
                "ids": self.side,
                "door_valid_ms": None if self.a == 0xFFFF else self.a,
                "door_frame_ms": None if (self.b >> 16) == 0xFFFF else self.b >> 16,
                "trigger": TL_TRIGGERS.get(self.b & 0xFF, self.b & 0xFF),
                "doors": (self.b >> 8) & 0xFF,
            }
        if t == 15:
            return {"index": self.side, "id": self.a, "dt_ms": self.b & 0xFFFF,
                    "data01": [(self.b >> 16) & 0xFF, (self.b >> 24) & 0xFF]}
        if t == 16:
            none = (self.b & 0xFFFF) == 0xFFFF
            return {
                "door_frames": self.side,
                "before_valid_field_invalid": self.a & 0x3F,
                "before_valid_counter_repeat": (self.a >> 6) & 0x1F,
                "before_valid_bad_checksum": (self.a >> 11) & 0x1F,
                "first_dt_ms": None if none else self.b & 0xFFFF,
                "first_flags": None if none else df_flags_str((self.b >> 16) & 0xFF),
                "first_byte2": None if none else (self.b >> 24) & 0xFF,
            }
        return {}

    def describe(self) -> str:
        t = self.type
        if t == 1:
            return f"boot ({RESET_REASONS.get(self.a, self.a)}) fw={version_str(self.b)}"
        if t == 2:
            return f"door {_rule_name(self.side)} -> {_enum_name(DoorState, self.a)}"
        if t == 3:
            return (
                f"move start {_side_name(self.side)} {_enum_name(Direction, self.a)}"
                f" (cause: {MOVE_CAUSES.get(self.b, f'cause {self.b}')})"
            )
        if t == 4:
            return (
                f"move end {_side_name(self.side)} {_enum_name(EndReason, self.a)}"
                f" peak={self.b >> 16} dur={self.b & 0xFFFF}ms"
            )
        if t == 5:
            return f"fault {_side_name(self.side)} {_enum_name(Fault, self.a)}"
        if t == 6:
            raw = " ".join(f"{n}={v:02x}" for n, v in zip(DOOR_NAMES, self.raw_door_bytes))
            return f"CAN silent (last door bytes {raw})" if self.a else f"CAN back (door bytes {raw})"
        if t == 7:
            return f"mode {_enum_name(Mode, self.a)}"
        if t == 8:
            return f"config {CFG_REASONS.get(self.a, self.a)}"
        if t == 9:
            what = "OTA confirmed" if self.a == 0 else "OTA rollback" if self.a == 1 else f"OTA a={self.a}"
            return f"{what} slot {SLOT_NAMES.get(self.side, self.side)} seq={self.b}"
        if t == 10:
            return f"sleep ({SLEEP_REASONS.get(self.a, f'reason {self.a}')}), last CAN frame {_ms(self.b)} before"
        if t == 11:
            f, d = self.wake_frame_ms, self.wake_door_ms
            return (
                f"wake ({WAKE_SOURCES.get(self.a, f'source {self.a}')}):"
                f" first CAN frame {'none' if f is None else _ms(f)},"
                f" first valid door {'none' if d is None else _ms(d)}"
            )
        if t == 12:
            door = _enum_name(DoorState, self.b & 0xFF)
            raw = (self.b >> 8) & 0xFF
            if self.a:
                return f"rule {_rule_name(self.side)} stale (bus alive), last valid {door}, raw {raw:02x}"
            return f"rule {_rule_name(self.side)} valid again: {door}, raw {raw:02x}"
        if t == 13:
            return f"CAN snapshot frozen: {SNAP_REASONS.get(self.a, f'reason {self.a}')}, {self.b} frames in ring"
        if t == 14:
            d = self.details()
            dv = "none" if d["door_valid_ms"] is None else _ms(d["door_valid_ms"])
            df = "none" if d["door_frame_ms"] is None else _ms(d["door_frame_ms"])
            return f"wake timeline ({d['trigger']}): {self.side} ids, first door frame {df}, first valid door {dv}"
        if t == 15:
            return (f"  timeline #{self.side}: 0x{self.a:03x} at {self.b & 0xFFFF} ms,"
                    f" data {(self.b >> 16) & 0xFF:02x} {(self.b >> 24) & 0xFF:02x}")
        if t == 16:
            d = self.details()
            first = ("none" if d["first_dt_ms"] is None else
                     f"first at {d['first_dt_ms']} ms ({d['first_flags']}, byte2 {d['first_byte2']:02x})")
            return (f"  timeline door frames: {self.side}, {first}; before the first valid reading:"
                    f" {d['before_valid_field_invalid']} field invalid, {d['before_valid_counter_repeat']} counter"
                    f" repeat, {d['before_valid_bad_checksum']} bad checksum")
        return f"type={t} side={self.side} a={self.a} b={self.b}"


@dataclass
class LogReadResp(Msg):
    head: int = 0
    oldest: int = 0
    records: list[LogRecord] = field(default_factory=list)

    def encode(self) -> bytes:
        return struct.pack("<IIB", self.head, self.oldest, len(self.records)) + b"".join(
            r.encode() for r in self.records
        )

    @classmethod
    def decode(cls, payload: bytes) -> LogReadResp:
        if len(payload) < 9:
            raise ProtocolError("LOG_READ: short")
        head, oldest, n = struct.unpack_from("<IIB", payload)
        if len(payload) < 9 + 16 * n:
            raise ProtocolError("LOG_READ: truncated records")
        recs = [LogRecord.decode(payload[9 + 16 * i : 25 + 16 * i]) for i in range(n)]
        return cls(head, oldest, recs)


@dataclass
class RuleHealth:
    age_ms: int
    val: int
    csum_fail: int
    ctr_fail: int


@dataclass
class BusHealth(Msg):
    bitrate_idx: int = 0
    fps: int = 0
    last_age_ms: int = 0
    rec: int = 0
    tec: int = 0
    lec: int = 0
    overruns: int = 0
    frames: int = 0
    rules: list[RuleHealth] = field(default_factory=list)
    # diagnostics extension (2026-12-19); None when the firmware does not send it
    wakes: int | None = None
    sleeps: int | None = None
    silent_episodes: int | None = None
    longest_silent_ms: int | None = None
    stale_episodes: list[int] | None = None  # per rule, saturating at 255

    _HDR: ClassVar[str] = "<BHHBBBIIB"
    _EXT: ClassVar[str] = "<IIII"

    @property
    def has_extension(self) -> bool:
        return self.wakes is not None

    def encode(self) -> bytes:
        out = struct.pack(
            self._HDR,
            self.bitrate_idx,
            self.fps,
            self.last_age_ms,
            self.rec,
            self.tec,
            self.lec,
            self.overruns,
            self.frames,
            len(self.rules),
        )
        for r in self.rules:
            out += struct.pack("<HBHH", r.age_ms, r.val, r.csum_fail, r.ctr_fail)
        if self.has_extension:
            out += struct.pack(
                self._EXT, self.wakes or 0, self.sleeps or 0, self.silent_episodes or 0, self.longest_silent_ms or 0
            )
            stale = list(self.stale_episodes or [])
            out += bytes((stale + [0] * len(self.rules))[: len(self.rules)])
        return out

    @classmethod
    def decode(cls, payload: bytes) -> BusHealth:
        hdr = struct.calcsize(cls._HDR)
        if len(payload) < hdr:
            raise ProtocolError("BUS_HEALTH: short")
        v = struct.unpack_from(cls._HDR, payload)
        n = v[8]
        if len(payload) < hdr + 7 * n:
            raise ProtocolError("BUS_HEALTH: truncated")
        rules = [RuleHealth(*struct.unpack_from("<HBHH", payload, hdr + 7 * i)) for i in range(n)]
        h = cls(*v[:8], rules=rules)
        x = hdr + 7 * n
        if len(payload) >= x + 16 + n:  # extension present (longer responses are accepted)
            h.wakes, h.sleeps, h.silent_episodes, h.longest_silent_ms = struct.unpack_from(cls._EXT, payload, x)
            h.stale_episodes = list(payload[x + 16 : x + 16 + n])
        return h

    def to_dict(self) -> dict[str, Any]:
        d = super().to_dict()
        if not self.has_extension:
            for k in ("wakes", "sleeps", "silent_episodes", "longest_silent_ms", "stale_episodes"):
                d.pop(k)
        return d


@dataclass
class CensusEntry:
    id: int
    count: int
    period_ms: int
    dlc: int
    data: bytes


@dataclass
class CanCensusReq(Msg):
    FMT: ClassVar[str] = "B"
    start: int = 0


@dataclass
class CanCensusResp(Msg):
    total: int = 0
    start: int = 0
    entries: list[CensusEntry] = field(default_factory=list)

    def encode(self) -> bytes:
        out = struct.pack("<BBB", self.total, self.start, len(self.entries))
        for e in self.entries:
            out += struct.pack("<HIHB8s", e.id, e.count, e.period_ms, e.dlc, bytes(e.data).ljust(8, b"\x00"))
        return out

    @classmethod
    def decode(cls, payload: bytes) -> CanCensusResp:
        if len(payload) < 3:
            raise ProtocolError("CAN_CENSUS: short")
        total, start, n = struct.unpack_from("<BBB", payload)
        if len(payload) < 3 + 17 * n:
            raise ProtocolError("CAN_CENSUS: truncated")
        entries = [CensusEntry(*struct.unpack_from("<HIHB8s", payload, 3 + 17 * i)) for i in range(n)]
        return cls(total, start, entries)


@dataclass
class CanSubscription:
    id: int
    change_mask: bytes = b"\xff" * 8
    min_interval_ms: int = 0


@dataclass
class CanSubscribeReq(Msg):
    entries: list[CanSubscription] = field(default_factory=list)

    def encode(self) -> bytes:
        if len(self.entries) > 8:
            raise ProtocolError("CAN_SUBSCRIBE: at most 8 ids")
        out = bytes([len(self.entries)])
        for e in self.entries:
            out += struct.pack("<H8sH", e.id, bytes(e.change_mask).ljust(8, b"\x00"), e.min_interval_ms)
        return out

    @classmethod
    def decode(cls, payload: bytes) -> CanSubscribeReq:
        if not payload:
            raise ProtocolError("CAN_SUBSCRIBE: short")
        n = payload[0]
        if len(payload) < 1 + 12 * n:
            raise ProtocolError("CAN_SUBSCRIBE: truncated")
        return cls([CanSubscription(*struct.unpack_from("<H8sH", payload, 1 + 12 * i)) for i in range(n)])


SNAP_ARM = 0
SNAP_STATUS = 1
SNAP_READ = 2
SNAP_CLEAR = 3  # back to the rolling black box
SNAP_STATES = {0: "idle", 1: "armed", 2: "frozen", 3: "rolling", 4: "freezing"}
SNAP_RING = 256


@dataclass
class CanSnapshotReq(Msg):
    op: int = SNAP_STATUS
    trigger_id: int = 0xFFFF  # op 0
    pre: int = 0  # op 0
    index: int = 0  # op 2
    max: int = 8  # op 2

    def encode(self) -> bytes:
        if self.op == SNAP_ARM:
            return struct.pack("<BHB", self.op, self.trigger_id, self.pre)
        if self.op == SNAP_READ:
            return struct.pack("<BHB", self.op, self.index, self.max)
        return bytes([self.op])

    @classmethod
    def decode(cls, payload: bytes) -> CanSnapshotReq:
        if not payload:
            raise ProtocolError("CAN_SNAPSHOT: short")
        op = payload[0]
        if op == SNAP_ARM:
            _, trig, pre = struct.unpack_from("<BHB", payload)
            return cls(op, trigger_id=trig, pre=pre)
        if op == SNAP_READ:
            _, idx, mx = struct.unpack_from("<BHB", payload)
            return cls(op, index=idx, max=mx)
        return cls(op)


@dataclass
class CanSnapshotState(Msg):
    """CAN_SNAPSHOT op 0/1/3 response (10 B; firmware before the black box sent only state and count)."""

    FMT: ClassVar[str] = "BHBHI"
    state: int = 0
    count: int = 0
    reason: int = 0  # black-box trigger, 0 = manual (SNAP_REASONS)
    trigger_index: int = 0  # op 2 index of the first frame at/after the trigger
    trigger_age_ms: int = 0  # time since the trigger

    @classmethod
    def decode(cls, payload: bytes) -> CanSnapshotState:
        if len(payload) < 3:
            raise ProtocolError("CAN_SNAPSHOT status: short")
        if len(payload) < 10:
            return cls(*struct.unpack_from("<BH", payload))
        return cls(*struct.unpack_from("<" + cls.FMT, payload))

    @property
    def state_name(self) -> str:
        return SNAP_STATES.get(self.state, str(self.state))

    @property
    def reason_name(self) -> str:
        return SNAP_REASONS.get(self.reason, str(self.reason))

    @property
    def has_trigger(self) -> bool:
        """trigger_index/trigger_age_ms are meaningful: frozen (2), freezing (4), or a manual capture past
        its trigger (the device reports that as armed with a nonzero age)."""
        return self.state in (2, 4) or (self.state == 1 and self.trigger_age_ms > 0)

    def describe(self) -> str:
        s = f"{self.state_name}, {self.count} frames"
        if self.has_trigger:
            s += f", trigger: {self.reason_name} at frame {self.trigger_index}, {_ms(self.trigger_age_ms)} ago"
        return s

    def to_dict(self) -> dict[str, Any]:
        d = super().to_dict()
        d["state"] = self.state_name
        d["reason"] = self.reason_name
        return d


@dataclass
class SnapshotRecord:
    t_ms: int
    id: int
    dlc: int
    data: bytes


@dataclass
class CanSnapshotRead(Msg):
    index: int = 0
    records: list[SnapshotRecord] = field(default_factory=list)

    def encode(self) -> bytes:
        out = struct.pack("<HB", self.index, len(self.records))
        for r in self.records:
            out += struct.pack("<IHB8s", r.t_ms, r.id, r.dlc, bytes(r.data).ljust(8, b"\x00"))
        return out

    @classmethod
    def decode(cls, payload: bytes) -> CanSnapshotRead:
        if len(payload) < 3:
            raise ProtocolError("CAN_SNAPSHOT read: short")
        idx, n = struct.unpack_from("<HB", payload)
        if len(payload) < 3 + 15 * n:
            raise ProtocolError("CAN_SNAPSHOT read: truncated")
        recs = [SnapshotRecord(*struct.unpack_from("<IHB8s", payload, 3 + 15 * i)) for i in range(n)]
        return cls(idx, recs)


@dataclass
class SlotInfo(Msg):
    FMT: ClassVar[str] = "BBBBIIII"
    valid: int = 0
    confirmed: int = 0
    tries_left: int = 0
    bad: int = 0
    seq: int = 0
    version: int = 0
    git: int = 0
    size: int = 0

    SIZE: ClassVar[int] = 20


SLOT_A = 0
SLOT_B = 1
SLOT_BOOTLOADER = 0xFF
SLOT_NAMES = {0: "A", 1: "B", 0xFF: "bootloader"}


@dataclass
class FwInfo(Msg):
    running_slot: int = 0
    boot_ver: int = 0
    slot_a: SlotInfo = field(default_factory=SlotInfo)
    slot_b: SlotInfo = field(default_factory=SlotInfo)
    reset_reason: int = 0
    boot_count: int = 0

    def encode(self) -> bytes:
        return (
            struct.pack("<BI", self.running_slot, self.boot_ver)
            + self.slot_a.encode()
            + self.slot_b.encode()
            + struct.pack("<BI", self.reset_reason, self.boot_count)
        )

    @classmethod
    def decode(cls, payload: bytes) -> FwInfo:
        if len(payload) < 50:
            raise ProtocolError("FW_INFO: short")
        rs, bv = struct.unpack_from("<BI", payload)
        a = SlotInfo.decode(payload[5:25])
        b = SlotInfo.decode(payload[25:45])
        rr, bc = struct.unpack_from("<BI", payload, 45)
        return cls(rs, bv, a, b, rr, bc)

    def slot(self, idx: int) -> SlotInfo:
        return self.slot_a if idx == SLOT_A else self.slot_b

    @property
    def in_bootloader(self) -> bool:
        return self.running_slot == SLOT_BOOTLOADER

    def to_dict(self) -> dict[str, Any]:
        return {
            "running_slot": SLOT_NAMES.get(self.running_slot, self.running_slot),
            "boot_ver": version_str(self.boot_ver),
            "slot_a": _slot_dict(self.slot_a),
            "slot_b": _slot_dict(self.slot_b),
            "reset_reason": RESET_REASONS.get(self.reset_reason, self.reset_reason),
            "boot_count": self.boot_count,
        }


def _slot_dict(s: SlotInfo) -> dict[str, Any]:
    d = s.to_dict()
    d["version"] = version_str(s.version)
    d["git"] = f"{s.git:08x}"
    return d


@dataclass
class SubscribeStatusReq(Msg):
    FMT: ClassVar[str] = "B"
    on: int = 1


@dataclass
class DfuInfo(Msg):
    FMT: ClassVar[str] = "BIIH"
    target_slot: int = 0
    slot_base: int = 0
    max_image: int = MAX_IMAGE
    page_size: int = PAGE_SIZE


@dataclass
class PageCrcsReq(Msg):
    FMT: ClassVar[str] = "HB"
    first: int = 0
    count: int = 1


@dataclass
class PageCrcsResp(Msg):
    first: int = 0
    crcs: list[int] = field(default_factory=list)

    def encode(self) -> bytes:
        return struct.pack("<HB", self.first, len(self.crcs)) + b"".join(struct.pack("<I", c) for c in self.crcs)

    @classmethod
    def decode(cls, payload: bytes) -> PageCrcsResp:
        if len(payload) < 3:
            raise ProtocolError("PAGE_CRCS: short")
        first, n = struct.unpack_from("<HB", payload)
        if len(payload) < 3 + 4 * n:
            raise ProtocolError("PAGE_CRCS: truncated")
        return cls(first, list(struct.unpack_from(f"<{n}I", payload, 3)))


@dataclass
class DataReq(Msg):
    page: int = 0
    frag: int = 0
    data: bytes = b"\xff" * FRAG_SIZE

    def encode(self) -> bytes:
        if len(self.data) != FRAG_SIZE:
            raise ProtocolError("DATA: fragment must be 128 bytes")
        return struct.pack("<HB", self.page, self.frag) + bytes(self.data)

    @classmethod
    def decode(cls, payload: bytes) -> DataReq:
        if len(payload) != 3 + FRAG_SIZE:
            raise ProtocolError("DATA: bad length")
        page, frag = struct.unpack_from("<HB", payload)
        return cls(page, frag, bytes(payload[3:]))


@dataclass
class PageEndReq(Msg):
    FMT: ClassVar[str] = "HI"
    page: int = 0
    crc32: int = 0


@dataclass
class PageEndResp(Msg):
    FMT: ClassVar[str] = "HBB"
    page: int = 0
    status: int = 0
    missing: int = 0


@dataclass
class FinishReq(Msg):
    size: int = 0
    tag: bytes = b"\x00" * 32

    def encode(self) -> bytes:
        if len(self.tag) != 32:
            raise ProtocolError("FINISH: tag must be 32 bytes")
        return struct.pack("<I", self.size) + bytes(self.tag)

    @classmethod
    def decode(cls, payload: bytes) -> FinishReq:
        if len(payload) < 36:
            raise ProtocolError("FINISH: short")
        return cls(struct.unpack_from("<I", payload)[0], bytes(payload[4:36]))


@dataclass
class FinishResp(Msg):
    FMT: ClassVar[str] = "B"
    status: int = 0


# --------------------------------------------------------------------------- struct status


@dataclass
class Status(Msg):
    FMT: ClassVar[str] = "IBBBBBBBBBBHbBHHHHIIIIHHBBHIIB5s"
    uptime_s: int = 0
    mode: int = 0
    flags: int = 0
    doors: int = 0xAA
    state_l: int = 0
    state_r: int = 0
    fault_l: int = 0
    fault_r: int = 0
    end_l: int = 0
    end_r: int = 0
    adc_restarts: int = 0  # byte 13: ADC/timer/DMA chain restarts since boot (sat 255)
    supply_dv: int = 0
    temp_c: int = 0
    reserved17: int = 0
    current_l: int = 0
    current_r: int = 0
    peak_l: int = 0
    peak_r: int = 0
    runs_l: int = 0
    runs_r: int = 0
    timeouts_l: int = 0
    timeouts_r: int = 0
    can_fps: int = 0
    can_last_age_ms: int = 0
    can_rec: int = 0
    can_lec: int = 0
    speed_kph_x100: int = 0
    fw_version: int = 0
    log_head: int = 0
    bitrate_idx: int = 0
    reserved59: bytes = b"\x00" * 5

    SIZE: ClassVar[int] = 64

    # flags
    @property
    def can_alive(self) -> bool:
        return bool(self.flags & 0x01)

    @property
    def inhibit(self) -> bool:
        return bool(self.flags & 0x02)

    @property
    def pb14(self) -> bool:
        return bool(self.flags & 0x04)

    @property
    def safe_mode(self) -> bool:
        return bool(self.flags & 0x08)

    @property
    def image_unconfirmed(self) -> bool:
        return bool(self.flags & 0x10)

    @property
    def speed_valid(self) -> bool:
        return bool(self.flags & 0x20)

    @property
    def session_auth(self) -> bool:
        return bool(self.flags & 0x40)

    @property
    def no_12v(self) -> bool:
        """Supply < 5.0 V: board fed from the 3.3 V debug header (bench); the app does not sleep."""
        return bool(self.flags & 0x80)

    def door(self, idx: int) -> DoorState:
        """idx 0 FL, 1 FR, 2 RL, 3 RR."""
        return DoorState((self.doors >> (6 - 2 * idx)) & 0x03)

    def door_open(self, idx: int) -> bool | None:
        d = self.door(idx)
        if d == DoorState.OPEN:
            return True
        if d == DoorState.CLOSED:
            return False
        return None

    @staticmethod
    def pack_doors(fl: int, fr: int, rl: int, rr: int) -> int:
        return (fl & 3) << 6 | (fr & 3) << 4 | (rl & 3) << 2 | (rr & 3)

    @property
    def supply_v(self) -> float:
        return self.supply_dv / 10.0

    @property
    def speed_kph(self) -> float | None:
        return self.speed_kph_x100 / 100.0 if self.speed_valid else None

    def to_dict(self) -> dict[str, Any]:
        d = super().to_dict()
        d.pop("reserved17")
        d.pop("reserved59")
        d["mode"] = _enum_name(Mode, self.mode)
        d["state_l"] = _enum_name(MotorState, self.state_l)
        d["state_r"] = _enum_name(MotorState, self.state_r)
        d["fault_l"] = _enum_name(Fault, self.fault_l)
        d["fault_r"] = _enum_name(Fault, self.fault_r)
        d["end_l"] = _enum_name(EndReason, self.end_l)
        d["end_r"] = _enum_name(EndReason, self.end_r)
        d["doors"] = {n: _enum_name(DoorState, self.door(i)) for i, n in enumerate(DOOR_NAMES)}
        d["flags"] = {
            "can_alive": self.can_alive,
            "inhibit": self.inhibit,
            "pb14": self.pb14,
            "safe_mode": self.safe_mode,
            "image_unconfirmed": self.image_unconfirmed,
            "speed_valid": self.speed_valid,
            "session_auth": self.session_auth,
            "no_12v": self.no_12v,
        }
        d["supply_v"] = self.supply_v
        d["fw_version"] = version_str(self.fw_version)
        return d


assert struct.calcsize("<" + Status.FMT) == Status.SIZE


# --------------------------------------------------------------------------- CAN record notification


@dataclass
class CanRecord:
    dt_ms: int
    id: int
    data: bytes

    @property
    def dlc(self) -> int:
        return len(self.data)


@dataclass
class CanRecords(Msg):
    drops: int = 0
    records: list[CanRecord] = field(default_factory=list)

    def encode(self) -> bytes:
        out = struct.pack("<H", self.drops)
        for r in self.records:
            if len(r.data) > 8:
                raise ProtocolError("CAN record: dlc > 8")
            out += struct.pack("<HHB", r.dt_ms, r.id, len(r.data)) + bytes(r.data)
        if len(out) > MAX_PAYLOAD:
            raise ProtocolError("CAN_RECORDS: too long")
        return out

    @classmethod
    def decode(cls, payload: bytes) -> CanRecords:
        if len(payload) < 2:
            raise ProtocolError("CAN_RECORDS: short")
        drops = struct.unpack_from("<H", payload)[0]
        recs = []
        i = 2
        while i < len(payload):
            if i + 5 > len(payload):
                raise ProtocolError("CAN_RECORDS: truncated header")
            dt, cid, dlc = struct.unpack_from("<HHB", payload, i)
            i += 5
            if dlc > 8 or i + dlc > len(payload):
                raise ProtocolError("CAN_RECORDS: bad dlc")
            recs.append(CanRecord(dt, cid, bytes(payload[i : i + dlc])))
            i += dlc
        return cls(drops, recs)


# WAKE_TIMELINE trigger / TIMELINE record
TL_TRIGGERS = {1: "first new frame", 2: "PA0 edge wake", 3: "CAN RX edge wake"}


# WAKE_TIMELINE section 1 door-frame flags (fw 1.0.6)
DF_MATCH, DF_CSUM_OK, DF_CTR_OK, DF_ACCEPTED, DF_GAP_RESET = 1, 2, 4, 8, 16
TL_SECTIONS = {0: "ids", 1: "door frames", 2: "changes"}


def df_flags_str(f: int) -> str:
    """Decoder verdict of one door frame: the first failed check, else 'accepted' (+ 'gap reset')."""
    if not f & DF_CSUM_OK:
        s = "BAD CHECKSUM"
    elif not f & DF_CTR_OK:
        s = "COUNTER REPEAT"
    elif f & DF_ACCEPTED:
        s = "accepted"
    else:
        s = f"flags {f:02x}"
    return s + (", gap reset" if f & DF_GAP_RESET else "")


@dataclass
class WakeTimelineReq(Msg):
    FMT: ClassVar[str] = "BB"
    index: int = 0  # 0 latest, 1 previous
    first: int = 0  # first entry to return
    section: int = 0  # 0 IDs, 1 door frames, 2 watched-ID changes (fw 1.0.6; 0 is sent as the 1.0.5 2-byte form)

    def encode(self) -> bytes:
        if self.section:
            return struct.pack("<BBB", self.index, self.first, self.section)
        return struct.pack("<BB", self.index, self.first)

    @classmethod
    def decode(cls, payload: bytes) -> WakeTimelineReq:
        if len(payload) not in (2, 3):
            raise ProtocolError("WAKE_TIMELINE request: bad length")
        return cls(*payload)


@dataclass
class TimelineEntry:
    id: int
    dt_ms: int  # ms from the timeline start (0xFFFF = later)
    dlc: int
    data: bytes


@dataclass
class DoorFrameEntry:
    """WAKE_TIMELINE section 1: one door frame as received, with the decoder's verdict (fw 1.0.6)."""
    dt_ms: int
    flags: int  # DF_* bits
    vals: int  # this frame's field decode, rules 0..3, 2 bits each (FL<<6): 0 invalid, 1 open, 2 closed
    dlc: int
    data: bytes

    @classmethod
    def from_entry(cls, e: TimelineEntry) -> DoorFrameEntry:
        # same 13-byte slot: dt:u16, flags:u8, vals:u8, dlc, data8 vs id:u16, dt:u16, dlc, data8
        return cls(e.id, e.dt_ms & 0xFF, e.dt_ms >> 8, e.dlc, e.data)

    def to_entry(self) -> TimelineEntry:
        return TimelineEntry(self.dt_ms, self.flags | self.vals << 8, self.dlc, self.data)


@dataclass
class WakeTimeline(Msg):
    """WAKE_TIMELINE response (fw 1.0.5): one page (≤ 9 entries) of a recorded bus wake-up."""

    index: int = 0
    valid: int = 0
    trigger: int = 0
    n: int = 0
    age_s: int = 0
    door_frame_ms: int = 0xFFFF  # first door frame a rule accepted
    door_valid_ms: int = 0xFFFF  # first valid (debounced) door reading
    door_raw: int = 0
    door_vals: int = 0  # rules 0..3, 2 bits each (FL<<6 | FR<<4 | RL<<2 | RR)
    first: int = 0
    entries: list[TimelineEntry] = field(default_factory=list)
    # filled by the client for `raw` reads (sections 1 and 2, latest timeline only; fw 1.0.6)
    door_frames: list[DoorFrameEntry] = field(default_factory=list)
    changes: list[TimelineEntry] = field(default_factory=list)

    def encode(self) -> bytes:
        out = struct.pack("<BBBBIHHBBBB", self.index, self.valid, self.trigger, self.n, self.age_s,
                          self.door_frame_ms, self.door_valid_ms, self.door_raw, self.door_vals, self.first,
                          len(self.entries))
        for e in self.entries:
            out += struct.pack("<HHB8s", e.id, e.dt_ms, e.dlc, bytes(e.data).ljust(8, b"\x00"))
        return out

    @classmethod
    def decode(cls, payload: bytes) -> WakeTimeline:
        if len(payload) < 16:
            raise ProtocolError("WAKE_TIMELINE: short")
        f = struct.unpack_from("<BBBBIHHBBBB", payload)
        k = f[10]
        if len(payload) < 16 + 13 * k:
            raise ProtocolError("WAKE_TIMELINE: truncated")
        ents = []
        for i in range(k):
            eid, dt, dlc, data = struct.unpack_from("<HHB8s", payload, 16 + 13 * i)
            ents.append(TimelineEntry(eid, dt, dlc, data[: min(dlc, 8)]))
        return cls(*f[:10], entries=ents)

    @property
    def trigger_name(self) -> str:
        return TL_TRIGGERS.get(self.trigger, str(self.trigger))


# --------------------------------------------------------------------------- codec tables

REQUESTS: dict[int, type[Msg]] = {
    MsgType.HELLO: HelloReq,
    MsgType.AUTH: Empty,
    MsgType.STATUS: Empty,
    MsgType.MOVE: MoveReq,
    MsgType.STOP: StopReq,
    MsgType.SET_MODE: SetModeReq,
    MsgType.CFG_GET: CfgGetReq,
    MsgType.CFG_SET: CfgSetReq,
    MsgType.CFG_COMMIT: CfgCommitReq,
    MsgType.LOG_READ: LogReadReq,
    MsgType.BUS_HEALTH: Empty,
    MsgType.CAN_CENSUS: CanCensusReq,
    MsgType.CAN_SUBSCRIBE: CanSubscribeReq,
    MsgType.CAN_SNAPSHOT: CanSnapshotReq,
    MsgType.FW_INFO: Empty,
    MsgType.CONFIRM: Empty,
    MsgType.ENTER_DFU: Empty,
    MsgType.REBOOT: Empty,
    MsgType.SUBSCRIBE_STATUS: SubscribeStatusReq,
    MsgType.WAKE_TIMELINE: WakeTimelineReq,
    MsgType.DFU_INFO: Empty,
    MsgType.PAGE_CRCS: PageCrcsReq,
    MsgType.DATA: DataReq,
    MsgType.PAGE_END: PageEndReq,
    MsgType.FINISH: FinishReq,
    MsgType.BOOT: Empty,
}

RESPONSES: dict[int, type[Msg]] = {
    MsgType.HELLO: HelloResp,
    MsgType.AUTH: Ok,
    MsgType.STATUS: Status,
    MsgType.MOVE: Ok,
    MsgType.STOP: Ok,
    MsgType.SET_MODE: Ok,
    MsgType.CFG_GET: CfgGetResp,
    MsgType.CFG_SET: Ok,
    MsgType.CFG_COMMIT: CfgCommitResp,
    MsgType.LOG_READ: LogReadResp,
    MsgType.BUS_HEALTH: BusHealth,
    MsgType.CAN_CENSUS: CanCensusResp,
    MsgType.CAN_SUBSCRIBE: Ok,
    # CAN_SNAPSHOT depends on the request op: see decode_response
    MsgType.FW_INFO: FwInfo,
    MsgType.CONFIRM: Ok,
    MsgType.ENTER_DFU: Ok,
    MsgType.REBOOT: Ok,
    MsgType.SUBSCRIBE_STATUS: Ok,
    MsgType.WAKE_TIMELINE: WakeTimeline,
    MsgType.DFU_INFO: DfuInfo,
    MsgType.PAGE_CRCS: PageCrcsResp,
    MsgType.PAGE_END: PageEndResp,
    MsgType.FINISH: FinishResp,
    MsgType.BOOT: Ok,
}

NOTIFICATIONS: dict[int, type[Msg]] = {
    MsgType.EVT_EVENT: LogRecord,
    MsgType.EVT_STATUS: Status,
    MsgType.EVT_CAN_RECORDS: CanRecords,
}


def decode_request(t: int, payload: bytes) -> Msg:
    cls = REQUESTS.get(t)
    if cls is None:
        raise ProtocolError(f"unknown request type 0x{t:02x}")
    return cls.decode(payload)


def decode_response(req_type: int, payload: bytes, req: Msg | None = None) -> Msg:
    """Decode the payload of a response to `req_type` (response type = req_type | 0x80)."""
    if req_type == MsgType.CAN_SNAPSHOT:
        op = req.op if isinstance(req, CanSnapshotReq) else None
        if op == SNAP_READ:
            return CanSnapshotRead.decode(payload)
        return CanSnapshotState.decode(payload)
    cls = RESPONSES.get(req_type)
    if cls is None:
        raise ProtocolError(f"no response codec for 0x{req_type:02x}")
    return cls.decode(payload)


def decode_notification(t: int, payload: bytes) -> Msg:
    cls = NOTIFICATIONS.get(t)
    if cls is None:
        raise ProtocolError(f"unknown notification 0x{t:02x}")
    return cls.decode(payload)


# --------------------------------------------------------------------------- config blob

CFG_SIZE = 256
CFG_MAGIC = 0x4643
CFG_VERSION = 1
CFG_CRC_OFFSET = 252
CFG_MAX_RULES = 12

CSUM_NONE = 0
CSUM_RIVIAN_CRC8 = 1
RULE_SIDES = {0: "L", 1: "R", 2: "none"}


@dataclass
class DoorRule:
    id: int = 0
    byte: int = 0
    mask: int = 0
    v_open: int = 0
    v_closed: int = 0
    side: int = 0
    csum: int = 0
    ctr_byte: int = 0
    ctr_mask: int = 0
    debounce: int = 0
    enabled: int = 0
    timeout_ms: int = 0
    reserved: int = 0

    FMT: ClassVar[str] = "<HBBBBBBBBBBHH"


@dataclass
class SpeedRule:
    id: int = 0x208
    byte: int = 6
    len: int = 2
    big_endian: int = 1
    enabled: int = 0
    scale_x100: int = 100
    deploy_max_kph_x100: int = 500
    retract_above_kph_x100: int = 1500
    reserved: bytes = b"\x00" * 4

    FMT: ClassVar[str] = "<HBBBBHHH4s"


assert struct.calcsize(DoorRule.FMT) == 16
assert struct.calcsize(SpeedRule.FMT) == 16

# (field, struct code, default, (min, max) or None) for the scalar header, in layout order 6..31
# (name, struct code, default, CFG_COMMIT range or None). The ranges are the device's complete CFG_COMMIT
# list (PROTOCOL_V2.md section 7, fw/app/core/config.c cfg_check); silent_open_retract_s also allows 0 (never).
_CFG_SCALARS: list[tuple[str, str, int, tuple[int, int] | None]] = [
    ("mode", "B", Mode.AUTO, (0, 3)),
    ("bitrate_idx", "B", 0, (0, 2)),
    ("dwell_ms", "H", 1000, (0, 10000)),
    ("max_run_ms", "H", 2600, (500, 3500)),
    ("oc_counts", "H", 2300, (0, 2300)),
    ("oc_hold_ms", "H", 80, (5, 80)),
    ("oc_blank_ms", "H", 800, (0, 800)),
    ("dead_ms", "H", 200, (200, 2000)),
    ("weld_counts", "H", 600, (100, 4095)),
    ("min_supply_dv", "H", 105, (90, 150)),
    ("silent_ms", "H", 2000, (500, 10000)),
    ("silent_open_retract_s", "H", 1800, (300, 7200)),
    ("max_deploys_per_min", "B", 20, (1, 24)),
    ("n_rules", "B", 4, (0, CFG_MAX_RULES)),
    ("retract_delay_ms", "H", 0, (0, 10000)),
]
SILENT_OPEN_RETRACT_NEVER = 0  # silent_open_retract_s = 0: never retract a board left open by the CAN-silent rule
# Advisory limits from ARCHITECTURE.md section 5 the device does not enforce: reported by Config.warnings().
_CFG_ADVISORY: dict[str, tuple[int, int]] = {
    "oc_counts": (1, 2300),
}
CFG_OPTIONS_OFFSET = 240  # u8 options
OPT_SLEEP_DISABLED = 0x01  # bit0: never sleep
OPT_BENCH_SLEEP = 0x02  # bit1: sleep allowed without 12 V (bench test only)
OPT_MASK = OPT_SLEEP_DISABLED | OPT_BENCH_SLEEP
_CFG_HDR_FMT = "<HHH" + "".join(c for _, c, _, _ in _CFG_SCALARS)
assert struct.calcsize(_CFG_HDR_FMT) == 32


def _default_rules() -> list[DoorRule]:
    rules = []
    for mask, vo, vc, side in ((0xC0, 0x40, 0x80, 0), (0x30, 0x10, 0x20, 1), (0x0C, 0x04, 0x08, 0), (0x03, 0x01, 0x02, 1)):
        rules.append(
            DoorRule(
                id=0x245,
                byte=2,
                mask=mask,
                v_open=vo,
                v_closed=vc,
                side=side,
                csum=CSUM_RIVIAN_CRC8,
                ctr_byte=1,
                ctr_mask=0x0F,
                debounce=2,
                enabled=1,
                timeout_ms=500,
            )
        )
    rules += [DoorRule() for _ in range(CFG_MAX_RULES - 4)]
    return rules


class ConfigError(ProtocolError):
    pass


@dataclass
class Config:
    mode: int = Mode.AUTO
    bitrate_idx: int = 0
    dwell_ms: int = 1000
    max_run_ms: int = 2600
    oc_counts: int = 2300
    oc_hold_ms: int = 80
    oc_blank_ms: int = 800
    dead_ms: int = 200
    weld_counts: int = 600
    min_supply_dv: int = 105
    silent_ms: int = 2000
    silent_open_retract_s: int = 1800
    max_deploys_per_min: int = 20
    n_rules: int = 4
    retract_delay_ms: int = 0
    rules: list[DoorRule] = field(default_factory=_default_rules)
    speed: SpeedRule = field(default_factory=SpeedRule)
    reserved240: bytes = b"\x00" * 12  # byte 0 = options, 1..11 reserved
    magic: int = CFG_MAGIC
    version: int = CFG_VERSION
    size: int = CFG_SIZE

    @classmethod
    def defaults(cls) -> Config:
        return cls()

    # -- binary
    def to_bytes(self) -> bytes:
        rules = list(self.rules) + [DoorRule() for _ in range(CFG_MAX_RULES - len(self.rules))]
        if len(rules) != CFG_MAX_RULES:
            raise ConfigError("at most 12 rules")
        out = struct.pack(_CFG_HDR_FMT, self.magic, self.version, self.size, *[getattr(self, n) for n, _, _, _ in _CFG_SCALARS])
        for r in rules:
            out += struct.pack(DoorRule.FMT, *[getattr(r, f.name) for f in fields(r)])
        s = self.speed
        out += struct.pack(SpeedRule.FMT, *[getattr(s, f.name) for f in fields(s)])
        out += bytes(self.reserved240).ljust(12, b"\x00")[:12]
        assert len(out) == CFG_CRC_OFFSET
        return out + struct.pack("<I", crc32(out))

    @classmethod
    def from_bytes(cls, blob: bytes, *, check_crc: bool = True) -> Config:
        if len(blob) < CFG_SIZE:
            raise ConfigError(f"config blob is {len(blob)} bytes, need 256")
        blob = bytes(blob[:CFG_SIZE])
        if check_crc and struct.unpack_from("<I", blob, CFG_CRC_OFFSET)[0] != crc32(blob[:CFG_CRC_OFFSET]):
            raise ConfigError("config CRC mismatch")
        hdr = struct.unpack_from(_CFG_HDR_FMT, blob)
        magic, version, size = hdr[:3]
        if magic != CFG_MAGIC or version != CFG_VERSION or size != CFG_SIZE:
            raise ConfigError(f"bad magic/version/size {magic:#x}/{version}/{size}")
        kw = {n: v for (n, _, _, _), v in zip(_CFG_SCALARS, hdr[3:])}
        rules = [DoorRule(*struct.unpack_from(DoorRule.FMT, blob, 32 + 16 * i)) for i in range(CFG_MAX_RULES)]
        speed = SpeedRule(*struct.unpack_from(SpeedRule.FMT, blob, 224))
        return cls(**kw, rules=rules, speed=speed, reserved240=blob[240:252], magic=magic, version=version, size=size)

    # -- validation (client-side mirror of the device's range check; the device is authoritative)
    def validate(self) -> list[str]:
        """The CFG_COMMIT range checks (section 7). An empty list means the device should accept it."""
        errs = []
        for name, _, _, rng in _CFG_SCALARS:
            v = getattr(self, name)
            if name == "silent_open_retract_s" and v == SILENT_OPEN_RETRACT_NEVER:
                continue
            if rng and not rng[0] <= v <= rng[1]:
                extra = " or 0 (never)" if name == "silent_open_retract_s" else ""
                errs.append(f"{name}={v} out of range {rng[0]}..{rng[1]}{extra}")
        if len(self.rules) > CFG_MAX_RULES:
            errs.append("more than 12 rules")
        for i, r in enumerate(self.rules[: self.n_rules]):
            p = f"rules[{i}]"
            if r.id > 0x7FF:
                errs.append(f"{p}.id={r.id:#x} is not an 11-bit id")
            if r.byte > 7:
                errs.append(f"{p}.byte={r.byte} > 7")
            if r.side > 2:
                errs.append(f"{p}.side={r.side} (0 L, 1 R, 2 none)")
            if r.csum > 1:
                errs.append(f"{p}.csum={r.csum} (0 none, 1 rivian crc8)")
            if r.ctr_byte > 7:
                errs.append(f"{p}.ctr_byte={r.ctr_byte} > 7")
            if r.debounce > 50:
                errs.append(f"{p}.debounce={r.debounce} > 50")
            if r.enabled > 1:
                errs.append(f"{p}.enabled={r.enabled} (0|1)")
            if not 50 <= r.timeout_ms <= 10000:
                errs.append(f"{p}.timeout_ms={r.timeout_ms} out of range 50..10000")
        sp = self.speed
        if sp.id > 0x7FF:
            errs.append(f"speed.id={sp.id:#x} is not an 11-bit id")
        if sp.len not in (1, 2):
            errs.append(f"speed.len={sp.len} (1|2)")
        if sp.byte + sp.len > 8:
            errs.append(f"speed.byte+len={sp.byte + sp.len} > 8")
        if sp.big_endian > 1 or sp.enabled > 1:
            errs.append("speed.big_endian/enabled must be 0|1")
        if self.options & ~OPT_MASK:
            errs.append(f"options=0x{self.options:02x}: only bit0 (sleep disabled) and bit1 (bench sleep) are defined")
        return errs

    def warnings(self) -> list[str]:
        """Plausibility checks the device does not enforce (ARCHITECTURE.md section 5, CAN basics)."""
        out = []
        for name, (lo, hi) in _CFG_ADVISORY.items():
            v = getattr(self, name)
            if not lo <= v <= hi:
                out.append(f"{name}={v} outside the recommended {lo}..{hi}")
        for i, r in enumerate(self.rules[: self.n_rules]):
            p = f"rules[{i}]"
            if r.enabled and r.mask == 0:
                out.append(f"{p}: enabled with mask 0")
            if (r.v_open & ~r.mask) or (r.v_closed & ~r.mask):
                out.append(f"{p}: open/closed values outside mask")
        if self.options & OPT_BENCH_SLEEP:
            out.append("options bit1 (sleep without 12 V) is for bench tests only")
        return out

    @property
    def options(self) -> int:
        return self.reserved240[0]

    @options.setter
    def options(self, v: int) -> None:
        self.reserved240 = bytes([v & 0xFF]) + bytes(self.reserved240[1:12]).ljust(11, b"\x00")

    def check(self) -> None:
        errs = self.validate()
        if errs:
            raise ConfigError("; ".join(errs))

    # -- dict / path access
    def to_dict(self) -> dict[str, Any]:
        d: dict[str, Any] = {n: getattr(self, n) for n, _, _, _ in _CFG_SCALARS}
        d["mode"] = _enum_name(Mode, self.mode).lower()
        d["options"] = self.options
        d["rules"] = [{k: v for k, v in asdict(r).items() if k != "reserved"} for r in self.rules[: self.n_rules]]
        sp = asdict(self.speed)
        sp.pop("reserved")
        d["speed"] = sp
        return d

    @classmethod
    def from_dict(cls, d: dict[str, Any], base: Config | None = None) -> Config:
        cfg = replace(base) if base else cls()
        cfg.rules = [replace(r) for r in cfg.rules]
        cfg.speed = replace(cfg.speed)
        for k, v in d.items():
            if k == "rules":
                rules = [DoorRule(**{kk: _int(vv) for kk, vv in r.items()}) for r in v]
                cfg.rules = rules + [DoorRule() for _ in range(CFG_MAX_RULES - len(rules))]
                cfg.n_rules = len(rules)
            elif k == "speed":
                for kk, vv in v.items():
                    cfg.set(f"speed.{kk}", vv)
            else:
                cfg.set(k, v)
        return cfg

    def set(self, path: str, value: Any) -> None:
        """Set by path: `dwell_ms`, `mode` (name or number), `speed.enabled`, `rules[1].debounce` / `rules.1.debounce`."""
        p = path.replace("[", ".").replace("]", "").strip(".")
        parts = p.split(".")
        if parts[0] == "mode" and len(parts) == 1:
            self.mode = parse_mode(value)
            return
        if parts[0] == "speed" and len(parts) == 2:
            if parts[1] not in {f.name for f in fields(SpeedRule)} or parts[1] == "reserved":
                raise ConfigError(f"unknown key {path}")
            setattr(self.speed, parts[1], _int(value))
            return
        if parts[0] == "rules" and len(parts) == 3:
            i = int(parts[1])
            if not 0 <= i < CFG_MAX_RULES:
                raise ConfigError(f"rule index {i} out of range")
            if parts[2] not in {f.name for f in fields(DoorRule)} or parts[2] == "reserved":
                raise ConfigError(f"unknown key {path}")
            while len(self.rules) < CFG_MAX_RULES:
                self.rules.append(DoorRule())
            setattr(self.rules[i], parts[2], _int(value))
            if i >= self.n_rules:
                self.n_rules = i + 1
            return
        if parts == ["options"]:
            self.options = _int(value)
            return
        if len(parts) == 1 and parts[0] in {n for n, _, _, _ in _CFG_SCALARS}:
            setattr(self, parts[0], _int(value))
            return
        raise ConfigError(f"unknown key {path}")


def _int(v: Any) -> int:
    if isinstance(v, bool):
        return int(v)
    if isinstance(v, int):
        return v
    s = str(v).strip().lower()
    if s in ("true", "on", "yes"):
        return 1
    if s in ("false", "off", "no"):
        return 0
    return int(s, 0)


def parse_mode(v: Any) -> int:
    if isinstance(v, str) and not v.strip().lstrip("-").isdigit():
        try:
            return Mode[v.strip().upper()]
        except KeyError:
            raise ConfigError(f"unknown mode {v!r} (auto, manual, observe, disabled)") from None
    m = _int(v)
    if not 0 <= m <= 3:
        raise ConfigError(f"mode {m} out of range")
    return m


def config_chunks(blob: bytes, size: int = 128) -> list[tuple[int, bytes]]:
    """Split a 256-byte blob into CFG_SET (offset, bytes) chunks."""
    return [(off, blob[off : off + size]) for off in range(0, len(blob), size)]


# --------------------------------------------------------------------------- versions


def version_str(v: int) -> str:
    return f"{(v >> 16) & 0xFF}.{(v >> 8) & 0xFF}.{v & 0xFF}"


def parse_version(s: str) -> int:
    parts = [int(x) for x in s.strip().lstrip("v").split(".")]
    while len(parts) < 3:
        parts.append(0)
    if len(parts) != 3 or any(not 0 <= p <= 255 for p in parts):
        raise ValueError(f"bad version {s!r}")
    return parts[0] << 16 | parts[1] << 8 | parts[2]


# --------------------------------------------------------------------------- images and bundles


@dataclass
class ImageDescriptor:
    magic: int
    hw_id: int
    slot: int
    version: int
    git: int
    size: int

    FMT: ClassVar[str] = "<IHBBIII12s"

    @property
    def valid(self) -> bool:
        return self.magic == DESCRIPTOR_MAGIC

    def pack(self) -> bytes:
        return struct.pack(self.FMT, self.magic, self.hw_id, self.slot, 0, self.version, self.git, self.size, b"\x00" * 12)


def parse_descriptor(image: bytes) -> ImageDescriptor:
    if len(image) < DESCRIPTOR_OFFSET + 32:
        raise ProtocolError("image too small for a descriptor")
    magic, hw, slot, _r, ver, git, size, _ = struct.unpack_from(ImageDescriptor.FMT, image, DESCRIPTOR_OFFSET)
    return ImageDescriptor(magic, hw, slot, ver, git, size)


def check_image(image: bytes, *, slot: int | None = None) -> ImageDescriptor:
    """Client-side mirror of the FINISH descriptor checks. Returns the descriptor or raises."""
    d = parse_descriptor(image)
    if not d.valid:
        raise ProtocolError("image descriptor magic missing ('WTIM')")
    if d.hw_id != HW_ID:
        raise ProtocolError(f"image hw_id {d.hw_id:#x} != {HW_ID:#x}")
    if d.size != len(image):
        raise ProtocolError(f"descriptor size {d.size} != file size {len(image)}")
    if not IMAGE_MIN_SIZE <= d.size <= MAX_IMAGE:
        raise ProtocolError(f"image size {d.size} out of range")
    if slot is not None and d.slot != slot:
        raise ProtocolError(f"image is built for slot {SLOT_NAMES.get(d.slot, d.slot)}, target is {SLOT_NAMES.get(slot, slot)}")
    return d


def image_tag(key: bytes, image: bytes) -> bytes:
    """FINISH tag = HMAC-SHA256(K, image[0:size])."""
    return hmac_sha256(key, image)


def image_pages(image: bytes) -> list[bytes]:
    """1 KB pages, last page padded with 0xFF."""
    n = (len(image) + PAGE_SIZE - 1) // PAGE_SIZE
    padded = image + b"\xff" * (n * PAGE_SIZE - len(image))
    return [padded[i * PAGE_SIZE : (i + 1) * PAGE_SIZE] for i in range(n)]


def page_frags(page: bytes) -> list[bytes]:
    return [page[i * FRAG_SIZE : (i + 1) * FRAG_SIZE] for i in range(FRAGS_PER_PAGE)]


@dataclass
class Bundle:
    version: str
    git: str
    hw_id: int
    images: dict[int, bytes]  # slot index -> image bytes

    def image_for(self, slot: int) -> bytes:
        if slot not in self.images:
            raise ProtocolError(f"bundle has no image for slot {SLOT_NAMES.get(slot, slot)}")
        return self.images[slot]


def parse_bundle(data: bytes) -> Bundle:
    """Parse and verify a `wt-fw-<version>.zip` release bundle (section 9)."""
    try:
        zf = zipfile.ZipFile(io.BytesIO(data))
    except zipfile.BadZipFile as e:
        raise ProtocolError(f"not a zip bundle: {e}") from None
    with zf:
        try:
            manifest = json.loads(zf.read("manifest.json"))
        except KeyError:
            raise ProtocolError("bundle has no manifest.json") from None
        hw = int(manifest.get("hw_id", -1))
        if hw != HW_ID:
            raise ProtocolError(f"bundle hw_id {hw} != {HW_ID}")
        images: dict[int, bytes] = {}
        for name, idx in (("A", SLOT_A), ("B", SLOT_B)):
            ent = manifest.get("slots", {}).get(name)
            if not ent:
                continue
            try:
                img = zf.read(ent["file"])
            except KeyError:
                raise ProtocolError(f"bundle is missing {ent.get('file')}") from None
            if "size" in ent and int(ent["size"]) != len(img):
                raise ProtocolError(f"slot {name}: size mismatch")
            if "sha256" in ent and hashlib.sha256(img).hexdigest() != str(ent["sha256"]).lower():
                raise ProtocolError(f"slot {name}: sha256 mismatch")
            d = check_image(img, slot=idx)
            if "version" in manifest and d.version != parse_version(manifest["version"]):
                raise ProtocolError(f"slot {name}: descriptor version {version_str(d.version)} != manifest {manifest['version']}")
            images[idx] = img
        if not images:
            raise ProtocolError("bundle contains no slot images")
        return Bundle(str(manifest.get("version", "")), str(manifest.get("git", "")), hw, images)


def make_bundle(images: dict[int, bytes], version: str, git: str = "") -> bytes:
    """Build a release bundle (used by tests and release tooling)."""
    buf = io.BytesIO()
    slots = {}
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as zf:
        for idx, img in images.items():
            name = SLOT_NAMES[idx]
            fname = f"app_slot{name}.bin"
            zf.writestr(fname, img)
            slots[name] = {"file": fname, "size": len(img), "sha256": hashlib.sha256(img).hexdigest()}
        zf.writestr("manifest.json", json.dumps({"version": version, "git": git, "hw_id": HW_ID, "slots": slots}, indent=2))
    return buf.getvalue()


# --------------------------------------------------------------------------- helpers


def _enum_name(enum: type[IntEnum], v: int) -> str:
    try:
        return enum(v).name
    except ValueError:
        return str(v)


def _rule_name(idx: int) -> str:
    """Config rule index: rules 0..3 are FL, FR, RL, RR by default."""
    return DOOR_NAMES[idx] if idx < len(DOOR_NAMES) else f"#{idx}"


def _ms(v: int) -> str:
    return f"{v} ms" if v < 10_000 else f"{v / 1000:.1f} s"


def _side_name(side: int) -> str:
    return {0: "L", 1: "R", SIDE_BOTH: "both"}.get(side, str(side))


def parse_side(s: str) -> int:
    try:
        return SIDES[s.lower()]
    except KeyError:
        raise ValueError(f"side must be left, right or both, not {s!r}") from None


def parse_key(s: str) -> bytes:
    k = bytes.fromhex(s.strip().replace(":", "").replace(" ", ""))
    if len(k) != 16:
        raise ValueError("device key must be 32 hex characters (16 bytes)")
    return k


def qr_payload(serial: str, key: bytes) -> str:
    """Provisioning QR text (tools/provision.py): `wt1:<serial>:<hexkey>`."""
    return f"wt1:{serial}:{key.hex()}"


def parse_qr_payload(text: str) -> tuple[str, bytes]:
    parts = text.strip().split(":")
    if len(parts) != 3 or parts[0] != "wt1":
        raise ValueError("expected wt1:<serial>:<hexkey>")
    return parts[1], parse_key(parts[2])
