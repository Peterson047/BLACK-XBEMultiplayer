#!/usr/bin/env python3
"""Compare native local/remote rigs captured on the same machine (shared monotonic clock)."""
import argparse
import math
import re
import statistics
from pathlib import Path

ROW = re.compile(r"pvp: rig side=(host|guest) player=(\d) life=(\d+) source=(local|remote) ms=(\d+) crouch=(\d) pitch=([-\d.]+) feet=(\S+)(?: speed=([\d.]+) reload=(\d))? bones=(\S+)")
GROUPS = {"head": (14,15,18), "torso": (1,5,11), "arms": (19,20,21,22,23,24), "legs": (3,4,6,7,9,10,12,13)}

def read(path):
    rows=[]
    for match in ROW.finditer(Path(path).read_text(errors="replace")):
        side,player,life,source,ms,crouch,pitch,feet,speed,reload,bones=match.groups()
        points=[tuple(map(float,p.split(','))) for p in bones.rstrip(';').split(';')]
        if len(points)!=25 or any(len(p)!=3 or not all(map(math.isfinite,p)) for p in points):
            raise ValueError("invalid bone sample")
        rows.append(dict(side=side,player=int(player),life=int(life),source=source,ms=int(ms),crouch=int(crouch),pitch=float(pitch),feet=tuple(map(float,feet.split(','))),bones=points,speed=float(speed or 0),reload=int(reload or 0)))
    return rows

def report(paths, moving=False):
    rows=[row for path in paths for row in read(path)]
    comparisons={}
    for local in (r for r in rows if r['source']=='local' and (not moving or .5<=r['speed']<=10)):
        candidates=[r for r in rows if r['source']=='remote' and r['side']!=local['side'] and
                    r['player']==local['player'] and r['life']==local['life'] and r['crouch']==local['crouch'] and r['reload']==local['reload'] and
                    (not moving or .5<=r['speed']<=10) and
                    abs(r['ms']-local['ms'])<=200 and abs(r['pitch']-local['pitch'])<=.08 and
                    math.dist(r['feet'],local['feet'])<=.2]
        if not candidates: continue
        remote=min(candidates,key=lambda r:abs(r['ms']-local['ms']))
        key=(local['player'],local['crouch'])
        for group,ids in GROUPS.items():
            # Per-pair mean endpoint distance; percentiles then summarize matched snapshots.
            error=statistics.mean(math.dist(local['bones'][i],remote['bones'][i]) for i in ids)
            comparisons.setdefault((key,group),[]).append(error)
    if not comparisons: raise ValueError("no comparable samples; use same-machine captures with overlapping pose/time")
    print("player crouch region pairs median_m p95_m")
    for ((player,crouch),group),values in sorted(comparisons.items()):
        ordered=sorted(values)
        p95=ordered[min(len(ordered)-1,math.ceil(len(ordered)*.95)-1)]
        print(f"{player:6} {crouch:6} {group:6} {len(values):5} {statistics.median(values):8.4f} {p95:7.4f}")

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('logs',nargs='+')
    parser.add_argument('--moving',action='store_true',help='only pairs moving at 0.5–10 m/s')
    args=parser.parse_args()
    try:report(args.logs,args.moving)
    except (ValueError,OSError) as exc:parser.exit(1,f'PVP RIG REPORT FAILED: {exc}\n')
