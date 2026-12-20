"""wtctl command line."""

from __future__ import annotations

import argparse
import asyncio
import contextlib
import json
import logging
import sys
import time
from pathlib import Path
from typing import Any

from . import __version__
from . import protocol as p
from .client import (
    ClientError,
    OtaProgress,
    WTClient,
    images_from_file,
    load_devices,
    lookup_key,
    save_device,
)
from .protocol import MsgType


def _out(args: argparse.Namespace, obj: Any, text: str | None = None) -> None:
    if args.json:
        print(json.dumps(obj, indent=2, default=lambda o: o.hex() if isinstance(o, bytes) else str(o)))
    else:
        print(text if text is not None else _pretty(obj))


def _pretty(obj: Any, indent: int = 0) -> str:
    pad = "  " * indent
    if isinstance(obj, dict):
        lines = []
        for k, v in obj.items():
            if isinstance(v, (dict, list)) and v:
                lines.append(f"{pad}{k}:")
                lines.append(_pretty(v, indent + 1))
            else:
                lines.append(f"{pad}{k}: {v}")
        return "\n".join(lines)
    if isinstance(obj, list):
        return "\n".join(_pretty(v, indent) if isinstance(v, dict) else f"{pad}- {v}" for v in obj)
    return f"{pad}{obj}"


# ---------------------------------------------------------------------------- connection


async def _make_client(args: argparse.Namespace) -> WTClient:
    fixed_key = p.parse_key(args.key) if args.key else None
    if args.tcp:
        from .transport import TcpTransport

        host, _, port = args.tcp.rpartition(":")
        transport: Any = TcpTransport(host or "127.0.0.1", int(port or 7590))
        hint = None
    else:
        from .transport import BleTransport, find_device, scan

        target = args.address
        if target is None:
            devs = [(s, e["address"]) for s, e in load_devices().items() if e.get("address")]
            if len(devs) == 1:
                target = devs[0][1]
            else:
                found = await scan(5.0)
                if len(found) != 1:
                    raise ClientError(
                        "no device found" if not found else "several devices found; pass --address"
                    )
                target = found[0][0]
        hint = target
        dev = await find_device(target) if not _looks_like_address(target) else target
        transport = BleTransport(dev)

    def key_lookup(serial: str) -> bytes | None:
        return lookup_key(serial) or (lookup_key(hint) if hint else None)

    return WTClient(transport, fixed_key, key_lookup=None if fixed_key else key_lookup)


def _looks_like_address(s: str) -> bool:
    return s.count(":") == 5 or s.count("-") == 4  # MAC or CoreBluetooth UUID


@contextlib.asynccontextmanager
async def _session(args: argparse.Namespace):
    c = await _make_client(args)
    await c.connect()
    try:
        yield c
    finally:
        with contextlib.suppress(Exception):
            await c.close()


# ---------------------------------------------------------------------------- commands


async def cmd_scan(args: argparse.Namespace) -> None:
    from .transport import scan

    found = await scan(args.timeout)
    known = load_devices()
    rows = [{"address": a, "name": n, "rssi": r, "key": "yes" if n in known else "no"} for a, n, r in found]
    _out(args, rows, "\n".join(f"{r['address']}  {r['name']:<16} rssi={r['rssi']}  key={r['key']}" for r in rows) or "no devices")


def _status_text(s: p.Status) -> str:
    d = s.to_dict()
    doors = " ".join(f"{k}={v.lower()}" for k, v in d["doors"].items())
    flags = ",".join(k for k, v in d["flags"].items() if v) or "-"
    return (
        f"mode {d['mode'].lower()}  up {s.uptime_s}s  fw {d['fw_version']}  supply {s.supply_v:.1f} V  temp {s.temp_c} C\n"
        f"doors  {doors}\n"
        f"left   {d['state_l'].lower():<10} fault={d['fault_l'].lower()} end={d['end_l'].lower()} "
        f"I={s.current_l} peak={s.peak_l} runs={s.runs_l} timeouts={s.timeouts_l}\n"
        f"right  {d['state_r'].lower():<10} fault={d['fault_r'].lower()} end={d['end_r'].lower()} "
        f"I={s.current_r} peak={s.peak_r} runs={s.runs_r} timeouts={s.timeouts_r}\n"
        f"CAN    {'alive' if s.can_alive else 'SILENT'} {s.can_fps} fps age={s.can_last_age_ms}ms rec={s.can_rec} "
        f"lec={s.can_lec} {p.BITRATES.get(s.bitrate_idx, '?')} bit/s"
        + (f"  speed {s.speed_kph:.1f} km/h" if s.speed_kph is not None else "")
        + f"\nflags  {flags}"
        + (f"  adc_restarts={_sat(s.adc_restarts, 255)}" if s.adc_restarts else "")
    )


