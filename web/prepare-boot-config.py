"""Derive a stock single-player probe config without changing the native target.

Desktop hook blocks are not replaced with stubs: they are not injected into this
probe's recompiled instruction stream at all. The original game instructions run.
This probe config is not a substitute for a production browser configuration.
"""
from pathlib import Path
root = Path(__file__).resolve().parent.parent
source = (root / 'config/game.toml').read_text()
head, separator, _ = source.partition('[[hook]]')
if not separator:
    raise SystemExit('Expected native desktop hook section not found.')
# Validate that all remaining table declarations are hooks before omitting them.
import tomllib
parsed = tomllib.loads(source)
stock = tomllib.loads(head)
if set(parsed) - set(stock) != {'hook'}:
    raise SystemExit('Native config layout changed; review before generating stock probe.')
output = root / 'out/web-boot/game.toml'
output.parent.mkdir(parents=True, exist_ok=True)
output.write_text(head)
print('Stock probe config written; native config preserved.')
