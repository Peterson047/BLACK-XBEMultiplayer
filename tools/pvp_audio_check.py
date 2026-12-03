#!/usr/bin/env python3
"""Check real paired PvP logs: native fire -> remote sample handles -> mixer voice.

Run with BLACK_PVP_AUDIO_AUDIT=1 BLACK_AUDIO_SPATIAL_TRACE=1 on both peers.
Each directory must contain host.log and guest.log; no synthetic audio is played.
"""
import argparse
import re
from pathlib import Path

ARSENAL = {1, 3, 4, 5, 6, 9, 10, 12, 13, 15, 16}


def inspect(path):
    data = path.read_text(errors='replace')
    if any(word in data for word in ('Caught signal', 'guest trap', 'audio_bank result=invalid',
                                      'audio_bank result=capacity', 'audio_bank result=allocation')):
        raise ValueError(f'{path}: crash or bank failure')
    if 'audio_bank result=loaded' not in data or 'coop: summary' not in data:
        raise ValueError(f'{path}: no completed session with loaded bank')
    catalogue = {int(w) for w, d in re.findall(r'audio what=catalogue weapon=(\d+) definition=([0-9A-F]+)', data)
                 if int(d, 16)}
    if catalogue != ARSENAL:
        raise ValueError(f'{path}: incomplete catalogue {sorted(catalogue)}')
    prepared, mixed, buffers = set(), set(), {}
    active = 0
    for line in data.splitlines():
        match = re.search(r'audio what=prepare weapon=(\d+).*samples=(\d+) expected=(\d+)', line)
        if match:
            active, resolved, expected = map(int, match.groups())
            buffers.clear()
            if not expected or resolved != expected:
                raise ValueError(f'{path}: unresolved samples for weapon {active}: {resolved}/{expected}')
            prepared.add(active)
        match = re.search(r'audio what=voice weapon=(\d+)(?: player=\d+)? buffer=([0-9A-F]+)', line)
        if match and int(match[1]) == active and int(match[2], 16):
            buffers[match[2]] = active
        match = re.search(r'audio: spatial voice=([0-9A-F]+).*emitter=1 .*gains=([0-9.,-]+)', line)
        if match and match[1] in buffers and any(float(g) > 0 for g in match[2].split(',')):
            mixed.add(buffers[match[1]])
    fired = set(map(int, re.findall(r'pvp: fire side=\w+ weapon=(\d+)', data)))
    return fired, prepared, mixed


def check(directories, required):
    coverage = {'host_hears_guest': set(), 'guest_hears_host': set()}
    for directory in directories:
        host, guest = (inspect(directory / f'{side}.log') for side in ('host', 'guest'))
        coverage['host_hears_guest'] |= guest[0] & host[1] & host[2]
        coverage['guest_hears_host'] |= host[0] & guest[1] & guest[2]
    covered = set.union(*coverage.values())
    if required - covered:
        raise ValueError(f'No native fire and remote mixer proof for weapons {sorted(required-covered)}')
    for direction, weapons in coverage.items():
        print(f'{direction}: {sorted(weapons)}')
    print(f'PVP AUDIO CHECK OK ({len(required)} required weapons; actual mixer evidence, human listening still required)')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directories', nargs='+', type=Path)
    parser.add_argument('--weapons', default=','.join(map(str, sorted(ARSENAL))))
    args = parser.parse_args()
    try:
        required = set(map(int, args.weapons.split(',')))
        if not required or required - ARSENAL:
            raise ValueError('Unknown or empty arsenal selection')
        check(args.directories, required)
    except (OSError, ValueError) as error:
        parser.exit(1, f'PVP AUDIO CHECK FAILED: {error}\n')