async def cmd_status(args: argparse.Namespace) -> None:
    async with _session(args) as c:
        s = await c.status()
        _out(args, s.to_dict(), _status_text(s))
        if not args.watch:
            return
        q: asyncio.Queue = asyncio.Queue()
        c.add_listener(lambda t, m: q.put_nowait(m) if t == MsgType.EVT_STATUS else None)
        await c.subscribe_status(True)
        while True:
            s = await q.get()
            if not args.json:
                print("\033[2J\033[H", end="")
            _out(args, s.to_dict(), _status_text(s))


async def cmd_move(args: argparse.Namespace) -> None:
    mask = p.parse_side(args.side)
    async with _session(args) as c:
        if args.command == "stop":
            await c.stop(mask)
        else:
            await c.move(mask, p.Direction.DEPLOY if args.command == "deploy" else p.Direction.RETRACT, args.force)
        print("ok")


async def cmd_mode(args: argparse.Namespace) -> None:
    async with _session(args) as c:
        await c.set_mode(args.mode)
        print("ok")


async def cmd_config(args: argparse.Namespace) -> None:
    async with _session(args) as c:
        if args.action == "show":
            cfg = await c.config_get()
        elif args.action == "defaults":
            cfg = await c.config_defaults()
        else:
            if not args.pairs:
                raise ClientError("config set needs key=value pairs")
            changes = {}
            for kv in args.pairs:
                k, sep, v = kv.partition("=")
                if not sep:
                    raise ClientError(f"expected key=value, got {kv!r}")
                changes[k.strip()] = v.strip()
            cfg = await c.config_set(changes)
        for w in cfg.warnings():
            print(f"warning: {w}", file=sys.stderr)
        d = cfg.to_dict()
        _out(args, d)


async def cmd_log(args: argparse.Namespace) -> None:
    async with _session(args) as c:
        def show(r: p.LogRecord) -> None:
            if args.json:
                print(json.dumps(r.to_dict() | {"type_name": r.type_name, "text": r.describe()} | r.details()))
            else:
                print(f"#{r.seq:<7} t+{r.time_s:>6}s  {r.type_name:<10} {r.describe()}")

        start = args.from_seq
        if start is None:
            st = await c.log_read(0, 1)
            start = max(st.oldest, st.head - args.last) if args.last else st.oldest
        last = start - 1
        async for r in c.log_iter(start):
            show(r)
            last = r.seq
        if not args.follow:
            return
        q: asyncio.Queue = asyncio.Queue()
        c.add_listener(lambda t, m: q.put_nowait(m) if t == MsgType.EVT_EVENT else None)
        c.keep_alive(True)
        while True:
            r = await q.get()
            if r.seq > last:
                show(r)
                last = r.seq


def _sat(v: int, cap: int = 0xFFFF) -> str:
    return f"{v}+" if v >= cap else str(v)


def health_text(h: p.BusHealth) -> str:
    """Human-readable BUS_HEALTH (wtctl health)."""
    lines = [
        f"bitrate      {p.BITRATES.get(h.bitrate_idx, '?')} bit/s",
        f"frames/s     {h.fps}",
        f"last frame   {'none' if h.last_age_ms >= 0xFFFF else _sat(h.last_age_ms) + ' ms ago'}",
        f"errors       rec={h.rec} tec={h.tec} lec={h.lec}  overruns={h.overruns}",
        f"frames       {h.frames}",
    ]
    if h.has_extension:
        lines += [
            f"wakes        {h.wakes}",
            f"sleeps       {h.sleeps}",
            f"bus silent   {h.silent_episodes} episodes, longest {p._ms(h.longest_silent_ms or 0)}",
        ]
    else:
        lines.append("(firmware without the sleep/wake/silent counters)")
    lines.append("rules        age      value     csum_fail ctr_fail" + ("  stale" if h.has_extension else ""))
    for i, r in enumerate(h.rules):
        age = "never" if r.age_ms >= 0xFFFF else f"{r.age_ms} ms"
        row = f"  {p._rule_name(i):<10} {age:<8} {p._enum_name(p.DoorState, r.val):<9} {_sat(r.csum_fail):<9} {_sat(r.ctr_fail):<8}"
        if h.has_extension and h.stale_episodes is not None and i < len(h.stale_episodes):
            row += f" {_sat(h.stale_episodes[i], 255)}"
        lines.append(row.rstrip())
    return "\n".join(lines)


