#!/usr/bin/env python3
"""Write a glTF with a made up humanoid skeleton and two made up clips.

It is the pipeline's own test asset: no one else's skeleton or motion is in
it, so it can be checked in and given away. The skeleton is in a T pose (the
soldier's is an A pose, so the retarget's alignment is exercised), faces +z
with its right hand on -x, the bones have Mixamo style names
(tools/anim/maps/humanoid_basic.json). The clips are procedural:

  idle                   2 s, the arms down, breathing
  walk_fwd/back/left/right  1 s, one full cycle (two steps); left is +x
  run_fwd/back/left/right   0.7 s, the same at about 4 m/s

Usage: tools/anim/make_test_gltf.py out.gltf
"""

import base64
import json
import math
import struct
import sys

# name, parent, offset from the parent (T pose, the rotations all identity)
BONES = [
    ('Hips', None, (0.0, 1.0, 0.0)),
    ('Spine', 'Hips', (0.0, 0.1, 0.0)),
    ('Spine1', 'Spine', (0.0, 0.12, 0.0)),
    ('Spine2', 'Spine1', (0.0, 0.12, 0.0)),
    ('Neck', 'Spine2', (0.0, 0.16, 0.0)),
    ('Head', 'Neck', (0.0, 0.08, 0.0)),
    ('HeadTop_End', 'Head', (0.0, 0.17, 0.0)),
    ('LeftShoulder', 'Spine2', (0.05, 0.12, 0.0)),
    ('LeftArm', 'LeftShoulder', (0.13, 0.0, 0.0)),
    ('LeftForeArm', 'LeftArm', (0.27, 0.0, 0.0)),
    ('LeftHand', 'LeftForeArm', (0.25, 0.0, 0.0)),
    ('RightShoulder', 'Spine2', (-0.05, 0.12, 0.0)),
    ('RightArm', 'RightShoulder', (-0.13, 0.0, 0.0)),
    ('RightForeArm', 'RightArm', (-0.27, 0.0, 0.0)),
    ('RightHand', 'RightForeArm', (-0.25, 0.0, 0.0)),
    ('LeftUpLeg', 'Hips', (0.1, -0.05, 0.0)),
    ('LeftLeg', 'LeftUpLeg', (0.0, -0.43, 0.0)),
    ('LeftFoot', 'LeftLeg', (0.0, -0.42, 0.0)),
    ('LeftToeBase', 'LeftFoot', (0.0, -0.08, 0.12)),
    ('RightUpLeg', 'Hips', (-0.1, -0.05, 0.0)),
    ('RightLeg', 'RightUpLeg', (0.0, -0.43, 0.0)),
    ('RightFoot', 'RightLeg', (0.0, -0.42, 0.0)),
    ('RightToeBase', 'RightFoot', (0.0, -0.08, 0.12)),
]
INDEX = {name: i for i, (name, _, _) in enumerate(BONES)}
FPS = 30


def axis_angle(axis, degrees):
    h = math.radians(degrees) / 2
    s = math.sin(h)
    return (axis[0] * s, axis[1] * s, axis[2] * s, math.cos(h))


def qmul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by, aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw, aw * bw - ax * bx - ay * by - az * bz)


X, Y, Z = (1, 0, 0), (0, 1, 0), (0, 0, 1)


def arms(swing_left, swing_right, elbow_left, elbow_right, down=78.0):
    """The arms lowered from the T pose, swung forward (positive) and bent."""
    return {
        'LeftArm': qmul(axis_angle(X, -swing_left), axis_angle(Z, -down)),
        'RightArm': qmul(axis_angle(X, -swing_right), axis_angle(Z, down)),
        'LeftForeArm': axis_angle(Y, -elbow_left),
        'RightForeArm': axis_angle(Y, elbow_right),
    }


def idle(t):
    phase = 2 * math.pi * t / 2.0
    rot = arms(2 * math.sin(phase), 2 * math.sin(phase), 12, 12)
    rot['Spine1'] = axis_angle(X, 2.0 * math.sin(phase))
    rot['Head'] = axis_angle(Y, 3.0 * math.sin(phase * 0.5))
    hips = (0.0, 1.0 - 0.006 * (1 - math.cos(phase)), 0.0)
    return rot, hips


