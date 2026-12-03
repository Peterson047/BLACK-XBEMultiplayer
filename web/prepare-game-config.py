#!/usr/bin/env python3
"""Derive browser single-player recomp config with required native disc compatibility.
No multiplayer/desktop/render-mod hooks are injected. The single-player
timer, physics and weapon cadence hooks mirror the native timing implementation. WebSkipVideo preserves
the native press-to-skip behavior without automatic skips or timing changes. GameLanguage is the same
existing native hook, needed because normalized EU XBE runs the US instruction
stream while EU disc supplies MainUK instead of MainUS.
"""
from pathlib import Path
import re
import tomllib
root=Path(__file__).resolve().parent.parent
source=(root/'config/game.toml').read_text()
parts=re.split(r'(?=\[\[hook\]\])',source)
head=parts[0]
parsed=tomllib.loads(source)
if set(parsed)-set(tomllib.loads(head))!={'hook'}:
    raise SystemExit('Native config layout changed; review table extraction.')
timing_addresses = {
    'MenuTick': [0x124351], 'ZoomStep': [0x1BB2BA],
    'RecoilDecay': [0x1E5FB7], 'SwayBegin': [0x1E6392], 'SwayEnd': [0x1E644A],
    'PhysicsTime': [0x1F11CD], 'BodyDamping': [0x77D9B],
    'BodyTopSpeed': [0x77DFF, 0x77E74], 'BodyRestTick': [0x77EE9],
    'JointTurnCap': [0x7941E, 0x79429], 'JointTurnCapNext': [0x79464, 0x7946F],
    'ContactReach': [0xA18A5], 'RagdollLookAhead': [0xE054A, 0xE056D],
    'JointAnchorGap': [0x78B0F], 'JointTurnBack': [0x79327],
    'ShardTick': [0x169160, 0x1691CF], 'ShardSpinGain': [0x169368],
    'ShardTurn': [0x1693A2], 'ShardStep': [0x1693ED, 0x1693FB],
}
for name, addresses in timing_addresses.items():
    if [h['at'] for h in parsed['hook'] if h['call'] == name] != addresses:
        raise SystemExit(f'Native timing hook {name} changed; review before building.')
timing=[]
selected=[]
mouse=[]
presentation=[]
for block in parts[1:]:
    hook=tomllib.loads(block)['hook'][0]
    if hook['call'] in timing_addresses:
        timing.append(block)
    if hook['call'] in {'MouseLook','AimAssist','HoldAim'}:
        mouse.append(block)
    if hook['call']=='GameLanguage':
        selected.append(block)
    if hook['call']=='HudItem':
        presentation.append(block)
if [(tomllib.loads(b)['hook'][0]['at'],tomllib.loads(b)['hook'][0].get('after')) for b in selected]!=[(0x1f8120,True),(0x1f813b,True)]:
    raise SystemExit('Native language hooks changed; review addresses before building.')
out=root/'out/web-game/game.toml';out.parent.mkdir(parents=True,exist_ok=True)
skip = [h for h in parsed['hook'] if h['call'] == 'SkipVideo']
if len(skip) != 1 or skip[0]['at'] != 0x20F0DE or skip[0].get('after', False):
    raise SystemExit('Native film input hook changed; review before building.')
if [(tomllib.loads(b)['hook'][0]['call'],tomllib.loads(b)['hook'][0]['at']) for b in mouse] != [('MouseLook',0x1BD6A8),('AimAssist',0x1ECE64),('AimAssist',0x1DCDAB),('HoldAim',0x1EC903)]:
    raise SystemExit('Native mouse hook locations changed; review before porting.')
out.write_text(head+'\n# Native language compatibility hooks, unchanged.\n'+''.join(selected)
    +'\n# Native single-player timing hooks, unchanged.\n'+''.join(timing)
    +'\n# Native controller mouse/aim hooks, single-player implementations.\n'+''.join(mouse)
    +'\n# Shared native HUD anchors for adaptive presentation.\n'+''.join(presentation)
    +'\n# Native film input location; browser controller only.\n[[hook]]\nat = 0x20F0DE\ncall = "WebSkipVideo"\n')
print(out)
