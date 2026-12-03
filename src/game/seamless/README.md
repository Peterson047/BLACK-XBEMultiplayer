# Seamless co-op (external mod)

The campaign co-op of [black-seamless-coop](https://github.com/MuriloDagustin/black-seamless-coop)
by Murilo D'agustin, MIT licensed (LICENSE in this folder), imported from upstream commit
422eeaa5ebc18da7cd5c267f1681f979cfc84dd4 and adapted to this port.

## What changed from upstream

- `coop_net.cpp`: Win32-only sockets made Win32/POSIX; no sockets in the browser build.
- `coop_relay.cpp` + `web/coop-relay.mjs`: in the browser the mod's "online" backend (EOS
  upstream) is the bridge's room relay (`server/web_bridge.py`, `/coop`). The host is a page that
  creates a room and gets a code; the others join with the code. Peers are relay ids in
  `net::Peer::online`, so the mod's session code is unchanged.
- `coop_panel.cpp`: the F10 CO-OP page (upstream it was in the port's `menu.cpp`).
- The 16 game functions this port also hooks: this port's hooks are named `black_sub_X` and the
  mod's hook calls them in place of the native one, so both run, the mod first.
- The upstream patch's call sites, by hand: options and `Init`, the pad (control channel, L3+R3
  rescue, watching while down), the partner's tracer, `MarkSimulated`, `LatchCamera`, no focus
  pause in a session.

## Playing in the browser

F10 → CO-OP → **Create room**: the panel shows the room's code. Friends open the same page,
F10 → CO-OP, type the code and **Join by code**. Keep the host's tab in front: a hidden tab
is slowed down by the browser and the whole room with it.

## Native tests

```
BLACK --coop host --coop-control 45503
BLACK --coop join --join 127.0.0.1 --coop-control 45504
```

The control channel takes text commands (`state`, `mission 1 1`, `stick`, `teleport`...). The
relay's own test: `python3 tests/test_coop_relay.py server/web_bridge.py`.
