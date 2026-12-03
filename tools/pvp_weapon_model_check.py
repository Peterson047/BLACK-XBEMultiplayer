#!/usr/bin/env python3
"""Verify native remote weapon lookup and attachment from paired PvP logs."""
import argparse
import re
from pathlib import Path

ARSENAL = {1, 3, 4, 5, 6, 9, 10, 12, 13, 15, 16}
PROBE = re.compile(r'arsenal what=ai_model id=(\d+) key=[0-9A-F]+/[0-9A-F]+ model=([0-9A-F]+)')
ATTACH = re.compile(r'body what=gun_model weapon_id=(\d+) expected=([0-9A-F]+) actual=([0-9A-F]+) result=(\w+)')


def check(paths, required):
    attached = set()
    for path in paths:
        text = Path(path).read_text(errors='replace')
        if 'Caught signal' in text:
            raise ValueError(f'{path}: native crash')
        banks = re.findall(r'weapon_bank result=registered path=(\S+) epoch=\d+ models=\d+ textures=\d+ memory=([0-9A-F]+)', text)
        if len({path for path, _ in banks}) != 3:
            raise ValueError(f'{path}: incomplete extra model banks')
        if any(not 0x80000000 <= int(memory, 16) < 0x84000000 for _, memory in banks):
            raise ValueError(f'{path}: bank is outside GPU-addressable physical memory')
        available = {int(weapon) for weapon, model in PROBE.findall(text) if int(model, 16)}
        if ARSENAL - available:
            raise ValueError(f'{path}: missing native model probes for {sorted(ARSENAL - available)}')
        rows = ATTACH.findall(text)
        if not rows:
            raise ValueError(f'{path}: no remote attachment confirmation')
        for weapon, expected, actual, result in rows:
            if result != 'matched' or not int(expected, 16) or expected != actual:
                raise ValueError(f'{path}: wrong/missing remote model: {weapon} {expected}/{actual} {result}')
            attached.add(int(weapon))
    if required - attached:
        raise ValueError(f'no native attachment for {sorted(required - attached)}')
    print(f'PvP weapon model gate passed: all 11 available on both peers; attachments {sorted(attached)}')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('host')
    parser.add_argument('guest')
    parser.add_argument('--require', default='', help='comma-separated wire IDs required across the two captures')
    args = parser.parse_args()
    try:
        required = {int(value) for value in args.require.split(',') if value}
        check([args.host, args.guest], required)
    except (ValueError, OSError) as error:
        parser.exit(1, f'PVP WEAPON MODEL CHECK FAILED: {error}\n')
