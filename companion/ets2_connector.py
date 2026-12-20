#!/usr/bin/env python3
"""ETS2 Telemetry Connector for EuroTruckDash.

Streams ETDT v1 UDP packets (port 25555) to the phone over USB Ethernet.

Usage:
  python3 companion/ets2_connector.py --demo --host 172.16.42.1
  python3 companion/ets2_connector.py --shm /dev/shm/SCSTelemetry --host 172.16.42.1
"""

from __future__ import annotations

import argparse
import math
import socket
import struct
import time
from pathlib import Path

MAGIC = b"ETDT"
JOB_MAGIC = b"ETDJ"
VERSION = 1
DEFAULT_PORT = 25555
PACKET_FMT = "<4sBBbBHHHHHHHHIiiIfffI"  # 56 bytes (matches src/telemetry.h)
JOB_PACKET_FMT = "<4sBBBBIIIII32s32s32s16s"  # 140 bytes (matches src/telemetry.h)

TEL_FLAG_BLINKER_LEFT  = 1 << 0
TEL_FLAG_BLINKER_RIGHT = 1 << 1
TEL_FLAG_PARK_BRAKE    = 1 << 2
TEL_FLAG_CRUISE_ON     = 1 << 3
TEL_FLAG_ACC_ON        = 1 << 4
TEL_FLAG_LANE_ASSIST   = 1 << 5
TEL_FLAG_LIGHTS_LOW    = 1 << 6
TEL_FLAG_LIGHTS_HIGH   = 1 << 7
TEL_FLAG_BEACON        = 1 << 8
TEL_FLAG_HAZARD        = 1 << 9
TEL_FLAG_RETARDER      = 1 << 10
TEL_FLAG_DIFF_LOCK     = 1 << 11
TEL_FLAG_LIFT_AXLE     = 1 << 12
TEL_FLAG_WARNING       = 1 << 13

NAV_NONE         = 0
NAV_STRAIGHT     = 1
NAV_SLIGHT_LEFT  = 2
NAV_SLIGHT_RIGHT = 3
NAV_LEFT         = 4
NAV_RIGHT        = 5
NAV_SHARP_LEFT   = 6
NAV_SHARP_RIGHT  = 7
NAV_ROUNDABOUT_1 = 8
NAV_ROUNDABOUT_2 = 9
NAV_ROUNDABOUT_3 = 10
NAV_ROUNDABOUT_4 = 11
NAV_ROUNDABOUT_5 = 12
NAV_ROUNDABOUT_6 = 13

ETS2_CTX_NONE    = 0
ETS2_CTX_REFUEL  = 1
ETS2_CTX_SLEEP   = 2
ETS2_CTX_SERVICE = 3
ETS2_CTX_FERRY   = 4
ETS2_CTX_DELIVER = 5
ETS2_CTX_JOB     = 6


def pack_telemetry(
    *,
    speed_kmh: int = 0,
    rpm: int = 0,
    rpm_max: int = 2500,
    gear: int = 0,
    fuel_pct: int = 255,
    cruise_speed_kmh: int = 0,
    game_time_min: int = 0xFFFF,
    eta_min: int = 0xFFFF,
    rest_min: int = 0xFFFF,
    avg_fuel_x10: int = 0xFFFF,
    flags: int = 0,
    trip_km: int = -1,
    range_km: int = -1,
    nav_maneuver: int = NAV_NONE,
    nav_dist_m: int = 0,
    truck_x: float = 0.0,
    truck_z: float = 0.0,
    heading_deg: float = 0.0,
    context_action: int = ETS2_CTX_NONE,
) -> bytes:
    return struct.pack(
        PACKET_FMT,
        MAGIC,
        VERSION,
        nav_maneuver & 0xFF,
        max(-128, min(127, int(gear))),
        fuel_pct & 0xFF,
        max(0, min(65535, int(speed_kmh))),
        max(0, min(65535, int(rpm))),
        max(0, min(65535, int(rpm_max))),
        max(0, min(65535, int(cruise_speed_kmh))),
        game_time_min & 0xFFFF,
        eta_min & 0xFFFF,
        rest_min & 0xFFFF,
        avg_fuel_x10 & 0xFFFF,
        flags & 0xFFFFFFFF,
        int(trip_km),
        int(range_km),
        max(0, int(nav_dist_m)),
        float(truck_x),
        float(truck_z),
        float(heading_deg),
        int(context_action) & 0xFFFFFFFF,
    )


def _cstr(s: str, n: int) -> bytes:
    b = s.encode("ascii", errors="ignore")[: n - 1]
    return b + b"\x00" * (n - len(b))


def pack_job(
    *,
    active: bool = False,
    cargo: str = "",
    source: str = "",
    dest: str = "",
    market: str = "",
    income: int = 0,
    mass_kg: int = 0,
    planned_km: int = 0,
    remaining_km: int = 0,
    deadline_min: int = 0xFFFFFFFF,
    cargo_damage_pct: int = 0,
) -> bytes:
    return struct.pack(
        JOB_PACKET_FMT,
        JOB_MAGIC,
        VERSION,
        1 if active else 0,
        max(0, min(100, int(cargo_damage_pct))),
        0,
        max(0, int(income)),
        max(0, int(mass_kg)),
        max(0, int(planned_km)),
        max(0, int(remaining_km)),
        max(0, int(deadline_min)) & 0xFFFFFFFF,
        _cstr(cargo, 32),
        _cstr(source, 32),
        _cstr(dest, 32),
        _cstr(market, 16),
    )


