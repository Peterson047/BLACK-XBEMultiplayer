#!/usr/bin/env python3
"""Turn the skeleton and the animation of binary FBX files into a glTF.

Written from the public descriptions of the binary FBX layout, with only the
standard library, so a pack shipped as FBX can go through tools/anim/
gltf_to_bca.py without Blender. Only what the pose layer needs is read: the
bones (Model nodes) with their local transforms, and the animation curves of
their translation and rotation. Meshes, skins and materials are skipped.

  tools/anim/fbx_to_gltf.py -o out.gltf a.fbx [b.fbx ...]

Every input file adds its takes as animations named after the file (or the
take, with --take-names). The skeleton is the first file's; the other files
must animate bones of the same names. --dump prints a file's tree instead.

The transform of an FBX node (column vectors, applied right to left):
  T * Roff * Rp * Rpre * R * Rpost^-1 * Rp^-1 * Soff * Sp * S * Sp^-1
The pivots and offsets are read and folded in; R is the Euler rotation in the
node's rotation order, degrees. The file's axis system (GlobalSettings) and
unit scale are turned into glTF's (+Y up, metres) by a root node.
"""

import argparse
import json
import math
import os
import struct
import sys
import zlib

TICKS = 46186158000.0  # FBX time units in a second
FPS = 30.0

# ---------------------------------------------------------------- the binary layout


class Node:
    __slots__ = ('name', 'props', 'children')

    def __init__(self, name, props, children):
        self.name, self.props, self.children = name, props, children

    def find(self, name):
        for c in self.children:
            if c.name == name:
                return c
        return None

    def all(self, name):
        return [c for c in self.children if c.name == name]


def read_fbx(path):
    with open(path, 'rb') as f:
        data = f.read()
    if not data.startswith(b'Kaydara FBX Binary'):
        sys.exit('%s: not a binary FBX' % path)
    version = struct.unpack_from('<I', data, 23)[0]
    wide = version >= 7500
    head = 25 if wide else 13

    def prop(at):
        t = chr(data[at])
        at += 1
        if t in 'YCIFDL':
            fmt, size = {'Y': ('<h', 2), 'C': ('<?', 1), 'I': ('<i', 4), 'F': ('<f', 4),
                         'D': ('<d', 8), 'L': ('<q', 8)}[t]
            return struct.unpack_from(fmt, data, at)[0], at + size
        if t in 'fdlib':
            count, encoding, length = struct.unpack_from('<III', data, at)
            at += 12
            raw = data[at:at + length]
            at += length
            if encoding == 1:
                raw = zlib.decompress(raw)
            fmt = {'f': 'f', 'd': 'd', 'l': 'q', 'i': 'i', 'b': '?'}[t]
            return list(struct.unpack('<%d%s' % (count, fmt), raw[:count * struct.calcsize(fmt)])), at
        if t in 'SR':
            length = struct.unpack_from('<I', data, at)[0]
            at += 4
            raw = data[at:at + length]
            return (raw.decode('utf-8', 'replace') if t == 'S' else raw), at + length
        raise ValueError('%s: property type %r at %d' % (path, t, at - 1))

    def node(at):
        if wide:
            end, count, _, name_len = struct.unpack_from('<QQQB', data, at)
            at += 25
        else:
            end, count, _, name_len = struct.unpack_from('<IIIB', data, at)
            at += 13
        if end == 0:
            return None, at
        name = data[at:at + name_len].decode('ascii', 'replace')
        at += name_len
        props = []
        for _ in range(count):
            v, at = prop(at)
            props.append(v)
        children = []
        while at < end:
            child, at = node(at)
            if child is None:
                break
            children.append(child)
        return Node(name, props, children), end

    top = []
    at = 27
    while at < len(data) - head:
        n, at = node(at)
        if n is None:
            break
        top.append(n)
    return Node('', [], top), version


def properties70(node):
    """The P records of a node's Properties70: name -> values."""
    out = {}
    p70 = node.find('Properties70') if node else None
    for p in (p70.children if p70 else []):
        if p.name == 'P' and p.props:
            out[p.props[0]] = p.props[4:]
    return out

# ---------------------------------------------------------------- math (column vectors)


def mat_identity():
    return [[1.0 if i == j else 0.0 for j in range(4)] for i in range(4)]


def mat_mul(a, b):
    return [[sum(a[i][k] * b[k][j] for k in range(4)) for j in range(4)] for i in range(4)]


def mat_translate(v):
    m = mat_identity()
    m[0][3], m[1][3], m[2][3] = v
    return m


def mat_scale(v):
    m = mat_identity()
    m[0][0], m[1][1], m[2][2] = v
    return m


