"""Human-readable output of `wtctl health` and `wtctl can snapshot`."""

from wtctl import cli
from wtctl import protocol as p


def test_health_text_with_extension():
    rules = [p.RuleHealth(40, 1, 0, 2), p.RuleHealth(0xFFFF, 0, 0xFFFF, 0)]
    h = p.BusHealth(0, 2600, 12, 0, 0, 0, 1, 99, rules, 12, 11, 4, 95000, [3, 255])
    t = cli.health_text(h)
    assert "wakes        12" in t and "sleeps       11" in t
    assert "bus silent   4 episodes, longest 95.0 s" in t
    lines = t.splitlines()
    fl = next(line for line in lines if line.strip().startswith("FL"))
    fr = next(line for line in lines if line.strip().startswith("FR"))
    assert "40 ms" in fl and "OPEN" in fl and fl.endswith(" 3")
    assert "never" in fr and "65535+" in fr and fr.endswith("255+")


def test_health_text_without_extension():
    h = p.BusHealth(1, 0, 0xFFFF, 0, 0, 0, 0, 0, [p.RuleHealth(5, 2, 0, 0)])
    t = cli.health_text(h)
    assert "250000 bit/s" in t and "last frame   none" in t and "without the sleep/wake" in t
    assert "stale" not in t


def test_snapshot_text_marks_trigger():
    recs = [p.SnapshotRecord(1000 + 10 * i, 0x245, 5, bytes([i, 0, 0x40, 0, 0, 0, 0, 0])) for i in range(4)]
    st = p.CanSnapshotState(2, 4, 2, 2, 1800)
    t = cli.snapshot_text(st, recs).splitlines()
    assert t[0] == "# frozen, 4 frames, trigger: door rule timed out while deployed at frame 2, 1800 ms ago"
    assert t[3].startswith(">   2") and "+0" in t[3] and "0x245  [5] 02 00 40 00 00" in t[3]
    assert t[1].startswith("    0") and "-20" in t[1]
    rows = cli.snapshot_rows(st, recs)
    assert rows["status"]["reason"] == "door rule timed out while deployed"
    assert [f.get("trigger", False) for f in rows["frames"]] == [False, False, True, False]


def test_snapshot_text_rolling_and_empty():
    assert cli.snapshot_text(p.CanSnapshotState(3, 0), []).splitlines() == ["# rolling, 0 frames", "snapshot empty"]
    rec = p.SnapshotRecord(5, 0x208, 8, bytes(8))
    out = cli.snapshot_text(p.CanSnapshotState(3, 1), [rec]).splitlines()
    assert out[1].startswith("    0") and ">" not in out[1]


def test_status_text_shows_adc_restarts():
    s = p.Status(adc_restarts=3)
    assert "adc_restarts=3" in cli._status_text(s)
    assert "adc_restarts" not in cli._status_text(p.Status())
