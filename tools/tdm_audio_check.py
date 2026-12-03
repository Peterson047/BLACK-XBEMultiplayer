#!/usr/bin/env python3
"""Check the remote audio of an N-player TDM session: every instance must hear every other player.

Run the session with BLACK_PVP_AUDIO_AUDIT=1 BLACK_AUDIO_SPATIAL_TRACE=1 on every
instance and give this checker the directory with one log per instance.

The proof is the same the mixer gives: a context per remote player, a voice that
carries it, and a spatialized voice with a positive gain. The native pools are
read too: a session that ran out of records or of channels is a failure, not a
missing sound.

    python3 tools/tdm_audio_check.py out/tdm-sessions/4p-20261031-120000
"""
import argparse
import re
from pathlib import Path

PREPARE = re.compile(r'audio what=prepare weapon=(\d+) player=(\d+) context=([0-9A-F]+)')
VOICE = re.compile(r'audio what=voice weapon=(\d+) player=(\d+) buffer=([0-9A-F]+)')
SPATIAL = re.compile(r'audio: spatial voice=([0-9A-F]+).*emitter=1 player=(\d+) .*gains=([0-9.,-]+)')
POOL = re.compile(r'audio what=pool result=(\w+) player=(\d+) records=(\d+) used=(\d+) channels=(\d+) busy=(\d+)')
JOINED = re.compile(r'NetworkManager: Joined as player ID (\d+)')


def local_id(data):
    """The id of the instance: the guest that joined, the host that started the server."""
    match = JOINED.search(data)
    return int(match[1]) if match else 0


def inspect(path):
    data = path.read_text(errors='replace')
    if 'audio_bank result=loaded' not in data:
        raise ValueError(f'{path}: the remote audio bank did not load')
    if any(word in data for word in ('audio_bank result=invalid', 'audio_bank result=capacity',
                                      'audio_bank result=allocation', 'audio_bank result=invalid_size')):
        raise ValueError(f'{path}: the remote audio bank failed')
    contexts, voices, owners = set(), set(), {}
    spatial = set()
    for line in data.splitlines():
        match = PREPARE.search(line)
        if match:
            contexts.add(int(match[2]))
            continue
        match = VOICE.search(line)
        if match:
            player, buffer = int(match[2]), match[3]
            voices.add(player)
            owners[buffer] = player
            continue
        match = SPATIAL.search(line)
        if match and any(float(gain) > 0 for gain in match[3].split(',')):
            # the mixer reuses one buffer for every shooter: the owner of the
            # emitter is what tells whose shot the voice carries
            spatial.add(int(match[2]))
            continue
        match = POOL.search(line)
        if match and match[1] == 'exhausted':
            raise ValueError(f'{path}: the native record pool ran out for player {match[2]}')
    heard = spatial
    return local_id(data), contexts, voices, heard


def check(directory):
    logs = sorted(p for p in directory.glob('*.log') if p.stat().st_size)
    if len(logs) < 2:
        raise ValueError(f'{directory}: expected one log per instance, found {len(logs)}')
    reports = {path.stem: inspect(path) for path in logs}
    players = set()
    for _, contexts, _, _ in reports.values():
        players |= contexts
    if len(players) < len(reports):
        raise ValueError(f'{directory}: the players of the session are not known ({sorted(players)})')
    for name, (local, contexts, voices, heard) in sorted(reports.items()):
        expected = players - {local}
        missing_context = expected - contexts
        missing_voice = expected - voices
        missing_sound = expected - heard
        if missing_context or missing_voice or missing_sound:
            raise ValueError(
                f'{name} (player {local}) misses {sorted(missing_context)} in the context, '
                f'{sorted(missing_voice)} in the voice and {sorted(missing_sound)} in the mixer')
        print(f'{name} (player {local}) hears {sorted(expected)}')
    print(f'TDM AUDIO CHECK OK ({len(reports)} instances, {len(players)} players, every one hears every other)')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    args = parser.parse_args()
    try:
        check(args.directory)
    except (OSError, ValueError) as error:
        parser.exit(1, f'TDM AUDIO CHECK FAILED: {error}\n')