async def cmd_health(args: argparse.Namespace) -> None:
    async with _session(args) as c:
        h = await c.bus_health()
        d = h.to_dict()
        d["bitrate"] = p.BITRATES.get(h.bitrate_idx, "?")
        _out(args, d, health_text(h))


def _can_hex(data: bytes, dlc: int | None = None) -> str:
    return data[: dlc if dlc is not None else len(data)].hex(" ")


async def cmd_can(args: argparse.Namespace) -> None:
    async with _session(args) as c:
        if args.action == "census":
            ents = await c.can_census()
            rows = [{"id": f"0x{e.id:03x}", "count": e.count, "period_ms": e.period_ms, "dlc": e.dlc, "data": _can_hex(e.data, e.dlc)} for e in ents]
            _out(args, rows, "\n".join(f"{r['id']}  n={r['count']:<9} {r['period_ms']:>5} ms  [{r['dlc']}] {r['data']}" for r in rows))
        elif args.action == "watch":
            if not args.ids:
                raise ClientError("can watch needs at least one id")
            ids = [int(x, 16) for x in args.ids][:8]
            q: asyncio.Queue = asyncio.Queue()
            c.add_listener(lambda t, m: q.put_nowait(m) if t == MsgType.EVT_CAN_RECORDS else None)
            await c.can_subscribe(p.CanSubscription(i, b"\xff" * 8, args.interval) for i in ids)
            t_ms = 0
            try:
                while True:
                    m = await q.get()
                    if m.drops:
                        print(f"-- {m.drops} records dropped")
                    for r in m.records:
                        t_ms += r.dt_ms
                        print(f"{t_ms / 1000:10.3f}  0x{r.id:03x}  [{r.dlc}] {_can_hex(r.data)}")
            finally:
                with contextlib.suppress(Exception):
                    await c.can_subscribe([])
        elif args.action == "timeline":
            out_rows, texts = [], []
            for idx in ([args.index] if args.index is not None else [0, 1]):
                tl = await c.wake_timeline(idx, raw=args.raw)
                out_rows.append(timeline_rows(tl))
                texts.append(timeline_text(tl))
            _out(args, out_rows, "\n\n".join(texts))
        elif args.action == "snapshot":
            if args.clear:
                st = await c.can_snapshot_clear()
                _out(args, st.to_dict(), f"cleared: {st.describe()}")
                return
            if args.arm or args.trigger is not None:
                trig = int(args.trigger, 16) if args.trigger else 0xFFFF
                st = await c.can_snapshot_arm(trig, args.pre)
                print(f"armed: {st.describe()}", file=sys.stderr)
                while st.state == 1:
                    await asyncio.sleep(1)
                    st = await c.can_snapshot_status()
            else:
                st = await c.can_snapshot_status()
            if args.status:
                _out(args, st.to_dict(), st.describe())
                return
            recs = await c.can_snapshot_read(st)
            _out(args, snapshot_rows(st, recs), snapshot_text(st, recs))


