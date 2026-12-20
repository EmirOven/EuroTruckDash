#!/usr/bin/env python3
"""EuroTruckDash Map & Ferry Exporter.

Uses sk-zk/Extractor (tools/extractor/extractor) to read SCS HashFS v1/v2 and
ProMods ZIP archives and writes EuroTruckDash map assets into config/map/:
  - ferries.conf  (real ferry ports, destinations, prices, crossing time)
  - roads.bin     (when sector extraction/parsing is available)
  - pois.bin      (when POI extraction/parsing is available)

Can be run standalone or invoked from the Companion App (companion/app.py).
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path
from typing import Callable

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_EXTRACTOR = REPO_ROOT / "tools" / "extractor" / "extractor"
DEFAULT_OUT_DIR = REPO_ROOT / "config" / "map"
DEFAULT_GAME_DIR = Path.home() / ".local/share/Steam/steamapps/common/Euro Truck Simulator 2"
DEFAULT_MOD_DIR = Path.home() / (
    ".local/share/Steam/steamapps/compatdata/227300/pfx/drive_c/users/steamuser/"
    "Documents/Euro Truck Simulator 2/mod"
)

LogFn = Callable[[str], None]


def _default_log(msg: str) -> None:
    print(msg, flush=True)


def find_extractor() -> Path | None:
    if DEFAULT_EXTRACTOR.is_file() and os.access(DEFAULT_EXTRACTOR, os.X_OK):
        return DEFAULT_EXTRACTOR
    which = shutil.which("extractor")
    return Path(which) if which else None


def find_def_archives(game_dir: Path, mod_dir: Path | None) -> list[Path]:
    """Return ordered list of archives that may contain def/ferry data (mods last to override)."""
    archives: list[Path] = []
    if game_dir.is_dir():
        def_scs = game_dir / "def.scs"
        if def_scs.is_file():
            archives.append(def_scs)
        for p in sorted(game_dir.glob("dlc_*.scs")):
            if p.is_file():
                archives.append(p)
    if mod_dir and mod_dir.is_dir():
        for p in sorted(mod_dir.glob("*.scs")):
            low = p.name.lower()
            if any(k in low for k in ("def", "map", "ferry", "cnx", "rusmap", "promods")):
                archives.append(p)
        for p in sorted(mod_dir.glob("*.zip")):
            archives.append(p)
    return archives


def _clean_label(raw: str, fallback: str) -> str:
    s = raw.strip()
    if s.startswith("@@") and s.endswith("@@") and len(s) > 4:
        s = s[2:-2]
    if not s:
        s = fallback
    if s.islower() or "_" in s:
        s = s.replace("_", " ").title()
    return s.replace("|", " ")


def _parse_ferry_defs(ferry_dir: Path) -> tuple[dict[str, str], list[tuple[str, str, int, int, int]]]:
    ports: dict[str, str] = {}
    conns: dict[tuple[str, str], tuple[int, int, int]] = {}

    if not ferry_dir.is_dir():
        return ports, []

    re_port_id = re.compile(r"ferry_data\s*:\s*ferry\.([A-Za-z0-9_]+)")
    re_port_name = re.compile(r'ferry_name\s*:\s*"([^"]+)"')
    for p in sorted(ferry_dir.glob("*.sui")) + sorted(ferry_dir.glob("*.sii")):
        try:
            text = p.read_text(encoding="utf-8", errors="ignore")
        except OSError:
            continue
        m_id = re_port_id.search(text)
        if not m_id:
            continue
        pid = m_id.group(1).lower()
        m_name = re_port_name.search(text)
        raw_name = m_name.group(1) if m_name else ""
        ports[pid] = _clean_label(raw_name, pid)

    conn_dir = ferry_dir / "connection"
    re_conn = re.compile(r"ferry_connection\s*:\s*conn\.([A-Za-z0-9_]+)\.([A-Za-z0-9_]+)")
    re_price = re.compile(r"\bprice\s*:\s*(\d+)")
    re_time = re.compile(r"\btime\s*:\s*(\d+)")
    re_dist = re.compile(r"\bdistance\s*:\s*(\d+)")
    if conn_dir.is_dir():
        for p in sorted(conn_dir.glob("*.sii")):
            try:
                text = p.read_text(encoding="utf-8", errors="ignore")
            except OSError:
                continue
            for block in text.split("ferry_connection"):
                if "conn." not in block:
                    continue
                m_c = re_conn.search("ferry_connection" + block)
                if not m_c:
                    continue
                src, dst = m_c.group(1).lower(), m_c.group(2).lower()
                price = int(m_p.group(1)) if (m_p := re_price.search(block)) else 0
                t_min = int(m_t.group(1)) if (m_t := re_time.search(block)) else 0
                dist = int(m_d.group(1)) if (m_d := re_dist.search(block)) else 0
                conns[(src, dst)] = (price, t_min, dist)

    rows: list[tuple[str, str, int, int, int]] = []
    for (src, dst), (price, t_min, dist) in sorted(conns.items()):
        rows.append((src, dst, price, t_min, dist))
    return ports, rows


def export_ferries(
    game_dir: Path,
    mod_dir: Path | None,
    out_dir: Path,
    extractor: Path | None = None,
    log: LogFn = _default_log,
) -> tuple[int, int]:
    """Extract def/ferry from game + mod archives and write out_dir/ferries.conf."""
    ext = extractor or find_extractor()
    if not ext:
        raise RuntimeError(
            f"sk-zk/Extractor not found at {DEFAULT_EXTRACTOR}. "
            "Place the extractor binary there or on PATH."
        )

    archives = find_def_archives(game_dir, mod_dir)
    if not archives:
        raise RuntimeError(f"No ETS2 .scs archives found in {game_dir}")

    out_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="ets2_ferry_") as tmp:
        tmp_path = Path(tmp)
        for arc in archives:
            log(f"[ferry] scanning {arc.name} ...")
            cmd = [str(ext), str(arc), "--partial=/def/ferry", f"--dest={tmp_path}"]
            subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)

        ports, rows = _parse_ferry_defs(tmp_path / "def" / "ferry")

    conf_path = out_dir / "ferries.conf"
    with conf_path.open("w", encoding="utf-8") as f:
        f.write("# Generated by companion/map_exporter.py\n")
        f.write("# src_id|src_name|dst_id|dst_name|price_eur|time_min|dist_km\n")
        for src, dst, price, t_min, dist in rows:
            sname = _clean_label(ports.get(src, ""), src)
            dname = _clean_label(ports.get(dst, ""), dst)
            f.write(f"{src}|{sname}|{dst}|{dname}|{price}|{t_min}|{dist}\n")

    log(f"[ferry] wrote {len(rows)} connection(s) across {len(ports)} port(s) -> {conf_path}")
    return len(ports), len(rows)


def find_map_archives(game_dir: Path, mod_dir: Path | None) -> list[Path]:
    """Return ordered list of archives containing map/europe/*.base (mods last to override)."""
    archives: list[Path] = []
    if game_dir.is_dir():
        base_map = game_dir / "base_map.scs"
        if base_map.is_file():
            archives.append(base_map)
        for p in sorted(game_dir.glob("dlc_*.scs")):
            low = p.name.lower()
            if any(k in low for k in ("east", "north", "fr", "it", "balt", "balkan", "iberia", "greece", "iceland", "polar")):
                archives.append(p)
    if mod_dir and mod_dir.is_dir():
        for p in sorted(mod_dir.glob("*.scs")):
            low = p.name.lower()
            if "map" in low or "cnx-" in low:
                archives.append(p)
    return archives


# SCS Map ItemType IDs (from TruckLib/ScsMap/Enums.cs)
ITEM_ROAD        = 0x03
ITEM_PREFAB      = 0x04
ITEM_COMPANY     = 0x06
ITEM_SERVICE     = 0x07
ITEM_MAP_OVERLAY = 0x12
ITEM_FERRY       = 0x13
ITEM_FUEL_PUMP   = 0x23

# EuroTruckDash POI kinds (matching src/telemetry.h ETS2_CTX_*)
CTX_REFUEL  = 1
CTX_SLEEP   = 2
CTX_SERVICE = 3
CTX_FERRY   = 4
CTX_JOB     = 6


def _read_sector_items_and_nodes(
    path: Path,
) -> tuple[dict[int, tuple[int, int, int]], dict[int, list[tuple[float, float, float, float, float, float]]]]:
    """
    Parse a v907 .base sector file:
      1. Extract trailing 56-byte Node table (handles variable-length vis_area_child_uids tail).
      2. Scan the item section for (uint32 item_type, uint64 uid) matching known node item UIDs,
         and read kdop flags kflag3 (offset +54: bit 0 = Secret) & kflag4 (offset +55: bit 1 = !ShowInUiMap).
    Returns:
      - uid_to_info:  uid -> (item_type, kflag3, kflag4)
      - uid_to_nodes: uid -> list of (x, z, qw, qx, qy, qz)
    """
    import struct

    try:
        d = path.read_bytes()
    except OSError:
        return {}, {}
    nlen = len(d)
    if nlen < 64:
        return {}, {}

    node_off = -1
    node_cnt = 0
    for vis_cnt in range(0, 10000):
        vis_start = nlen - 4 - vis_cnt * 8
        if vis_start < 64:
            break
        if struct.unpack_from("<I", d, vis_start)[0] != vis_cnt:
            continue
        max_nodes = (vis_start - 20) // 56
        for cnt in range(1, max_nodes + 1):
            off = vis_start - 4 - cnt * 56
            if off < 20:
                break
            if struct.unpack_from("<I", d, off)[0] != cnt:
                continue
            check = min(5, cnt)
            ok = True
            for i in range(check):
                _, _, _, _, qw, qx, qy, qz, _, _, _ = struct.unpack_from("<Qiii4fQQI", d, off + 4 + i * 56)
                qn = qw * qw + qx * qx + qy * qy + qz * qz
                if not (0.95 < qn < 1.05):
                    ok = False
                    break
            if ok:
                node_off = off
                node_cnt = cnt
                break
        if node_off >= 0:
            break

    if node_off < 0:
        return {}, {}

    uid_to_nodes: dict[int, list[tuple[float, float, float, float, float, float]]] = {}
    for i in range(node_cnt):
        _, x, _, z, qw, qx, qy, qz, bw, fw, _ = struct.unpack_from("<Qiii4fQQI", d, node_off + 4 + i * 56)
        n = (x / 256.0, z / 256.0, qw, qx, qy, qz)
        if bw:
            uid_to_nodes.setdefault(bw, []).append(n)
        if fw and fw != bw:
            uid_to_nodes.setdefault(fw, []).append(n)

    uid_to_info: dict[int, tuple[int, int, int]] = {}
    body = d[:node_off]
    limit = len(body) - 57
    for pos in range(20, limit):
        t = struct.unpack_from("<I", body, pos)[0]
        if t == 0 or t > 0x35:
            continue
        uid = struct.unpack_from("<Q", body, pos + 4)[0]
        if uid in uid_to_nodes and uid not in uid_to_info:
            kflag3 = body[pos + 54]
            kflag4 = body[pos + 55]
            uid_to_info[uid] = (t, kflag3, kflag4)

    return uid_to_info, uid_to_nodes


def _quat_fwd_xz(qw: float, qx: float, qy: float, qz: float) -> tuple[float, float]:
    """Rotate SCS forward vector (0, 0, -1) by WXYZ quaternion -> (fx, fz)."""
    fx = -2.0 * (qx * qz + qw * qy)
    fz = -(1.0 - 2.0 * (qx * qx + qy * qy))
    return fx, fz


def _hermite_road_segments(
    n0: tuple[float, float, float, float, float, float],
    n1: tuple[float, float, float, float, float, float],
) -> list[tuple[float, float, float, float]]:
    """Subdivide a curved ETS2 road segment into smooth cubic Hermite micro-segments."""
    import math

    x0, z0, w0, ax0, ay0, az0 = n0
    x1, z1, w1, ax1, ay1, az1 = n1
    dx, dz = x1 - x0, z1 - z0
    dist = math.hypot(dx, dz)
    if dist < 4.0 or dist > 500.0:
        return []

    fx0, fz0 = _quat_fwd_xz(w0, ax0, ay0, az0)
    fx1, fz1 = _quat_fwd_xz(w1, ax1, ay1, az1)

    # Align tangents along chord direction so start->end curve never loops backwards
    if fx0 * dx + fz0 * dz < 0.0:
        fx0, fz0 = -fx0, -fz0
    if fx1 * dx + fz1 * dz < 0.0:
        fx1, fz1 = -fx1, -fz1

    # Keep straight segments as 1 segment to stay compact and fast on Wave II
    dot_t = fx0 * fx1 + fz0 * fz1
    if dot_t > 0.996:
        return [(x0, z0, x1, z1)]

    steps = 6 if dist >= 40.0 else 4
    m0x, m0z = fx0 * dist, fz0 * dist
    m1x, m1z = fx1 * dist, fz1 * dist

    pts: list[tuple[float, float]] = [(x0, z0)]
    for s in range(1, steps):
        t = s / steps
        t2 = t * t
        t3 = t2 * t
        h00 = 2.0 * t3 - 3.0 * t2 + 1.0
        h10 = t3 - 2.0 * t2 + t
        h01 = -2.0 * t3 + 3.0 * t2
        h11 = t3 - t2
        px = h00 * x0 + h10 * m0x + h01 * x1 + h11 * m1x
        pz = h00 * z0 + h10 * m0z + h01 * z1 + h11 * m1z
        pts.append((px, pz))
    pts.append((x1, z1))

    return [(pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1]) for i in range(len(pts) - 1)]


def export_roads(
    game_dir: Path,
    mod_dir: Path | None,
    out_dir: Path,
    extractor: Path | None = None,
    log: LogFn = _default_log,
    max_segments: int = 1500000,
) -> int:
    """Extract map/europe/*.base sectors and build smooth visible roads.bin + clean pois.bin."""
    import struct

    ext = extractor or find_extractor()
    if not ext:
        raise RuntimeError(f"sk-zk/Extractor not found at {DEFAULT_EXTRACTOR}.")

    archives = find_map_archives(game_dir, mod_dir)
    if not archives:
        raise RuntimeError(f"No map .scs archives found in {game_dir}")

    out_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="ets2_map_") as tmp:
        tmp_path = Path(tmp)
        for arc in archives:
            log(f"[map] extracting sectors from {arc.name} ...")
            cmd = [str(ext), str(arc), "--partial=/map/europe", f"--dest={tmp_path}"]
            subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)

        sector_dir = tmp_path / "map" / "europe"
        sectors = sorted(sector_dir.glob("*.base")) if sector_dir.is_dir() else []
        log(f"[map] parsing visible curved Road items & POIs from {len(sectors)} sector(s) ...")

        segments: list[tuple[float, float, float, float]] = []
        seen_segs: set[tuple[int, int, int, int]] = set()
        pois: list[tuple[float, float, int]] = []
        seen_pois: set[tuple[int, int, int]] = set()
        skipped_hidden = 0

        # Do NOT map generic ITEM_MAP_OVERLAY (0x12): in ETS2 that includes road-number shields & labels!
        poi_type_map = {
            ITEM_FUEL_PUMP: CTX_REFUEL,
            ITEM_SERVICE: CTX_SERVICE,
            ITEM_FERRY: CTX_FERRY,
            ITEM_COMPANY: CTX_JOB,
        }

        for sec in sectors:
            uid_to_info, uid_to_nodes = _read_sector_items_and_nodes(sec)
            for uid, (t, kflag3, kflag4) in uid_to_info.items():
                pts = uid_to_nodes.get(uid)
                if not pts:
                    continue
                if t == ITEM_ROAD and len(pts) == 2:
                    # Skip Secret roads (kflag3 bit 0) and roads hidden from UI map (kflag4 bit 1)
                    if (kflag3 & 0x01) or (kflag4 & 0x02):
                        skipped_hidden += 1
                        continue
                    for x0, z0, x1, z1 in _hermite_road_segments(pts[0], pts[1]):
                        key = (int(x0), int(z0), int(x1), int(z1))
                        rkey = (int(x1), int(z1), int(x0), int(z0))
                        if key not in seen_segs and rkey not in seen_segs:
                            seen_segs.add(key)
                            segments.append((x0, z0, x1, z1))
                elif t in poi_type_map:
                    kind = poi_type_map[t]
                    px, pz = pts[0][0], pts[0][1]
                    pkey = (int(px) // 8, int(pz) // 8, kind)
                    if pkey not in seen_pois:
                        seen_pois.add(pkey)
                        pois.append((px, pz, kind))
            if len(segments) >= max_segments:
                break

    roads_path = out_dir / "roads.bin"
    with roads_path.open("wb") as f:
        f.write(struct.pack("<4sII", b"ETMR", 1, len(segments)))
        for x0, z0, x1, z1 in segments:
            f.write(struct.pack("<4f", x0, z0, x1, z1))

    pois_path = out_dir / "pois.bin"
    with pois_path.open("wb") as f:
        f.write(struct.pack("<4sII", b"ETDP", 1, len(pois)))
        for px, pz, kind in pois:
            f.write(struct.pack("<ffB3x", px, pz, kind))

    log(
        f"[map] wrote {len(segments)} curved Road segment(s) (skipped {skipped_hidden} hidden/secret) "
        f"-> {roads_path} ({roads_path.stat().st_size // 1024} KB), "
        f"{len(pois)} POI(s) -> {pois_path} ({pois_path.stat().st_size // 1024} KB)"
    )
    return len(segments)


def push_map_to_device(out_dir: Path, remote: str = "wave2", log: LogFn = _default_log) -> None:
    files = [p for p in (out_dir / "ferries.conf", out_dir / "roads.bin", out_dir / "route.bin", out_dir / "pois.bin") if p.is_file()]
    if not files:
        log("[sync] no map files to push")
        return
    subprocess.run(["ssh", remote, "mkdir -p ~/EuroTruckDash/config/map"], check=True)
    cmd = ["scp", *[str(p) for p in files], f"{remote}:~/EuroTruckDash/config/map/"]
    log(f"[sync] pushing {', '.join(p.name for p in files)} -> {remote}:~/EuroTruckDash/config/map/")
    subprocess.run(cmd, check=True)
    subprocess.run(
        ["ssh", remote, "for p in $(pidof eurotruck-dash 2>/dev/null || true); do kill -USR1 \"$p\" 2>/dev/null || true; done"],
        check=False,
    )
    log("[sync] sent SIGUSR1 hot-reload to eurotruck-dash")


def main() -> int:
    ap = argparse.ArgumentParser(description="Export ETS2 ferry/map data for EuroTruckDash")
    ap.add_argument("--game-dir", type=Path, default=DEFAULT_GAME_DIR)
    ap.add_argument("--mod-dir", type=Path, default=DEFAULT_MOD_DIR)
    ap.add_argument("--out-dir", type=Path, default=DEFAULT_OUT_DIR)
    ap.add_argument("--push", action="store_true", help="Push exported files to Wave II and hot-reload")
    ap.add_argument("--skip-roads", action="store_true", help="Only export ferries.conf")
    ap.add_argument("--remote", default="wave2")
    args = ap.parse_args()

    mod_dir = args.mod_dir if args.mod_dir.is_dir() else None
    export_ferries(args.game_dir, mod_dir, args.out_dir)
    if not args.skip_roads:
        export_roads(args.game_dir, mod_dir, args.out_dir)
    if args.push:
        push_map_to_device(args.out_dir, remote=args.remote)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
