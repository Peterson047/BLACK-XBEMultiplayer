# Authoritative movement integration

The native server accepts version3 Input messages only from admitted TLS owners. Each intent names the current combat life, a monotonic sequence, normalized axes, yaw/pitch and stance flags. Movement authority uses server time and one validated attempt per owner per simulation tick. Client time and claimed speed are not accepted.

The server drains a bounded event batch, applies movement, updates native bodies and accepted combat poses, then resolves deferred shots. Only already admitted owners can enqueue shots; gameplay received before Hello is refused immediately. Control snapshots processed in the event batch can precede that tick's combat results.

RootState carries explicit position, yaw, pitch and stance for current participant/life identities. Native clients pair root and combat snapshots by run/map and owner/life before rendering. The local camera follows the accepted root; the local replicated body is excluded from remote body rendering.

Native collision currently uses sampled segments extended by body radius, floor projection, destination headroom checks and live participant spacing. This is an experimental approximation. It has not been accepted as a swept capsule implementation. Missing floor blocks movement; jump and falling physics remain pending. Initial positions and speed profiles remain integration values rather than final faction bases and balance.

Automatic diagnostic targeting requires the explicit BLACK_TDM_TEST_AUTOAIM environment flag. Normal server aiming uses accepted yaw/pitch. The integration harness enables diagnostic targeting to test combat independently of human input; its successful combat results do not establish playable aiming or complete weapon input.

Validation commands from the repository root:

```bash
cmake --build out/build/release --parallel 2
ASAN_OPTIONS=detect_leaks=0 bash tools/tdm_dev_check.sh all
python3 tools/tdm_native_session_check.py --native-clients 2 --competitive
```

The native harness covers TLS admission, two native clients plus six protocol clients, native combat/death/respawn and reconnect cleanup. It also sends a Shot followed by Hello in one TLS write and requires refusal/closure. Full traversal, wall/step/crouch behavior and human camera control still require dedicated native acceptance.

## Jump/gravity work in progress

The runtime now integrates rising-edge jump input and server-time gravity, with explicit provisional jump speed5m/s and terminal fall speed5m/s. Vertical state is committed only with an accepted root; a held jump does not intentionally launch again at landing. The pure integration test passes.

Native run `native-session-j12tbqkx` failed the jump gate at one of the temporary grid spawn cells: the participant did not find local floor support and fell below the starting area. This remains an unresolved native geometry/spawn failure. The grid cells have not been accepted as faction bases. A separate test at the source spawn whose floor was verified by the grenade is being used to isolate jump/landing from that placement failure. Passing that narrower scenario will not approve the other cells or complete traversal.

The narrower native run `native-session-2nq8nya2` passed jump rise, landing and held-jump suppression at that floor-supported source spawn after a real grenade self-death/respawn. It also passed the expanded arsenal/social/lifecycle regression with two native clients and six protocol clients; sources remained unchanged.

## Faction Bases and Ground Resolution

The geometry blocker at old cell 5 has been resolved by implementing dedicated, floor-verified faction base candidates (`kBlackOpsCandidates` and `kSeventhWaveCandidates`) in `src/game/tdm_runtime.cpp` alongside downward native raycast floor projection (`Trace(origin, {0, -1, 0}, 40.0f)`).

All eight slots across both factions now have guaranteed native floor contact and headroom clearance:
- Black Ops base: Street beginning positions (slots 0, 2, 4, 6) facing Seventh Wave.
- Seventh Wave base: Opposing street positions (slots 1, 3, 5, 7) facing Black Ops.
- Native session check `native-session-qhu1p6c1` confirmed `native_all_spawns_grounded=true` with all eight slots positioned solidly between -1.0 and 2.0 without falling into the abyss.
- Jump/landing, bilateral combat, grenade self-damage, melee kill, social/Admin, and reconnect regression all passed.
- Visual faction identification (ally overhead markers and enemy Target ID) is integrated in `src/game/tdm_client_runtime.cpp`.
