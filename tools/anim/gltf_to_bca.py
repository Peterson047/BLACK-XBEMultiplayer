#!/usr/bin/env python3
"""Turn the clips of a glTF (.gltf or .glb) into the clip file of the pose layer.

The pose layer (src/game/coop_pose.cpp) drives the 25 bones of the soldier's
skeleton from clips made for any humanoid skeleton. This tool does the part of
the retarget that only needs the source: for each bone of the soldier a map
names the source bone that drives it, and the file keeps

  - the direction of each driving bone at rest (to the bone that drives the
    soldier's child, src/game/coop_anim_pure.h kDirChild), in the frame of the
    actor (front +z, up +y, the right hand on -x, as glTF);
  - per frame, the turn of each driving bone away from its rest, in the world;
  - per frame, the height of the hips over their height at rest;
  - per clip, the hips' travel over the clip over their height at rest (the
    stride), so the runtime can play a walk at the speed it moves at.

The soldier's side (its bind pose, its proportions) is read from the game's
memory at run time; nothing of the game is in the file. Swapping the source of
the clips is running this tool on another glTF with another map.

Only the standard library. Usage:

  tools/anim/gltf_to_bca.py --map tools/anim/maps/humanoid_basic.json \\
      -o assets/anim/body.bca in.gltf [more.glb ...]

The file (little endian), BCA1:
  char magic[4] = "BCA1"; u32 bones (25); u32 clips;
  u8 mapped[25]; u8 has_dir[25]; f32 dir[25][3];
  per clip: char name[32]; f32 duration; f32 stride_ratio; u8 loop; u8 pad[3];
            u32 frames; frames x (f32 quat[25][4] (x, y, z, w); f32 hip_ratio)
"""

import argparse
import base64
import json
import math
import os
import struct
import sys

BONES = 25
# src/game/coop_anim_pure.h kDirChild
DIR_CHILD = [-1, 5, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, -1, -1, 15, 18, 19, 20, -1, 21, 22, 23, 24, -1, -1]
FPS = 30.0

# ---------------------------------------------------------------- math
# quaternions (x, y, z, w), column convention, a * b = a after b


def qmul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by,
            aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw,
            aw * bw - ax * bx - ay * by - az * bz)


def qconj(q):
    return (-q[0], -q[1], -q[2], q[3])


def qnorm(q):
    n = math.sqrt(sum(c * c for c in q))
    return tuple(c / n for c in q) if n > 1e-12 else (0.0, 0.0, 0.0, 1.0)


def qrot(q, v):
    p = qmul(qmul(q, (v[0], v[1], v[2], 0.0)), qconj(q))
    return (p[0], p[1], p[2])


def qslerp(a, b, t):
    d = sum(x * y for x, y in zip(a, b))
    if d < 0:
        b = tuple(-c for c in b)
        d = -d
    if d > 0.9995:
        return qnorm(tuple(x + (y - x) * t for x, y in zip(a, b)))
    th = math.acos(min(1.0, d))
    s = math.sin(th)
    wa = math.sin((1 - t) * th) / s
    wb = math.sin(t * th) / s
    return tuple(wa * x + wb * y for x, y in zip(a, b))


def qyaw(degrees):
    h = math.radians(degrees) / 2
    return (0.0, math.sin(h), 0.0, math.cos(h))


def qfrom_matrix(m):
    """m: column major 4x4 (glTF), only its rotation (scale divided out)."""
    cols = [m[0:3], m[4:7], m[8:11]]
    scale = [math.sqrt(sum(c * c for c in col)) or 1.0 for col in cols]
    r = [[cols[j][i] / scale[j] for j in range(3)] for i in range(3)]  # r[row][col]
    tr = r[0][0] + r[1][1] + r[2][2]
    if tr > 0:
        s = math.sqrt(tr + 1.0) * 2
        q = ((r[2][1] - r[1][2]) / s, (r[0][2] - r[2][0]) / s, (r[1][0] - r[0][1]) / s, 0.25 * s)
    elif r[0][0] > r[1][1] and r[0][0] > r[2][2]:
        s = math.sqrt(1.0 + r[0][0] - r[1][1] - r[2][2]) * 2
        q = (0.25 * s, (r[0][1] + r[1][0]) / s, (r[0][2] + r[2][0]) / s, (r[2][1] - r[1][2]) / s)
    elif r[1][1] > r[2][2]:
        s = math.sqrt(1.0 + r[1][1] - r[0][0] - r[2][2]) * 2
        q = ((r[0][1] + r[1][0]) / s, 0.25 * s, (r[1][2] + r[2][1]) / s, (r[0][2] - r[2][0]) / s)
    else:
        s = math.sqrt(1.0 + r[2][2] - r[0][0] - r[1][1]) * 2
        q = ((r[0][2] + r[2][0]) / s, (r[1][2] + r[2][1]) / s, 0.25 * s, (r[1][0] - r[0][1]) / s)
    return qnorm(q), (m[12], m[13], m[14]), tuple(scale)

