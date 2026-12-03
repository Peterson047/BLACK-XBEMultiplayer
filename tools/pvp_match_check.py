#!/usr/bin/env python3
"""Check native match lifecycle logs. Usage: pvp_match_check.py HOST GUEST [minimum-completed=3]."""
import re
import sys
from pathlib import Path

PATTERN = re.compile(
    r"pvp: match side=(host|guest) id=(\d+) phase=(\d+) reason=(\d+) "
    r"winner=(\d+) score=(-?\d+),(-?\d+) ready=(\d+) remaining=(\d+)")

def check(host_path, guest_path, minimum=3):
    records = {}
    for side, path in (("host", host_path), ("guest", guest_path)):
        data = Path(path).read_text(errors="replace")
        if "Caught signal" in data or "Segmentation fault" in data:
            raise ValueError(f"{side}: crash recorded")
        if side == "host":
            active_id, active_phase = 0, 0
            for line in data.splitlines():
                state = PATTERN.search(line)
                if state:
                    active_id, active_phase = int(state[2]), int(state[3])
                if "pvp: shot" in line and "result=hit" in line:
                    shot_id = re.search(r"match=(\d+)", line)
                    if active_phase != 2 or (shot_id and int(shot_id[1]) != active_id):
                        raise ValueError("host: hit outside the active match")
        by_id = {}
        for match in PATTERN.finditer(data):
            who, ident, phase, reason, winner, a, b, ready, remaining = match.groups()
            if who != side:
                continue
            ident, phase, reason, winner, a, b, ready, remaining = map(
                int, (ident, phase, reason, winner, a, b, ready, remaining))
            rows = by_id.setdefault(ident, [])
            if rows and phase < rows[-1][0]:
                raise ValueError(f"{side}: phase regressed for match {ident}")
            row = (phase, reason, winner, a, b, ready, remaining)
            if phase in (0, 1) and (a or b):
                raise ValueError(f"{side}: score not reset for match {ident}")
            if phase == 3 and any(old[0] == 3 and old[1:5] != row[1:5] for old in rows):
                raise ValueError(f"{side}: result changed for match {ident}")
            rows.append(row)
        records[side] = by_id
    complete = []
    for ident, host_rows in records["host"].items():
        if not any(row[0] == 3 for row in host_rows):
            continue  # capture may end during the final match
        guest_rows = records["guest"].get(ident, [])
        for side, rows in (("host", host_rows), ("guest", guest_rows)):
            if not {0, 1, 2, 3}.issubset({row[0] for row in rows}):
                raise ValueError(f"{side}: incomplete lifecycle for match {ident}")
        a = next(row[1:5] for row in host_rows if row[0] == 3)
        b = next(row[1:5] for row in guest_rows if row[0] == 3)
        if a != b:
            raise ValueError(f"different results for match {ident}: {a} / {b}")
        if ident + 1 in records["host"] and not any(row[0] == 3 and row[5] == 3 for row in host_rows):
            raise ValueError(f"match {ident}: rematch without both ready")
        complete.append(ident)
    if len(complete) < int(minimum):
        raise ValueError(f"need {minimum} completed matches, found {len(complete)}")
    print(f"PvP match gate passed: {len(complete)} complete matches, matching results, reset and rematch consent")

if __name__ == "__main__":
    try:
        check(*sys.argv[1:])
    except (ValueError, TypeError, OSError) as exc:
        sys.exit(f"PVP MATCH CHECK FAILED: {exc}")