def gait(t, duration, stride, direction, run=False):
    """One full cycle of a walk or a run, the hips travelling `stride` metres
    along `direction` ('fwd', 'back', 'left' (+x), 'right')."""
    phase = 2 * math.pi * t / duration
    s, c = math.sin(phase), math.cos(phase)
    swing = 34 if run else 26
    knee = 85 if run else 50
    rot = {}
    if direction in ('fwd', 'back'):
        sign = 1 if direction == 'fwd' else -1
        # backwards is the forward cycle with the knee lifting on the way back
        right_thigh = swing * s * sign
        left_thigh = -swing * s * sign
        right_knee = 6 + knee * max(0.0, c * sign)
        left_knee = 6 + knee * max(0.0, -c * sign)
        rot['RightUpLeg'] = axis_angle(X, -right_thigh)
        rot['LeftUpLeg'] = axis_angle(X, -left_thigh)
        rot['RightLeg'] = axis_angle(X, right_knee)
        rot['LeftLeg'] = axis_angle(X, left_knee)
        rot['RightFoot'] = axis_angle(X, -0.4 * right_knee + 0.3 * right_thigh)
        rot['LeftFoot'] = axis_angle(X, -0.4 * left_knee + 0.3 * left_thigh)
        arm = (40 if run else 22) * s * sign
        rot.update(arms(arm, -arm, (70 if run else 18) + 8 * max(0.0, s), (70 if run else 18) + 8 * max(0.0, -s)))
        rot['Spine'] = axis_angle(Y, 6 * s * sign)
        rot['Spine2'] = axis_angle(Y, -9 * s * sign)
        lean = (10.0 if run else 4.0) * sign
        rot['Spine1'] = axis_angle(X, lean)
        travel = (0.0, 0.0, stride * t / duration * sign)
    else:
        sign = 1 if direction == 'left' else -1
        # sideways: both legs swing to the side, the leading one first; the
        # knees lift in turn
        side = (24 if run else 16) * s * sign
        rot['LeftUpLeg'] = axis_angle(Z, side + (6 if sign > 0 else 0))
        rot['RightUpLeg'] = axis_angle(Z, side - (6 if sign < 0 else 0))
        rot['LeftLeg'] = axis_angle(X, 6 + (knee * 0.6) * max(0.0, c))
        rot['RightLeg'] = axis_angle(X, 6 + (knee * 0.6) * max(0.0, -c))
        rot['LeftFoot'] = axis_angle(Z, -side)
        rot['RightFoot'] = axis_angle(Z, -side)
        rot.update(arms(4 * s, -4 * s, 25 if not run else 60, 25 if not run else 60, down=72))
        rot['Spine1'] = axis_angle(Z, -3.0 * sign)
        travel = (stride * t / duration * sign, 0.0, 0.0)
    bob = 0.05 if run else 0.03
    hips = (travel[0], 1.0 - (0.06 if run else 0.035) + bob * math.cos(2 * phase), travel[2])
    return rot, hips


def walk(t):
    return gait(t, 1.0, 1.4, 'fwd')


CLIPS = [('idle', 2.0, idle)]
for _dir, _walk, _run in (('fwd', 1.4, 2.8), ('back', 1.1, 2.2), ('left', 1.0, 2.0), ('right', 1.0, 2.0)):
    CLIPS.append(('walk_' + _dir, 1.0, lambda t, d=_dir, st=_walk: gait(t, 1.0, st, d)))
    CLIPS.append(('run_' + _dir, 0.7, lambda t, d=_dir, st=_run: gait(t, 0.7, st, d, run=True)))


def build(clips):
    blob = bytearray()
    views, accessors = [], []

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

    nodes = []
    for name, parent, offset in BONES:
        nodes.append({'name': name, 'translation': list(offset), 'children': []})
    for i, (name, parent, _) in enumerate(BONES):
        if parent:
            nodes[INDEX[parent]]['children'].append(i)
    for n in nodes:
        if not n['children']:
            del n['children']

    animations = []
    for name, duration, fn in clips:
        frames = int(round(duration * FPS)) + 1
        times = [(duration * f / (frames - 1),) for f in range(frames)]
        poses = [fn(t[0]) for t in times]
        time_acc = add(times, 'SCALAR', 1)
        samplers, channels = [], []
        animated = sorted({b for rot, _ in poses for b in rot})
        for bone in animated:
            values = [rot.get(bone, (0, 0, 0, 1)) for rot, _ in poses]
            samplers.append({'input': time_acc, 'output': add(values, 'VEC4', 4), 'interpolation': 'LINEAR'})
            channels.append({'sampler': len(samplers) - 1, 'target': {'node': INDEX[bone], 'path': 'rotation'}})
        samplers.append({'input': time_acc, 'output': add([h for _, h in poses], 'VEC3', 3), 'interpolation': 'LINEAR'})
        channels.append({'sampler': len(samplers) - 1, 'target': {'node': INDEX['Hips'], 'path': 'translation'}})
        animations.append({'name': name, 'samplers': samplers, 'channels': channels})

    return {
        'asset': {'version': '2.0', 'generator': 'BLACK-Coop tools/anim/make_test_gltf.py (CC0)'},
        'scene': 0,
        'scenes': [{'nodes': [0]}],
        'nodes': nodes,
        'animations': animations,
        'accessors': accessors,
        'bufferViews': views,
        'buffers': [{'byteLength': len(blob),
                     'uri': 'data:application/octet-stream;base64,' + base64.b64encode(bytes(blob)).decode()}],
    }


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    doc = build(CLIPS)
    with open(sys.argv[1], 'w') as f:
        json.dump(doc, f)
    print('wrote', sys.argv[1])


if __name__ == '__main__':
    main()