def mat_rot_axis(axis, degrees):
    c, s = math.cos(math.radians(degrees)), math.sin(math.radians(degrees))
    m = mat_identity()
    if axis == 0:
        m[1][1], m[1][2], m[2][1], m[2][2] = c, -s, s, c
    elif axis == 1:
        m[0][0], m[0][2], m[2][0], m[2][2] = c, s, -s, c
    else:
        m[0][0], m[0][1], m[1][0], m[1][1] = c, -s, s, c
    return m


# FBX rotation orders: the first letter is applied first.
ORDERS = {0: 'XYZ', 1: 'XZY', 2: 'YZX', 3: 'YXZ', 4: 'ZXY', 5: 'ZYX'}


def mat_euler(r, order=0):
    m = mat_identity()
    for ch in ORDERS.get(order, 'XYZ'):
        a = 'XYZ'.index(ch)
        m = mat_mul(mat_rot_axis(a, r[a]), m)
    return m


def mat_inverse_rigid(m):
    """The inverse of a rotation with no scale, and a translation."""
    r = [[m[j][i] for j in range(3)] for i in range(3)]
    t = [-sum(r[i][k] * m[k][3] for k in range(3)) for i in range(3)]
    out = mat_identity()
    for i in range(3):
        for j in range(3):
            out[i][j] = r[i][j]
        out[i][3] = t[i]
    return out


def decompose(m):
    """(translation, quaternion xyzw, scale) of an affine matrix."""
    t = (m[0][3], m[1][3], m[2][3])
    cols = [[m[i][j] for i in range(3)] for j in range(3)]
    s = [math.sqrt(sum(c * c for c in col)) or 1.0 for col in cols]
    r = [[m[i][j] / s[j] for j in range(3)] for i in range(3)]
    tr = r[0][0] + r[1][1] + r[2][2]
    if tr > 0:
        k = math.sqrt(tr + 1.0) * 2
        q = ((r[2][1] - r[1][2]) / k, (r[0][2] - r[2][0]) / k, (r[1][0] - r[0][1]) / k, 0.25 * k)
    elif r[0][0] > r[1][1] and r[0][0] > r[2][2]:
        k = math.sqrt(1.0 + r[0][0] - r[1][1] - r[2][2]) * 2
        q = (0.25 * k, (r[0][1] + r[1][0]) / k, (r[0][2] + r[2][0]) / k, (r[2][1] - r[1][2]) / k)
    elif r[1][1] > r[2][2]:
        k = math.sqrt(1.0 + r[1][1] - r[0][0] - r[2][2]) * 2
        q = ((r[0][1] + r[1][0]) / k, 0.25 * k, (r[1][2] + r[2][1]) / k, (r[0][2] - r[2][0]) / k)
    else:
        k = math.sqrt(1.0 + r[2][2] - r[0][0] - r[1][1]) * 2
        q = ((r[0][2] + r[2][0]) / k, (r[1][2] + r[2][1]) / k, 0.25 * k, (r[1][0] - r[0][1]) / k)
    n = math.sqrt(sum(c * c for c in q)) or 1.0
    return t, tuple(c / n for c in q), tuple(s)

# ---------------------------------------------------------------- the scene


class Bone:
    def __init__(self, uid, name, props):
        self.uid, self.name = uid, name
        v = lambda key, d: tuple(props[key][:3]) if key in props else d
        self.t = v('Lcl Translation', (0.0, 0.0, 0.0))
        self.r = v('Lcl Rotation', (0.0, 0.0, 0.0))
        self.s = v('Lcl Scaling', (1.0, 1.0, 1.0))
        self.pre = v('PreRotation', (0.0, 0.0, 0.0))
        self.post = v('PostRotation', (0.0, 0.0, 0.0))
        self.roff = v('RotationOffset', (0.0, 0.0, 0.0))
        self.rp = v('RotationPivot', (0.0, 0.0, 0.0))
        self.soff = v('ScalingOffset', (0.0, 0.0, 0.0))
        self.sp = v('ScalingPivot', (0.0, 0.0, 0.0))
        self.order = int(props['RotationOrder'][0]) if 'RotationOrder' in props else 0
        self.parent = None

    def local(self, t=None, r=None, s=None):
        t = t or self.t
        r = r or self.r
        s = s or self.s
        m = mat_translate(t)
        m = mat_mul(m, mat_translate(self.roff))
        m = mat_mul(m, mat_translate(self.rp))
        m = mat_mul(m, mat_euler(self.pre, 0))
        m = mat_mul(m, mat_euler(r, self.order))
        m = mat_mul(m, mat_inverse_rigid(mat_euler(self.post, 0)))
        m = mat_mul(m, mat_translate(tuple(-x for x in self.rp)))
        m = mat_mul(m, mat_translate(self.soff))
        m = mat_mul(m, mat_translate(self.sp))
        m = mat_mul(m, mat_scale(s))
        m = mat_mul(m, mat_translate(tuple(-x for x in self.sp)))
        return m