def timeline_rows(tl: p.WakeTimeline) -> dict[str, Any]:
    return {
        "index": tl.index, "valid": bool(tl.valid), "trigger": tl.trigger_name, "age_s": tl.age_s,
        "door_frame_ms": None if tl.door_frame_ms == 0xFFFF else tl.door_frame_ms,
        "door_valid_ms": None if tl.door_valid_ms == 0xFFFF else tl.door_valid_ms,
        "door_raw": f"{tl.door_raw:02x}",
        "doors": {n: p.DoorState((tl.door_vals >> (6 - 2 * i)) & 3).name if ((tl.door_vals >> (6 - 2 * i)) & 3) in (0, 1, 2) else "?"
                  for i, n in enumerate(p.DOOR_NAMES)},
        "ids": [{"id": f"0x{e.id:03x}", "dt_ms": e.dt_ms, "dlc": e.dlc, "data": _can_hex(e.data)} for e in tl.entries],
    } | ({
        "door_frames": [{"dt_ms": f.dt_ms, "verdict": p.df_flags_str(f.flags), "flags": f.flags,
                         "fields": _tl_fields(f.vals), "dlc": f.dlc, "data": _can_hex(f.data)} for f in tl.door_frames],
        "changes": [{"id": f"0x{e.id:03x}", "dt_ms": e.dt_ms, "dlc": e.dlc, "data": _can_hex(e.data)}
                    for e in tl.changes],
    } if tl.door_frames or tl.changes else {})


def _tl_fields(vals: int) -> str:
    names = {0: "-", 1: "open", 2: "closed", 3: "?"}
    return " ".join(f"{n}={names[(vals >> (6 - 2 * i)) & 3]}" for i, n in enumerate(p.DOOR_NAMES))


def timeline_text(tl: p.WakeTimeline) -> str:
    """wtctl can timeline: when each ID first appeared after the bus woke, and when the doors became valid."""
    which = "latest" if tl.index == 0 else "previous"
    if not tl.valid:
        return f"wake timeline ({which}): none recorded"
    r = timeline_rows(tl)
    lines = [
        f"wake timeline ({which}, {tl.age_s} s ago), start: {tl.trigger_name}",
        f"  first door frame {r['door_frame_ms']} ms, first valid door {r['door_valid_ms']} ms,"
        f" raw {r['door_raw']}, " + " ".join(f"{k}={v}" for k, v in r["doors"].items()),
    ]
    for e in tl.entries:
        dt = f"{e.dt_ms:>6} ms" if e.dt_ms != 0xFFFF else " later   "
        lines.append(f"  {dt}  0x{e.id:03x}  [{e.dlc}] {_can_hex(e.data)}")
    if tl.door_frames:
        lines.append(f"  door frames ({len(tl.door_frames)}, decoder verdict, field decode of this frame):")
        for f in tl.door_frames:
            lines.append(f"  {f.dt_ms:>6} ms  [{f.dlc}] {_can_hex(f.data):<23}  {p.df_flags_str(f.flags):<22}"
                         f" {_tl_fields(f.vals)}")
    if tl.changes:
        lines.append(f"  changes on watched IDs, first 3 s ({len(tl.changes)}):")
        for e in tl.changes:
            lines.append(f"  {e.dt_ms:>6} ms  0x{e.id:03x}  [{e.dlc}] {_can_hex(e.data)}")
    return "\n".join(lines)


def snapshot_rows(st: p.CanSnapshotState, recs: list[p.SnapshotRecord]) -> dict[str, Any]:
    frames = [
        {"t_ms": r.t_ms, "id": f"0x{r.id:03x}", "dlc": r.dlc, "data": _can_hex(r.data, r.dlc)}
        | ({"trigger": True} if st.has_trigger and i == st.trigger_index else {})
        for i, r in enumerate(recs)
    ]
    return {"status": st.to_dict(), "frames": frames}


def snapshot_text(st: p.CanSnapshotState, recs: list[p.SnapshotRecord]) -> str:
    """wtctl can snapshot: a status line, then the frames oldest first; the trigger frame is marked '>'."""
    lines = [f"# {st.describe()}"]
    t0 = recs[st.trigger_index].t_ms if st.has_trigger and st.trigger_index < len(recs) else None
    for i, r in enumerate(recs):
        mark = ">" if t0 is not None and i == st.trigger_index else " "
        rel = f" {r.t_ms - t0:+7d}" if t0 is not None else ""
        lines.append(f"{mark}{i:>4} {r.t_ms:>9}{rel}  0x{r.id:03x}  [{r.dlc}] {_can_hex(r.data, r.dlc)}")
    if st.has_trigger and recs and st.trigger_index >= len(recs):
        lines.append(">      (trigger after the last frame: no frames since)")
    if not recs:
        lines.append("snapshot empty")
    return "\n".join(lines)