# ---------------------------------------------------------------- glTF


class Gltf:
    def __init__(self, path):
        self.dir = os.path.dirname(os.path.abspath(path))
        with open(path, 'rb') as f:
            data = f.read()
        self.bin = None
        if data[:4] == b'glTF':
            _, _, length = struct.unpack_from('<III', data, 0)
            at = 12
            while at < length:
                size, kind = struct.unpack_from('<II', data, at)
                chunk = data[at + 8:at + 8 + size]
                if kind == 0x4E4F534A:
                    self.doc = json.loads(chunk.decode('utf-8'))
                elif kind == 0x004E4942:
                    self.bin = chunk
                at += 8 + size
        else:
            self.doc = json.loads(data.decode('utf-8'))
        self.buffers = []
        for i, b in enumerate(self.doc.get('buffers', [])):
            uri = b.get('uri')
            if uri is None:
                self.buffers.append(self.bin)
            elif uri.startswith('data:'):
                self.buffers.append(base64.b64decode(uri.split(',', 1)[1]))
            else:
                with open(os.path.join(self.dir, uri), 'rb') as f:
                    self.buffers.append(f.read())

    def accessor(self, index):
        acc = self.doc['accessors'][index]
        count = acc['count']
        width = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}[acc['type']]
        kind = acc['componentType']
        fmt, size = {5126: ('f', 4), 5120: ('b', 1), 5121: ('B', 1), 5122: ('h', 2), 5123: ('H', 2), 5125: ('I', 4)}[kind]
        view = self.doc['bufferViews'][acc['bufferView']]
        buf = self.buffers[view['buffer']]
        base = view.get('byteOffset', 0) + acc.get('byteOffset', 0)
        stride = view.get('byteStride') or width * size
        out = []
        for i in range(count):
            vals = struct.unpack_from('<' + fmt * width, buf, base + i * stride)
            if kind != 5126 and acc.get('normalized'):
                top = {5120: 127.0, 5121: 255.0, 5122: 32767.0, 5123: 65535.0}[kind]
                vals = tuple(max(v / top, -1.0) for v in vals)
            out.append(vals)
        return out


class Skeleton:
    """The node tree of a glTF with its rest TRS, and a pose of it."""

    def __init__(self, g):
        self.g = g
        nodes = g.doc['nodes']
        self.names = [n.get('name', 'node%d' % i) for i, n in enumerate(nodes)]
        self.parent = [-1] * len(nodes)
        for i, n in enumerate(nodes):
            for c in n.get('children', []):
                self.parent[c] = i
        self.rest = []
        for n in nodes:
            if 'matrix' in n:
                r, t, s = qfrom_matrix(n['matrix'])
                self.rest.append((t, r, s))
            else:
                self.rest.append((tuple(n.get('translation', (0, 0, 0))),
                                  tuple(n.get('rotation', (0, 0, 0, 1))),
                                  tuple(n.get('scale', (1, 1, 1)))))
        # parents before children
        self.order = []
        seen = set()

        def visit(i):
            if i in seen:
                return
            if self.parent[i] >= 0:
                visit(self.parent[i])
            seen.add(i)
            self.order.append(i)
        for i in range(len(nodes)):
            visit(i)

    def world(self, local):
        """local: list of (t, r, s). Returns the world turns and places."""
        rot = [None] * len(local)
        pos = [None] * len(local)
        scl = [None] * len(local)
        for i in self.order:
            t, r, s = local[i]
            p = self.parent[i]
            if p < 0:
                rot[i], pos[i], scl[i] = qnorm(r), t, s
            else:
                scaled = (t[0] * scl[p][0], t[1] * scl[p][1], t[2] * scl[p][2])
                off = qrot(rot[p], scaled)
                pos[i] = (pos[p][0] + off[0], pos[p][1] + off[1], pos[p][2] + off[2])
                rot[i] = qnorm(qmul(rot[p], r))
                scl[i] = (scl[p][0] * s[0], scl[p][1] * s[1], scl[p][2] * s[2])
        return rot, pos


