"""Summarize actual browser console captures; optionally prepare a local cache manifest."""
import argparse
import json
import statistics
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('direct', type=Path)
parser.add_argument('--cached', type=Path)
parser.add_argument('--manifest', type=Path)
parser.add_argument('--guard-blocks', type=int, default=0)
args = parser.parse_args()
if not 0 <= args.guard_blocks <= 256:
    parser.error('guard-blocks must be between 0 and 256')


def load(path):
    rows = [json.loads(line) for line in path.read_text().splitlines()]
    values = [r['value'] for r in rows if isinstance(r.get('value'), str)]
    meta = next(json.loads(v.removeprefix('[BLACK-IO-FILE] ')) for v in values if v.startswith('[BLACK-IO-FILE] '))
    records = [json.loads(v.removeprefix('[BLACK-IO] ')) for v in values if v.startswith('[BLACK-IO] ')]
    if not records or records[-1]['elapsedMs'] < 90000:
        raise ValueError(f'{path}: incomplete 90-second observation')
    return meta, records


def summarize(records):
    # One fixed post-boot window; ensure the mission is visible in both screenshots.
    selected = [r for r in records if 45000 <= r['elapsedMs'] <= 90000]
    frames = sorted(t for r in selected for t in r['frameMs'])
    if not frames:
        raise ValueError('No presented frames in comparison window')
    return dict(intervals=len(selected), frames=len(frames),
                fps=len(frames)/(sum(frames)/1000), medianFrameMs=statistics.median(frames),
                p95FrameMs=frames[int((len(frames)-1)*.95)],
                **{key: sum(r[key] for r in selected) for key in ['reads','bytes','ioMs','hits','misses']},
                maxReadMs=max(r['maxReadMs'] for r in selected))


meta, direct = load(args.direct)
if args.manifest:
    blocks = {b+d for r in direct for b in r['blocks']
              for d in range(-args.guard_blocks, args.guard_blocks+1)
              if 0 <= (b+d)*meta['blockSize'] < meta['size']}
    if len(blocks)*meta['blockSize'] > 512*1024*1024:
        raise ValueError('Manifest exceeds the 512 MiB diagnostic cache limit')
    args.manifest.write_text(json.dumps({**meta, 'blocks': sorted(blocks)}))
result = {'direct': summarize(direct)}
if args.cached:
    cached_meta, cached = load(args.cached)
    if any(meta[k] != cached_meta[k] for k in ['name','size','lastModified','blockSize']):
        raise ValueError('The two trials used different files')
    result['cached'] = summarize(cached)
print(json.dumps(result, indent=2))
