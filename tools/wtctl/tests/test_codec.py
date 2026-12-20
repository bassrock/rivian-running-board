import os
import random

import pytest

from wtctl import protocol as p


def test_crc16_check_value():
    assert p.crc16_ccitt_false(b"123456789") == 0x29B1


def test_crc32_check_value():
    assert p.crc32(b"123456789") == 0xCBF43926
    import zlib

    data = os.urandom(1500)
    assert p.crc32(data) == zlib.crc32(data)
    assert p.crc32(data[700:], p.crc32(data[:700])) == zlib.crc32(data)


def test_rivian_crc8_check_value():
    # CRC-8/GSM-A (poly 0x1D, init 0, no reflection, no xorout)
    assert p.rivian_crc8(b"123456789") == 0x37


# RFC 4231 HMAC-SHA-256 test vectors
RFC4231 = [
    (b"\x0b" * 20, b"Hi There", "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"),
    (b"Jefe", b"what do ya want for nothing?", "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"),
    (b"\xaa" * 20, b"\xdd" * 50, "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"),
    (bytes(range(1, 26)), b"\xcd" * 50, "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b"),
    (
        b"\xaa" * 131,
        b"Test Using Larger Than Block-Size Key - Hash Key First",
        "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54",
    ),
    (
        b"\xaa" * 131,
        b"This is a test using a larger than block-size key and a larger than block-size data. "
        b"The key needs to be hashed before being used by the HMAC algorithm.",
        "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2",
    ),
]


@pytest.mark.parametrize("key,msg,expect", RFC4231)
def test_hmac_rfc4231(key, msg, expect):
    assert p.hmac_sha256(key, msg).hex() == expect


def test_hmac_rfc4231_truncated():
    # test case 5: truncation to 128 bits
    assert p.hmac_sha256(b"\x0c" * 20, b"Test With Truncation")[:16].hex() == "a3b6167473100ee06e0c796c2955552b"


# Wikipedia COBS examples (without the trailing delimiter)
COBS = [
    (b"", b"\x01"),
    (b"\x00", b"\x01\x01"),
    (b"\x00\x00", b"\x01\x01\x01"),
    (b"\x00\x11\x00", b"\x01\x02\x11\x01"),
    (b"\x11\x22\x00\x33", b"\x03\x11\x22\x02\x33"),
    (b"\x11\x22\x33\x44", b"\x05\x11\x22\x33\x44"),
    (b"\x11\x00\x00\x00", b"\x02\x11\x01\x01\x01"),
    (bytes(range(1, 255)), b"\xff" + bytes(range(1, 255))),
    (bytes(range(0, 255)), b"\x01\xff" + bytes(range(1, 255))),
    (bytes(range(1, 256)), b"\xff" + bytes(range(1, 255)) + b"\x02\xff"),
    (bytes(range(2, 256)) + b"\x00", b"\xff" + bytes(range(2, 256)) + b"\x01\x01"),
    (bytes(range(3, 256)) + b"\x00\x01", b"\xfe" + bytes(range(3, 256)) + b"\x02\x01"),
]


@pytest.mark.parametrize("raw,enc", COBS)
def test_cobs_vectors(raw, enc):
    assert p.cobs_encode(raw) == enc
    assert p.cobs_decode(enc) == raw


def test_cobs_random_roundtrip():
    rnd = random.Random(42)
    for _ in range(500):
        n = rnd.randrange(0, 600)
        data = bytes(rnd.choice([0, 0, rnd.randrange(256)]) for _ in range(n))
        enc = p.cobs_encode(data)
        assert 0 not in enc
        assert len(enc) <= n + 1 + n // 254 + 1
        assert p.cobs_decode(enc) == data


@pytest.mark.parametrize("bad", [b"\x00", b"\x05\x11\x22", b"\x03\x11\x00"])
def test_cobs_decode_errors(bad):
    with pytest.raises(p.FrameError):
        p.cobs_decode(bad)


def test_frame_roundtrip_and_bounds():
    raw = p.encode_raw(0x03, 7, b"", p.ZERO_TAG)
    assert len(raw) == p.RAW_MIN == 8
    f = p.decode_raw(raw)
    assert (f.type, f.seq, f.payload, f.tag) == (3, 7, b"", p.ZERO_TAG)
    raw = p.encode_raw(0x22, 1, b"\x00" * 136, b"\x01\x02\x03\x04")
    assert len(raw) == p.RAW_MAX == 144
    assert len(p.wire(raw)) <= p.WIRE_MAX == 146
    with pytest.raises(p.ProtocolError):
        p.encode_raw(0x22, 1, b"\x00" * 137, p.ZERO_TAG)
    with pytest.raises(p.FrameError):
        p.decode_raw(raw[:7])
    bad = bytearray(raw)
    bad[3] ^= 1
    with pytest.raises(p.FrameError):
        p.decode_raw(bytes(bad))


def test_crc_stored_le():
    raw = p.encode_raw(1, 2, b"abc", p.ZERO_TAG)
    crc = p.crc16_ccitt_false(raw[:-2])
    assert raw[-2:] == bytes([crc & 0xFF, crc >> 8])


def test_deframer_split_garbage_and_empty():
    frames = [p.wire(p.encode_raw(t, t, bytes([t] * t), p.ZERO_TAG)) for t in range(1, 30)]
    stream = b"\x00\x00garbage\x00" + b"".join(frames) + b"\x00\x00"
    d = p.Deframer()
    out = []
    rnd = random.Random(1)
    i = 0
    while i < len(stream):
        n = rnd.randrange(1, 21)
        out += d.feed(stream[i : i + n])
        i += n
    assert [f.type for f in out] == list(range(1, 30))
    assert d.bad == 1  # the garbage
    # module text glued to a frame fails CRC and is dropped; the next frame still decodes
    d2 = p.Deframer()
    got = d2.feed(b"+DISCONNECTED\r\n" + frames[0] + frames[1])
    assert [f.type for f in got] == [2]
    assert d2.bad == 1


def test_module_event_strings_cannot_start_a_frame():
    # The byte after the COBS code of any frame is the type; 'C'/'D' (0x43/0x44) are not request
    # types the device accepts as frame starts, so "+CONNECTED" never collides.
    for s in (b"+CONNECTED\r\n", b"+DISCONNECTED\r\n"):
        assert s[1] in (0x43, 0x44)
        assert s[1] not in set(p.MsgType)


def test_versions():
    assert p.version_str(0x010203) == "1.2.3"
    assert p.parse_version("1.2.3") == 0x010203
    assert p.parse_version("v0.10") == 0x000A00
    with pytest.raises(ValueError):
        p.parse_version("1.2.300")