class Scene:
    def __init__(self, path):
        self.path = path
        root, self.version = read_fbx(path)
        gs = properties70(root.find('GlobalSettings'))
        g = lambda key, d: gs[key][0] if key in gs else d
        self.up, self.up_sign = int(g('UpAxis', 1)), int(g('UpAxisSign', 1))
        self.front, self.front_sign = int(g('FrontAxis', 2)), int(g('FrontAxisSign', 1))
        self.coord, self.coord_sign = int(g('CoordAxis', 0)), int(g('CoordAxisSign', 1))
        self.unit = float(g('UnitScaleFactor', 1.0))
        objects = root.find('Objects')
        self.bones = {}
        self.curve_nodes = {}  # uid -> (kind, defaults)
        self.curves = {}       # uid -> (times, values)
        self.stacks = {}       # uid -> name
        self.layers = set()
        for o in (objects.children if objects else []):
            uid = o.props[0]
            label = o.props[1].split('\x00')[0] if len(o.props) > 1 and isinstance(o.props[1], str) else ''
            if o.name == 'Model' and len(o.props) > 2 and o.props[2] in ('LimbNode', 'Null', 'Root'):
                self.bones[uid] = Bone(uid, label, properties70(o))
            elif o.name == 'AnimationCurveNode':
                p = properties70(o)
                self.curve_nodes[uid] = [label, {k: v[0] for k, v in p.items() if k.startswith('d|')}, {}]
            elif o.name == 'AnimationCurve':
                kt = o.find('KeyTime')
                kv = o.find('KeyValueFloat')
                if kt and kv:
                    self.curves[uid] = ([t / TICKS for t in kt.props[0]], kv.props[0])
            elif o.name == 'AnimationStack':
                self.stacks[uid] = label
            elif o.name == 'AnimationLayer':
                self.layers.add(uid)
        self.bone_channels = {}  # bone uid -> {'T'|'R'|'S': curve node uid}
        conns = root.find('Connections')
        for c in (conns.children if conns else []):
            if c.name != 'C':
                continue
            kind, child, parent = c.props[0], c.props[1], c.props[2]
            if kind == 'OO' and child in self.bones and parent in self.bones:
                self.bones[child].parent = parent
            elif kind == 'OP' and child in self.curves and parent in self.curve_nodes:
                self.curve_nodes[parent][2][c.props[3]] = child
            elif kind == 'OP' and child in self.curve_nodes and parent in self.bones:
                what = {'Lcl Translation': 'T', 'Lcl Rotation': 'R', 'Lcl Scaling': 'S'}.get(c.props[3])
                if what:
                    self.bone_channels.setdefault(parent, {})[what] = child

    def axis_matrix(self):
        """The file's axes to glTF's (+Y up, +Z front, +X the side), metres."""
        def axis(index, sign):
            v = [0.0, 0.0, 0.0]
            v[index] = float(sign)
            return v
        up = axis(self.up, self.up_sign)
        front = axis(self.front, self.front_sign)
        side = axis(self.coord, self.coord_sign)
        # rows: glTF x, y, z in terms of the file's axes
        m = mat_identity()
        for j in range(3):
            m[0][j], m[1][j], m[2][j] = side[j], up[j], front[j]
        scale = self.unit / 100.0  # FBX units are centimetres times UnitScaleFactor
        return mat_mul(mat_scale((scale, scale, scale)), m)

    def duration(self):
        end = 0.0
        for times, _ in self.curves.values():
            if times:
                end = max(end, times[-1])
        return end

    def channel(self, bone, what, t):
        """The value of a bone's T/R/S at time t, its rest value where not animated."""
        rest = {'T': bone.t, 'R': bone.r, 'S': bone.s}[what]
        node = self.bone_channels.get(bone.uid, {}).get(what)
        if node is None:
            return rest
        _, defaults, links = self.curve_nodes[node]
        out = []
        for k, axis in enumerate(('d|X', 'd|Y', 'd|Z')):
            curve = self.curves.get(links.get(axis))
            if not curve:
                out.append(defaults.get(axis, rest[k]))
                continue
            times, values = curve
            out.append(interpolate(times, values, t))
        return tuple(out)


def interpolate(times, values, t):
    if t <= times[0]:
        return values[0]
    if t >= times[-1]:
        return values[-1]
    lo, hi = 0, len(times) - 1
    while hi - lo > 1:
        mid = (lo + hi) // 2
        if times[mid] <= t:
            lo = mid
        else:
            hi = mid
    f = (t - times[lo]) / (times[hi] - times[lo])
    return values[lo] + (values[hi] - values[lo]) * f

# ---------------------------------------------------------------- the glTF