def run_demo(sock: socket.socket, addr: tuple[str, int], hz: float,
             demo_popups: bool = False) -> None:
    print(f"[demo] streaming live telemetry to {addr[0]}:{addr[1]} at {hz:.0f} Hz (Ctrl+C to stop)")
    maneuvers = [
        (NAV_SLIGHT_RIGHT, "SLIGHT RIGHT"),
        (NAV_RIGHT, "RIGHT"),
        (NAV_SHARP_LEFT, "SHARP LEFT"),
        (NAV_STRAIGHT, "STRAIGHT"),
        (NAV_ROUNDABOUT_2, "ROUNDABOUT EXIT 2"),
        (NAV_ROUNDABOUT_3, "ROUNDABOUT EXIT 3"),
        (NAV_LEFT, "LEFT"),
    ]
    t0 = time.monotonic()
    last_job_send = -10.0
    interval = 1.0 / hz
    while True:
        t = time.monotonic() - t0
        if t - last_job_send >= 1.0:
            last_job_send = t
            rem_km = max(0, int(412 - t * 0.4))
            job_pkt = pack_job(
                active=True,
                cargo="ELECTRONICS",
                source="BERLIN / STOKES",
                dest="PRAGUE / TRADEAUX",
                market="FREIGHT",
                income=18450,
                mass_kg=18500,
                planned_km=660,
                remaining_km=rem_km,
                deadline_min=max(0, 520 - int(t * 2)),
                cargo_damage_pct=0,
            )
            sock.sendto(job_pkt, addr)
        speed = int(45 + 40 * (0.5 + 0.5 * math.sin(t * 0.45)))
        gear = max(1, min(12, 1 + speed // 8))
        rpm = int(950 + (speed % 8) * 140 + (t * 25) % 90)
        fuel = max(5, int(82 - (t * 0.15) % 75))
        game_min = int((14 * 60 + 25 + t * 2) % 1440)

        m_idx = int(t // 6) % len(maneuvers)
        nav_code, _ = maneuvers[m_idx]
        dist_m = int(max(50, 3000 - ((t % 6.0) / 6.0) * 2950))

        flags = TEL_FLAG_LIGHTS_LOW | TEL_FLAG_CRUISE_ON | TEL_FLAG_ACC_ON | TEL_FLAG_LANE_ASSIST
        if int(t * 2) % 2 == 0 and nav_code in (NAV_RIGHT, NAV_SLIGHT_RIGHT, NAV_SHARP_RIGHT):
            flags |= TEL_FLAG_BLINKER_RIGHT
        if int(t * 2) % 2 == 0 and nav_code in (NAV_LEFT, NAV_SLIGHT_LEFT, NAV_SHARP_LEFT):
            flags |= TEL_FLAG_BLINKER_LEFT
        if fuel <= 15:
            flags |= TEL_FLAG_WARNING
        if int(t) % 12 < 3:
            flags |= TEL_FLAG_LIGHTS_HIGH
        if int(t) % 15 < 3:
            flags |= TEL_FLAG_RETARDER

        ctx_action = ETS2_CTX_NONE
        if demo_popups:
            phase = int(t) % 18
            if 2 <= phase < 6:
                ctx_action = ETS2_CTX_REFUEL
            elif 8 <= phase < 12:
                ctx_action = ETS2_CTX_SLEEP
            elif 14 <= phase < 18:
                ctx_action = ETS2_CTX_SERVICE

        pkt = pack_telemetry(
            speed_kmh=speed,
            rpm=rpm,
            rpm_max=2500,
            gear=gear,
            fuel_pct=fuel,
            cruise_speed_kmh=85,
            game_time_min=game_min,
            eta_min=max(0, 185 - int(t)),
            rest_min=max(0, 340 - int(t)),
            avg_fuel_x10=314,
            flags=flags,
            trip_km=int(248 + t * 0.3),
            range_km=int(fuel * 14),
            nav_maneuver=nav_code,
            nav_dist_m=dist_m,
            truck_x=math.sin(t * 0.05) * 1000.0,
            truck_z=math.cos(t * 0.05) * 1000.0,
            heading_deg=(t * 10.0) % 360.0,
            context_action=ctx_action,
        )
        sock.sendto(pkt, addr)
        time.sleep(interval)


def run_shm(sock: socket.socket, addr: tuple[str, int], shm_path: str, hz: float) -> None:
    path = Path(shm_path)
    print(f"[shm] watching {path} -> {addr[0]}:{addr[1]} at {hz:.0f} Hz")
    print("[shm] note: install a Linux scs-sdk-plugin into ETS2's bin/linux_x64/plugins/")
    interval = 1.0 / hz
    while True:
        if not path.exists():
            time.sleep(1.0)
            continue
        # Basic placeholder hook — exact offsets depend on which scs-sdk-plugin version is installed.
        time.sleep(interval)


def main() -> int:
    ap = argparse.ArgumentParser(description="ETS2 Telemetry UDP connector for EuroTruckDash")
    ap.add_argument("--host", default="172.16.42.1", help="Phone IP (default: 172.16.42.1)")
    ap.add_argument("--port", type=int, default=DEFAULT_PORT, help="UDP port (default: 25555)")
    ap.add_argument("--hz", type=float, default=20.0, help="Send rate in Hz (default: 20)")
    ap.add_argument("--demo", action="store_true", help="Send animated demo telemetry")
    ap.add_argument("--demo-popups", action="store_true",
                    help="With --demo, cycle REFUEL/SLEEP/SERVICE popups")
    ap.add_argument("--shm", default="/dev/shm/SCSTelemetry", help="SCS shared memory path")
    args = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    addr = (args.host, args.port)
    try:
        if args.demo:
            run_demo(sock, addr, args.hz, demo_popups=args.demo_popups)
        else:
            run_shm(sock, addr, args.shm, args.hz)
    except KeyboardInterrupt:
        print("\nstopped.")
    finally:
        sock.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