def sample(times, values, path, t, interp):
    if t <= times[0]:
        i, f = 0, 0.0
    elif t >= times[-1]:
        i, f = len(times) - 1, 0.0
    else:
        lo, hi = 0, len(times) - 1
        while hi - lo > 1:
            mid = (lo + hi) // 2
            if times[mid] <= t:
                lo = mid
            else:
                hi = mid
        i, f = lo, (t - times[lo]) / (times[hi] - times[lo])
    if interp == 'CUBICSPLINE':  # the value is the middle of each triple
        values = values[1::3]
    a = values[i]
    if f == 0.0 or interp == 'STEP' or i + 1 >= len(values):
        return tuple(a)
    b = values[i + 1]
    if path == 'rotation':
        return qslerp(tuple(a), tuple(b), f)
    return tuple(x + (y - x) * f for x, y in zip(a, b))

# ---------------------------------------------------------------- the clips


def find_node(skel, name):
    if name in skel.names:
        return skel.names.index(name)
    for i, n in enumerate(skel.names):  # 'mixamorig:Hips', 'Armature|Hips'...
        if n.split(':')[-1].split('|')[-1] == name:
            return i
    return -1


def convert(paths, mapping, rename):
    yaw = qyaw(mapping.get('yaw_degrees', 0.0))
    clips = []
    rest_out = None
    for path in paths:
        g = Gltf(path)
        skel = Skeleton(g)
        src = [-1] * BONES
        for name, bone in mapping['bones'].items():
            node = find_node(skel, name)
            if node < 0:
                print('  %s: no bone %s in %s' % (os.path.basename(path), name, path), file=sys.stderr)
                continue
            src[int(bone)] = node
        hips = find_node(skel, mapping['hips'])
        if hips < 0:
            sys.exit('%s: no hips bone %s' % (path, mapping['hips']))
        rest_rot, rest_pos = skel.world(skel.rest)
        hip_rest = rest_pos[hips][1]
        if hip_rest <= 1e-4:
            sys.exit('%s: the hips are on the floor at rest (y=%f)' % (path, hip_rest))

        mapped = [1 if src[b] >= 0 else 0 for b in range(BONES)]
        has_dir = [0] * BONES
        dirs = [(0.0, 0.0, 0.0)] * BONES
        for b in range(BONES):
            c = DIR_CHILD[b]
            if src[b] >= 0 and c >= 0 and src[c] >= 0:
                d = tuple(rest_pos[src[c]][k] - rest_pos[src[b]][k] for k in range(3))
                if math.sqrt(sum(x * x for x in d)) > 1e-5:
                    has_dir[b] = 1
                    dirs[b] = qrot(yaw, d)
        rest = (mapped, has_dir, dirs)
        if rest_out is None:
            rest_out = rest
        elif rest_out[0] != mapped:
            print('  %s: a different set of bones than the first file; the first one is kept' % path, file=sys.stderr)

        for anim in g.doc.get('animations', []):
            name = anim.get('name', 'clip%d' % len(clips))
            name = rename.get(name, name)
            tracks = []
            duration = 0.0
            for ch in anim['channels']:
                target = ch['target']
                if 'node' not in target or target['path'] not in ('translation', 'rotation', 'scale'):
                    continue
                smp = anim['samplers'][ch['sampler']]
                times = [v[0] for v in g.accessor(smp['input'])]
                values = g.accessor(smp['output'])
                duration = max(duration, times[-1])
                tracks.append((target['node'], target['path'], times, values, smp.get('interpolation', 'LINEAR')))
            if duration <= 0.0:
                continue
            frames = max(2, int(round(duration * FPS)) + 1)
            out = []
            hips_first = hips_last = None
            feet = [find_node(skel, n) for n in mapping.get('feet', [])]
            feet = [f for f in feet if f >= 0]
            foot_y = [[] for _ in feet]     # the height of each foot, per frame
            foot_rel = [[] for _ in feet]   # each foot from the hips, per frame
            for f in range(frames):
                t = duration * f / (frames - 1)
                local = list(skel.rest)
                for node, what, times, values, interp in tracks:
                    tr, r, s = local[node]
                    v = sample(times, values, what, t, interp)
                    if what == 'translation':
                        tr = v
                    elif what == 'rotation':
                        r = qnorm(v)
                    else:
                        s = v
                    local[node] = (tr, r, s)
                rot, pos = skel.world(local)
                quats = []
                for b in range(BONES):
                    if src[b] < 0:
                        quats.append((0.0, 0.0, 0.0, 1.0))
                        continue
                    d = qmul(rot[src[b]], qconj(rest_rot[src[b]]))
                    quats.append(qnorm(qmul(qmul(yaw, d), qconj(yaw))))
                out.append((quats, pos[hips][1] / hip_rest))
                if f == 0:
                    hips_first = pos[hips]
                hips_last = pos[hips]
                for k, n in enumerate(feet):
                    foot_y[k].append(pos[n][1])
                    foot_rel[k].append(tuple(pos[n][j] - pos[hips][j] for j in range(3)))
            # A loop made in place (the hips do not travel): its speed is the
            # planted foot's, which slides back past the hips as fast as the
            # body would go forward. A foot counts as planted while it is in
            # the lowest 15% of its rise and moving back; the median of those.
            # A run has few such frames and the estimate is rough: the map
            # can give the speed of a clip outright ("speeds", source units a
            # second), which wins.
            travel_in_place = 0.0
            speeds = []
            dt = duration / (frames - 1)
            for foot_index in range(len(feet)):
                ys = [foot_y[foot_index][f] for f in range(frames)]
                floor = min(ys)
                for f in range(frames - 1):
                    contact = floor + 0.15 * (max(ys) - floor)
                    if ys[f] > contact or ys[f + 1] > contact:
                        continue
                    dz = foot_rel[foot_index][f + 1][2] - foot_rel[foot_index][f][2]
                    dx = foot_rel[foot_index][f + 1][0] - foot_rel[foot_index][f][0]
                    if dz < 0:
                        speeds.append(math.hypot(dx, dz) / dt)
            if speeds:
                speeds.sort()
                travel_in_place = speeds[len(speeds) // 2] * duration
            travel = math.hypot(hips_last[0] - hips_first[0], hips_last[2] - hips_first[2])
            if travel < 0.05 * hip_rest and travel_in_place > 0.1 * hip_rest:
                travel = travel_in_place
            if name in mapping.get('speeds', {}):
                travel = float(mapping['speeds'][name]) * duration
            loop = 1 if name.lower() not in mapping.get('once', []) else 0
            clips.append((name, duration, travel / hip_rest, loop, out))
            print('  %-24s %5.2f s  %3d frames  stride %.2f hips' % (name, duration, frames, travel / hip_rest))
    return rest_out, clips


def write(path, rest, clips):
    mapped, has_dir, dirs = rest
    with open(path, 'wb') as f:
        f.write(b'BCA1')
        f.write(struct.pack('<II', BONES, len(clips)))
        f.write(bytes(mapped))
        f.write(bytes(has_dir))
        for d in dirs:
            f.write(struct.pack('<3f', *d))
        for name, duration, stride, loop, frames in clips:
            f.write(name.encode('utf-8')[:31].ljust(32, b'\0'))
            f.write(struct.pack('<ffB3xI', duration, stride, loop, len(frames)))
            for quats, hip in frames:
                for q in quats:
                    f.write(struct.pack('<4f', *q))
                f.write(struct.pack('<f', hip))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--map', required=True, help='the json map: source bone name -> soldier bone')
    ap.add_argument('-o', '--out', required=True)
    ap.add_argument('--rename', action='append', default=[], help='old=new, a clip name')
    ap.add_argument('inputs', nargs='+')
    args = ap.parse_args()
    with open(args.map) as f:
        mapping = json.load(f)
    rename = dict(r.split('=', 1) for r in args.rename)
    rest, clips = convert(args.inputs, mapping, rename)
    if not clips:
        sys.exit('no clips')
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    write(args.out, rest, clips)
    print('%d clips -> %s (%d of %d bones driven)' % (len(clips), args.out, sum(rest[0]), BONES))


if __name__ == '__main__':
    main()