def build(scenes, names):
    first = scenes[0]
    order = list(first.bones.values())
    index = {b.name: i + 1 for i, b in enumerate(order)}  # node 0 is the axis root
    nodes = [{'name': 'fbx_axes', 'children': []}]
    t, q, s = decompose(first.axis_matrix())
    nodes[0].update({'rotation': list(q), 'scale': list(s)})
    for b in order:
        lt, lq, ls = decompose(b.local())
        nodes.append({'name': b.name, 'translation': list(lt), 'rotation': list(lq), 'scale': list(ls)})
    for b in order:
        parent = first.bones.get(b.parent)
        (nodes[index[parent.name]] if parent else nodes[0]).setdefault('children', []).append(index[b.name])

    blob = bytearray()
    views, accessors, animations = [], [], []

    def add(values, kind, width):
        offset = len(blob)
        for v in values:
            blob.extend(struct.pack('<%df' % width, *v))
        views.append({'buffer': 0, 'byteOffset': offset, 'byteLength': len(blob) - offset})
        acc = {'bufferView': len(views) - 1, 'componentType': 5126, 'count': len(values), 'type': kind}
        if kind == 'SCALAR':
            acc['min'] = [min(v[0] for v in values)]
            acc['max'] = [max(v[0] for v in values)]
        accessors.append(acc)
        return len(accessors) - 1

    for scene, name in zip(scenes, names):
        duration = scene.duration()
        if duration <= 0.0:
            print('  %s: no animation' % scene.path, file=sys.stderr)
            continue
        frames = max(2, int(round(duration * FPS)) + 1)
        times = [(duration * f / (frames - 1),) for f in range(frames)]
        time_acc = add(times, 'SCALAR', 1)
        samplers, channels = [], []
        for b in scene.bones.values():
            if b.name not in index or b.uid not in scene.bone_channels:
                continue
            rot, pos = [], []
            for (t,) in times:
                m = b.local(scene.channel(b, 'T', t), scene.channel(b, 'R', t), scene.channel(b, 'S', t))
                lt, lq, _ = decompose(m)
                rot.append(lq)
                pos.append(lt)
            for i in range(1, len(rot)):  # the short way between frames
                if sum(x * y for x, y in zip(rot[i - 1], rot[i])) < 0:
                    rot[i] = tuple(-c for c in rot[i])
            samplers.append({'input': time_acc, 'output': add(rot, 'VEC4', 4), 'interpolation': 'LINEAR'})
            channels.append({'sampler': len(samplers) - 1, 'target': {'node': index[b.name], 'path': 'rotation'}})
            samplers.append({'input': time_acc, 'output': add(pos, 'VEC3', 3), 'interpolation': 'LINEAR'})
            channels.append({'sampler': len(samplers) - 1, 'target': {'node': index[b.name], 'path': 'translation'}})
        animations.append({'name': name, 'samplers': samplers, 'channels': channels})
        print('  %-40s %5.2f s  %d bones animated' % (name, duration, len(channels) // 2))

    import base64
    return {
        'asset': {'version': '2.0', 'generator': 'BLACK-Coop tools/anim/fbx_to_gltf.py'},
        'scene': 0, 'scenes': [{'nodes': [0]}], 'nodes': nodes,
        'animations': animations, 'accessors': accessors, 'bufferViews': views,
        'buffers': [{'byteLength': len(blob),
                     'uri': 'data:application/octet-stream;base64,' + base64.b64encode(bytes(blob)).decode()}],
    }


def dump(path):
    scene = Scene(path)
    print('version', scene.version, 'up', scene.up, scene.up_sign, 'front', scene.front, scene.front_sign,
          'coord', scene.coord, scene.coord_sign, 'unit', scene.unit, 'duration %.2f' % scene.duration())
    print('stacks', list(scene.stacks.values()))
    for b in scene.bones.values():
        parent = scene.bones.get(b.parent)
        print('%-28s parent=%-24s t=%s r=%s pre=%s order=%d anim=%s' % (
            b.name, parent.name if parent else '-', tuple(round(x, 3) for x in b.t),
            tuple(round(x, 1) for x in b.r), tuple(round(x, 1) for x in b.pre), b.order,
            ''.join(sorted(scene.bone_channels.get(b.uid, {})))))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('-o', '--out')
    ap.add_argument('--dump', action='store_true')
    ap.add_argument('inputs', nargs='+')
    args = ap.parse_args()
    if args.dump:
        for p in args.inputs:
            dump(p)
        return
    if not args.out:
        sys.exit('-o is needed')
    scenes = [Scene(p) for p in args.inputs]
    names = [os.path.splitext(os.path.basename(p))[0] for p in args.inputs]
    doc = build(scenes, names)
    with open(args.out, 'w') as f:
        json.dump(doc, f)
    print('%d animations -> %s' % (len(doc['animations']), args.out))


if __name__ == '__main__':
    main()
