import os

import pytest

from wtctl import protocol as p


def pair():
    key = os.urandom(16)
    cn, dn = os.urandom(8), os.urandom(8)
    c, d = p.Session(key, "client"), p.Session(key, "device")
    c.start(cn, dn)
    d.start(cn, dn)
    return c, d


def frames(sess, n, t=0x03):
    out = []
    for i in range(n):
        raw = p.cobs_decode(sess.encode(t, i, bytes([i]))[:-1])
        out.append(p.decode_raw(raw))
    return out


def test_session_key_derivation():
    key = bytes(range(16))
    cn, dn = b"C" * 8, b"D" * 8
    assert p.derive_session_key(key, cn, dn) == p.hmac_sha256(key, b"\x73" + cn + dn)


def test_tag_layout():
    ks = bytes(32)
    tag = p.compute_tag(ks, p.DIR_CLIENT, 1, 0x03, 9, b"xy")
    assert tag == p.hmac_sha256(ks, b"C\x01\x00\x00\x00\x03\x09xy")[:4]


def test_counters_start_at_one_and_verify():
    c, d = pair()
    f = frames(c, 1)[0]
    assert d.accept(f).ctr == 1
    assert c.tx_ctr == 1
    # device -> client direction uses its own counter and 'D'
    g = frames(d, 1)[0]
    assert c.accept(g).ctr == 1


def test_direction_is_bound():
    c, d = pair()
    f = frames(c, 1)[0]
    with pytest.raises(p.AuthError):
        c.accept(f)  # a client frame reflected back to the client


def test_replay_rejected():
    c, d = pair()
    fs = frames(c, 3)
    for f in fs:
        d.accept(f)
    with pytest.raises(p.AuthError):
        d.accept(p.Frame(fs[1].type, fs[1].seq, fs[1].payload, fs[1].tag))
    with pytest.raises(p.AuthError):
        d.accept(p.Frame(fs[2].type, fs[2].seq, fs[2].payload, fs[2].tag))


def test_window_tolerates_loss_up_to_16():
    c, d = pair()
    fs = frames(c, 40)
    d.accept(fs[0])  # ctr 1
    d.accept(fs[16])  # ctr 17 = last_rx + 16: accepted
    assert d.last_rx == 17 and d.lost == 15
    with pytest.raises(p.AuthError):
        d.accept(fs[33])  # ctr 34 = last_rx + 17: outside window
    d.accept(fs[32])  # ctr 33 = last_rx + 16: accepted
    assert d.last_rx == 33


def test_window_exact_edges():
    c, d = pair()
    fs = frames(c, 40)
    with pytest.raises(p.AuthError):
        d.accept(fs[16])  # ctr 17 with last_rx 0: outside (window is 1..16)
    d.accept(fs[15])  # ctr 16: ok
    assert d.last_rx == 16
    with pytest.raises(p.AuthError):
        d.accept(fs[14])  # older: replay/out of order rejected


def test_tampered_payload_rejected():
    c, d = pair()
    f = frames(c, 1)[0]
    with pytest.raises(p.AuthError):
        d.accept(p.Frame(f.type, f.seq, f.payload + b"x", f.tag))
    with pytest.raises(p.AuthError):
        d.accept(p.Frame(f.type, (f.seq + 1) & 0xFF, f.payload, f.tag))


def test_restart_resets_counters():
    c, d = pair()
    for f in frames(c, 5):
        d.accept(f)
    cn, dn = os.urandom(8), os.urandom(8)
    c.start(cn, dn)
    d.start(cn, dn)
    assert d.accept(frames(c, 1)[0]).ctr == 1


def test_wrong_key_fails():
    key2 = os.urandom(16)
    c, _ = pair()
    other = p.Session(key2, "device")
    other.start(os.urandom(8), os.urandom(8))
    with pytest.raises(p.AuthError):
        other.accept(frames(c, 1)[0])


def test_zero_tag_frames_do_not_consume_counter():
    c, _ = pair()
    c.encode(0x01, 0, b"\x00" * 8, zero_tag=True)
    assert c.tx_ctr == 0


def test_device_nonce_varies():
    key = os.urandom(16)
    cn = os.urandom(8)
    a = p.device_nonce(key, cn, 1, b"e1")
    b = p.device_nonce(key, cn, 2, b"e1")
    assert a != b and len(a) == 8