async def cmd_fw_info(args: argparse.Namespace) -> None:
    async with _session(args) as c:
        fw = await c.fw_info()
        d = fw.to_dict()
        if c.hello:
            d["hello"] = c.hello.to_dict()
        _out(args, d)


async def cmd_confirm(args: argparse.Namespace) -> None:
    async with _session(args) as c:
        await c.confirm()
        print("confirmed")


async def cmd_reboot(args: argparse.Namespace) -> None:
    async with _session(args) as c:
        await c.reboot()
        print("rebooting")


async def cmd_ota(args: argparse.Namespace) -> None:
    images = images_from_file(Path(args.file).read_bytes())
    for slot, img in images.items():
        d = p.parse_descriptor(img)
        print(f"slot {p.SLOT_NAMES[slot]}: {len(img)} B, version {p.version_str(d.version)}, git {d.git:08x}", file=sys.stderr)
    t0 = time.monotonic()

    def progress(pr: OtaProgress) -> None:
        if pr.phase == "transfer" and pr.total:
            pct = 100 * pr.fraction
            bar = "#" * int(pct / 2.5)
            print(f"\r  transfer [{bar:<40}] {pr.done}/{pr.total} pages {pct:5.1f}%", end="", file=sys.stderr, flush=True)
            if pr.done == pr.total:
                print(file=sys.stderr)
        else:
            extra = f" ({pr.message})" if pr.message else ""
            print(f"  {pr.phase}{extra}  [{time.monotonic() - t0:.0f}s]", file=sys.stderr)

    async with _session(args) as c:
        fw = await c.ota(images, progress)
        _out(args, fw.to_dict(), f"OTA complete: slot {p.SLOT_NAMES[fw.running_slot]} "
             f"{p.version_str(fw.slot(fw.running_slot).version)} confirmed")


def _print_qr(serial: str, key: bytes, invert: bool = False) -> None:
    """Pairing QR (wt1:<serial>:<key>) for the phone app, drawn with the bundled encoder."""
    from . import qrtext

    print(f"{serial}: scan with the Running Boards app (device > Scan QR code)")
    print(qrtext.render(qrtext.encode(p.qr_payload(serial, key), ec="M"), invert=invert))


async def cmd_keys(args: argparse.Namespace) -> None:
    if args.action == "add":
        if args.serial and args.serial.startswith("wt1:") and not args.hexkey:
            args.serial, key = p.parse_qr_payload(args.serial)  # scanned provisioning QR
        elif not args.serial or not args.hexkey:
            raise ClientError("usage: wtctl keys add <serial> <hexkey> | keys add wt1:<serial>:<hexkey>")
        else:
            key = p.parse_key(args.hexkey)
        save_device(args.serial, key, args.address)
        print(f"saved key for {args.serial}")
        if args.qr:
            _print_qr(args.serial, key, args.invert)
    else:
        devs = load_devices()
        if args.qr:
            picked = {s: e for s, e in devs.items() if not args.serial or s.lower() == args.serial.lower()}
            if not picked:
                raise ClientError(f"no saved key for {args.serial}" if args.serial else "no keys")
            for s, e in picked.items():
                _print_qr(s, p.parse_key(e["key"]), args.invert)
            return
        rows = [{"serial": s, "address": e.get("address") or "", "key": e["key"][:4] + "…" + e["key"][-4:]} for s, e in devs.items()]
        _out(args, rows, "\n".join(f"{r['serial']:<16} {r['address']:<20} {r['key']}" for r in rows) or "no keys")


# ---------------------------------------------------------------------------- parser


