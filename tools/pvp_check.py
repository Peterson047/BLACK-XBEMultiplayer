#!/usr/bin/env python3
"""Validate native PvP log evidence, not simulated gameplay.
Usage: python3 tools/pvp_check.py HOST_LOG GUEST_LOG
"""
import re
import sys
from pathlib import Path

def check(host_path, guest_path):
    host = Path(host_path).read_text(errors="replace")
    guest = Path(guest_path).read_text(errors="replace")
    failures = []
    for side, data in (("host", host), ("guest", guest)):
        if "Caught signal" in data or "Segmentation fault" in data:
            failures.append(f"{side}: crash")
        samples = re.findall(r"pvp: arena .*npcs=(\d+).*body_live=(\d+)", data)
        if not any(n == "0" and b == "1" for n, b in samples):
            failures.append(f"{side}: no zero-NPC sample with live body")
        if any(n != "0" for n, _ in samples):
            failures.append(f"{side}: campaign NPC survived")
    for player in (0, 1):
        if not re.search(fr"pvp: shot shooter={player} .*result=hit", host):
            failures.append(f"player {player}: no confirmed native-shot damage")
        spawns = re.findall(fr"pvp: spawn result=applied id={player} point=(\d+) generation=(\d+)", host)
        if not spawns:
            failures.append(f"player {player}: no host spawn")
        if not any(int(generation) > 1 for _, generation in spawns):
            failures.append(f"player {player}: no respawn")
        if player == 1:
            received = set(re.findall(r"pvp: spawn result=received id=1 generation=(\d+)", guest))
            if any(generation not in received for _, generation in spawns):
                failures.append("guest did not apply every host spawn generation")
        if not re.search(fr"pvp: shot shooter={1-player} target={player} result=hit .*hp=0\.00", host):
            failures.append(f"player {player}: no elimination by opponent fire")
    if failures:
        raise RuntimeError("; ".join(failures))
    print("PvP native gate passed: both directions, elimination, respawn, guest delivery and zero NPCs")

if __name__ == "__main__":
    try:
        check(*sys.argv[1:])
    except (RuntimeError, TypeError) as exc:
        sys.exit(f"PVP CHECK FAILED: {exc}")
