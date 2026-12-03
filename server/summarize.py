#!/usr/bin/env python3
"""Summarize a dedicated server's logs: runs, players, matches, kills, errors, load.

    python3 server/summarize.py out/server-logs/<host>/server

Reads server-*.log (and .log.gz) and metrics-*.csv (and .csv.gz) and prints
Markdown. Only the standard library: it runs on the server as well.
"""
import collections
import csv
import datetime as dt
import gzip
import io
import re
import sys
from pathlib import Path

LINE = re.compile(r"^\[\s*([0-9.]+)\] \[(\w+)\] \[t[0-9a-f]+\] (.*)$")
JOIN = re.compile(r"NetworkManager: Client (\d+) \((.*?)\) joined(?: from (\S+))?( \(rejoin\))?")
LEAVE = re.compile(r"NetworkManager: Client (\d+) (left|timed out)(?:: (.*?), session (\d+) s)?")
KILL = re.compile(r"pvp: killfeed killer=(.*?) \((\d+)\) victim=(.*?) \((\d+)\) weapon=(.*?) headshot=(\d) match=(\d+)")
MATCH_END = re.compile(r"pvp: match side=host id=(\d+) phase=3 reason=(\d+) winner=(\d+) score=(\d+),(\d+)")
STATS = re.compile(r"NetworkManager: stats players=(\d+)")
CHAT = re.compile(r"NetworkManager: chat from=")


def open_text(path):
    raw = path.read_bytes()
    if path.suffix == ".gz":
        raw = gzip.decompress(raw)
    return io.StringIO(raw.decode("utf-8", errors="replace"))


def run_start(path):
    m = re.search(r"server-(\d{8})-(\d{6})", path.name)
    return dt.datetime.strptime(m.group(1) + m.group(2), "%Y%m%d%H%M%S") if m else None


def main(folder):
    folder = Path(folder)
    logs = sorted(folder.glob("server-*.log*"))
    if not logs:
        print(f"no server-*.log in {folder}")
        return 1

    kills = collections.Counter()
    deaths = collections.Counter()
    headshots = collections.Counter()
    weapons = collections.Counter()
    players = {}  # name -> {"joins", "addresses", "seconds", "timeouts"}
    errors = collections.Counter()
    matches = []
    runs = []
    chats = 0

    for path in logs:
        start = run_start(path)
        last_t, clean_exit, peak, joins = 0.0, False, 0, 0
        names = {}
        ended = set()  # the host logs a match's end more than once
        for raw in open_text(path):
            m = LINE.match(raw.rstrip("\n"))
            if not m:
                continue
            t, level, msg = float(m.group(1)), m.group(2), m.group(3)
            last_t = t
            if level == "error":
                errors[re.sub(r"[0-9A-Fa-f]{6,}|\d+", "#", msg)[:120]] += 1
            if msg.startswith("Exit ("):
                clean_exit = True
            if j := JOIN.search(msg):
                joins += 1
                slot, name = j.group(1), j.group(2)
                names[slot] = name
                p = players.setdefault(name, {"joins": 0, "addresses": set(), "seconds": 0, "timeouts": 0})
                p["joins"] += 1
                if j.group(3):
                    p["addresses"].add(j.group(3).split(":")[0])
            elif lv := LEAVE.search(msg):
                name = names.get(lv.group(1), f"slot {lv.group(1)}")
                p = players.setdefault(name, {"joins": 0, "addresses": set(), "seconds": 0, "timeouts": 0})
                if lv.group(2) == "timed out":
                    p["timeouts"] += 1
                if lv.group(4):
                    p["seconds"] += int(lv.group(4))
            elif k := KILL.search(msg):
                killer, victim = k.group(1), k.group(3)
                kills[killer] += 1
                deaths[victim] += 1
                weapons[k.group(5)] += 1
                if k.group(6) == "1":
                    headshots[killer] += 1
            elif (e := MATCH_END.search(msg)) and (key := (e.group(1), e.group(4), e.group(5))) not in ended:
                ended.add(key)
                matches.append((start + dt.timedelta(seconds=t) if start else None,
                                int(e.group(1)), int(e.group(4)), int(e.group(5)), int(e.group(3))))
            elif s := STATS.search(msg):
                peak = max(peak, int(s.group(1)))
            elif CHAT.search(msg):
                chats += 1
        runs.append((path.name, start, last_t, clean_exit, joins, peak))

    print(f"# Server log summary ({folder})\n")
    print("## Runs\n")
    print("| Log | Started (UTC) | Length | Joins | Peak players | Ended |")
    print("|---|---|---|---|---|---|")
    for name, start, length, clean, joins, peak in runs:
        started = start.strftime("%Y-%m-%d %H:%M") if start else "?"
        print(f"| {name} | {started} | {dt.timedelta(seconds=int(length))} | {joins} | {peak or '-'} | "
              f"{'exit' if clean else '**no Exit line** (stopped by systemd, killed or crashed)'} |")

    print("\n## Players\n")
    print("| Player | Joins | Time played | Timeouts | Addresses |")
    print("|---|---|---|---|---|")
    for name, p in sorted(players.items(), key=lambda kv: -kv[1]["seconds"]):
        print(f"| {name} | {p['joins']} | {dt.timedelta(seconds=p['seconds'])} | {p['timeouts']} | "
              f"{', '.join(sorted(p['addresses'])) or '-'} |")

    print("\n## Kills\n")
    print("| Player | Kills | Deaths | K/D | Headshots |")
    print("|---|---|---|---|---|")
    for name in sorted(set(kills) | set(deaths), key=lambda n: -kills[n]):
        kd = kills[name] / deaths[name] if deaths[name] else float(kills[name])
        print(f"| {name} | {kills[name]} | {deaths[name]} | {kd:.2f} | {headshots[name]} |")
    if weapons:
        print("\nWeapons: " + ", ".join(f"{w} {n}" for w, n in weapons.most_common()))

    print(f"\n## Matches ({len(matches)} finished)\n")
    for when, mid, black_ops, seventh_wave, winner in matches[-20:]:
        stamp = when.strftime("%Y-%m-%d %H:%M") if when else "?"
        print(f"- {stamp} match {mid}: Black Ops {black_ops} x {seventh_wave} Seventh Wave (winner {winner})")

    print(f"\nChat messages: {chats}")

    print("\n## Errors\n")
    if not errors:
        print("None.")
    for msg, n in errors.most_common(15):
        print(f"- {n}x `{msg}`")

    samples = []
    for path in sorted(folder.glob("metrics-*.csv*")):
        samples += list(csv.DictReader(open_text(path)))
    if samples:
        def column(key):
            return [float(r[key]) for r in samples if r.get(key) not in (None, "")]
        cpu, rss, load = column("game_cpu_pct"), column("game_rss_mb"), column("load1")
        print(f"\n## Load ({len(samples)} samples, one a minute)\n")
        if cpu:
            print(f"- Game CPU: average {sum(cpu) / len(cpu):.0f}%, peak {max(cpu):.0f}% (100% = one core)")
        if rss:
            print(f"- Game memory: peak {max(rss):.0f} MB")
        if load:
            print(f"- Load average: peak {max(load):.2f}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else "server/logs"))