def build_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(prog="wtctl", description="WT1075N running-board open firmware client")
    ap.add_argument("--version", action="version", version=f"wtctl {__version__}")
    ap.add_argument("--tcp", metavar="HOST:PORT", help="connect to the simulator over TCP (e.g. localhost:7590)")
    ap.add_argument("--address", "-a", help="BLE address or advertised name (serial)")
    ap.add_argument("--key", help="device key (hex32); default: ~/.config/wtctl/devices.json")
    ap.add_argument("--json", action="store_true", help="JSON output")
    ap.add_argument("-v", "--verbose", action="count", default=0)
    sub = ap.add_subparsers(dest="command", required=True)

    s = sub.add_parser("scan", help="list nearby devices")
    s.add_argument("--timeout", type=float, default=5.0)
    s.set_defaults(func=cmd_scan)

    s = sub.add_parser("status", help="show status")
    s.add_argument("--watch", "-w", action="store_true", help="subscribe to 1 Hz status")
    s.set_defaults(func=cmd_status)

    for name in ("deploy", "retract", "stop"):
        s = sub.add_parser(name, help=f"{name} board(s)")
        s.add_argument("side", nargs="?", default="both", choices=["left", "right", "both"])
        if name != "stop":
            s.add_argument("--force", action="store_true", help="override the speed-unknown interlock")
        else:
            s.set_defaults(force=False)
        s.set_defaults(func=cmd_move)

    s = sub.add_parser("mode", help="set mode (persisted)")
    s.add_argument("mode", choices=["auto", "manual", "observe", "disabled"])
    s.set_defaults(func=cmd_mode)

    s = sub.add_parser("config", help="show/set config")
    s.add_argument("action", choices=["show", "set", "defaults"])
    s.add_argument("pairs", nargs="*", metavar="key=value", help="e.g. dwell_ms=1500 rules[0].debounce=3 speed.enabled=1")
    s.set_defaults(func=cmd_config)

    s = sub.add_parser("log", help="read the event log")
    s.add_argument("--follow", "-f", action="store_true")
    s.add_argument("--from", dest="from_seq", type=int)
    s.add_argument("--last", "-n", type=int, help="only the last N records")
    s.set_defaults(func=cmd_log)

    s = sub.add_parser("can", help="CAN introspection")
    s.add_argument("action", choices=["census", "watch", "snapshot", "timeline"])
    s.add_argument("ids", nargs="*", help="hex CAN ids for watch (≤8)")
    s.add_argument("--interval", type=int, default=0, help="watch: min interval per id (ms)")
    s.add_argument("--arm", action="store_true", help="snapshot: arm now (trigger immediately)")
    s.add_argument("--trigger", help="snapshot: arm with this hex trigger id")
    s.add_argument("--pre", type=int, default=32, help="snapshot: frames before the trigger")
    s.add_argument("--status", action="store_true", help="snapshot: only show the black-box state")
    s.add_argument("--clear", action="store_true", help="snapshot: drop the capture, back to the rolling black box")
    s.add_argument("--index", type=int, choices=[0, 1], help="timeline: 0 latest, 1 previous (default both)")
    s.add_argument("--raw", action="store_true",
                   help="timeline: also the raw door frames with the decoder's verdict and the changes on the"
                        " watched IDs (fw 1.0.6, latest timeline)")
    s.set_defaults(func=cmd_can)

    sub.add_parser("health", help="CAN bus health").set_defaults(func=cmd_health)
    sub.add_parser("fw-info", help="firmware slots").set_defaults(func=cmd_fw_info)

    s = sub.add_parser("ota", help="firmware update from a release bundle or image")
    s.add_argument("file", help="wt-fw-<version>.zip or app_slotX.bin")
    s.set_defaults(func=cmd_ota)

    sub.add_parser("confirm", help="confirm the running image").set_defaults(func=cmd_confirm)
    sub.add_parser("reboot", help="reboot the device").set_defaults(func=cmd_reboot)

    s = sub.add_parser("keys", help="manage device keys")
    s.add_argument("action", choices=["add", "list"])
    s.add_argument("serial", nargs="?")
    s.add_argument("hexkey", nargs="?")
    s.add_argument("--qr", action="store_true", help="print the pairing QR code (with list: all saved keys, or just [serial])")
    s.add_argument("--invert", action="store_true", help="QR for light-background terminals")
    s.set_defaults(func=cmd_keys)
    return ap


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    logging.basicConfig(level=logging.WARNING - 10 * args.verbose, format="%(levelname)s %(name)s: %(message)s")
    try:
        asyncio.run(args.func(args))
    except KeyboardInterrupt:
        return 130
    except (ClientError, p.ProtocolError, ValueError, OSError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    except Exception as e:  # transport errors from bleak etc.
        if args.verbose:
            raise
        print(f"error: {type(e).__name__}: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
