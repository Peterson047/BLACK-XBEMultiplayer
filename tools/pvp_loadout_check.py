#!/usr/bin/env python3
"""Check native spawn equipment handshakes and combat gating from paired logs."""
import argparse
import re
from pathlib import Path

ROW = re.compile(r"pvp: loadout result=(granted|equipped|confirmed) id=(\d+) generation=(\d+) request=(\d+) weapon=(\d+)")
SPAWN = re.compile(r"pvp: spawn result=applied id=(\d+).*generation=(\d+)")
HIT = re.compile(r"pvp: shot shooter=(\d+) target=(\d+) result=hit")


def check(host_path, guest_path, require_respawn=False):
    host = Path(host_path).read_text(errors="replace")
    guest = Path(guest_path).read_text(errors="replace")
    equipped = set()
    for owner, log in enumerate((host, guest)):
        for row in ROW.finditer(log):
            stage, *values = row.groups()
            key = tuple(map(int, values))
            if stage == "equipped" and key[0] == owner:
                equipped.add(key)
    granted, confirmed = set(), set()
    current = {}
    observed = set()
    hits = starts = 0
    for line in host.splitlines():
        if match := re.search(r"pvp: spawn result=(?:observed|accepted) id=(\d+) generation=(\d+)", line):
            observed.add(tuple(map(int, match.groups())))
        if match := SPAWN.search(line):
            player, generation = map(int, match.groups())
            current[player] = generation
        if match := ROW.search(line):
            stage, *values = match.groups()
            key = tuple(map(int, values))
            if stage == "granted":
                granted.add(key)
            elif stage == "confirmed":
                if key[0] == 1 and (key[0], key[1]) not in observed:
                    raise ValueError(f"equipment confirmation before observed guest spawn: {key}")
                if key not in granted or key not in equipped:
                    raise ValueError(f"confirmation without matching grant/native equip: {key}")
                confirmed.add(key)
        active = {(key[0], key[1]) for key in confirmed}
        if "pvp: match side=host" in line and " phase=1 " in line:
            if any((player, current.get(player)) not in active for player in (0, 1)):
                raise ValueError("countdown began before both equipment confirmations")
            starts += 1
        if match := HIT.search(line):
            for player in map(int, match.groups()):
                if (player, current.get(player)) not in active:
                    raise ValueError(f"damage before equipment confirmation: player {player}")
            hits += 1
    for player in (0, 1):
        owned = [key for key in confirmed if key[0] == player]
        if not owned:
            raise ValueError(f"player {player}: no confirmed native equipment")
        if require_respawn and len({key[1] for key in owned}) < 2:
            raise ValueError(f"player {player}: no equipment confirmation after respawn")
    if not starts:
        raise ValueError("no countdown after equipment selection")
    print(f"PvP loadout gate passed: {len(confirmed)} confirmed selections, {starts} countdowns, {hits} gated hits")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host")
    parser.add_argument("guest")
    parser.add_argument("--require-respawn", action="store_true")
    args = parser.parse_args()
    try:
        check(args.host, args.guest, args.require_respawn)
    except (ValueError, OSError) as error:
        parser.exit(1, f"PVP LOADOUT CHECK FAILED: {error}\n")


if __name__ == "__main__":
    main()
