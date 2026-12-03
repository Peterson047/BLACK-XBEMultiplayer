# Local ISO I/O experiment

This experiment compares the existing WORKERFS reads with a temporary cache of
ISO blocks. It leaves the Wasm64 runtime, GPU backend, scene, input sequence and
filesystem proxy path unchanged. Normal startup does not install the probe.

The first run records the accessed 64 KiB blocks. The second preloads those
blocks from the same selected File before kernel startup. A small guard region
can cover nearby streaming reads. Cached reads preserve buffer offsets,
partial end-of-file reads and original fallback behavior. Cache size is limited
to 512 MiB. Name, size and modification time must match the local manifest.
No ISO bytes or generated game code are added to Git.

`tests/test_iso_probe.mjs` checks exact bytes across block boundaries, partial
EOF, untouched buffer regions, cache misses and manifest validation.

## Reproduction

Use an isolated copy of the current built page and runtime with all current
`web/*.mjs` modules. Serve that directory with `web/serve.py` on a separate
loopback port. The browser probe requires Playwright and a Chrome executable;
set `BLACK_PLAYWRIGHT_MODULE` to its installed `index.mjs` if it is not on the
Node module path, and `BLACK_CHROME` to the Chrome executable if necessary.
It creates an independent browser profile and requires hardware WebGPU.

```sh
node tests/probe_browser_iso.mjs direct http://localhost:8090/ /path/Black.iso out/web64-browser/io-direct
python3 tests/analyze_iso_probe.py out/web64-browser/io-direct.jsonl --manifest out/web64-browser/iso-probe-manifest.json --guard-blocks 16
node tests/probe_browser_iso.mjs cached http://localhost:8090/ /path/Black.iso out/web64-browser/io-cached
python3 tests/analyze_iso_probe.py out/web64-browser/io-direct.jsonl --cached out/web64-browser/io-cached.jsonl
```

Both runs use 100 seconds of real Start/A keyboard events. The analyzer compares
reports from seconds 45 through 90 after probe installation, after mission load
in the observed runs. Inspect screenshots to ensure the same scene is reached.
Raw reports include frame intervals, reads, byte counts, callback wall time,
cache hits/misses and newly touched block numbers.

## Interpretation limits

Frame intervals measure CPU presentation calls, not GPU completion timestamps.
Read time covers the synchronous WORKERFS read callback, including copying and
instrumentation; it excludes time waiting to enter the filesystem proxy.
The memory experiment retains that proxy path. The direct File may already be
in the operating system's file cache: this is not a cold-disk benchmark.
Different levels, movement and longer streaming sequences may behave differently.
A single pair of trials cannot establish a small percentage FPS improvement.

Ports can adapt an existing engine or implement a compatible one. Examples are
[QuakeJS](https://github.com/inolen/quakejs) and
[OpenLara](https://github.com/XProger/OpenLara). The current BLACK port recompiles
the original executable and adapts Xbox services. Replacing asset loading and
replacing engine/runtime subsystems are separate changes. Emscripten documents
[filesystem proxy overhead in pthread builds](https://emscripten.org/docs/api_reference/Filesystem-API.html#new-file-system-wasmfs).

## Observed result — 2026-11-06

All runs used headed Chrome 154 with NVIDIA Ampere on the RTX 3070. Both final
screenshots show the same initial room and pistol. No WebGPU errors were
recorded. In the 45-second comparison window:

| Mode | Mean presentation FPS | Median frame | p95 frame | Read callback time, total | File fallbacks |
| --- | ---: | ---: | ---: | ---: | ---: |
| Existing ISO reads | 13.47 | 68.12 ms | 106.26 ms | 51.04 ms | 59 |
| Preloaded memory blocks | 13.20 | 69.65 ms | 108.73 ms | 0.54 ms | 0 |

The memory run preloaded 160 MiB in 754 ms before boot. All 57 read requests in
the measured window hit the cache. The first narrower 41.875 MiB experiment
had three fallbacks and 13.44 FPS; it is retained as a separate artifact.
These small FPS differences are not interpreted as a cache slowdown: the game
and scheduler are not deterministic. The meaningful result is that removing
all file fallbacks in this segment did not improve sustained frame throughput.
The direct read callbacks occupied only about 0.11% of the window. They do not
explain the sustained low FPS in this observed room. Filesystem proxy scheduling
and the wider compatibility/rendering path remain separate investigation areas.

Local, untracked evidence: `out/web64-browser/io-direct.jsonl`,
`io-cached.jsonl`, `io-comparison.json`, `io-direct.png`, `io-cached.png`.
The existing product on port 8080 was left at the previously validated runtime;
the cache remains an opt-in diagnostic in source, not a default optimization.
