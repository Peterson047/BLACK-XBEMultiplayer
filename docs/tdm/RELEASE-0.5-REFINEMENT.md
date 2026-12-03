# v0.5 browser refinement candidate

The browser client now keeps running-jump momentum, prevents remote weapon-bank dictionaries from affecting first-person textures, and separates radio, announcer speech and physical effects. The launcher provides explicit Play/Retry actions, actionable compatibility/network errors and recovery after a worker failure.

## Player-facing changes

- Sprint retains its existing +70% ground boost. A jump carries the measured horizontal takeoff velocity, including after releasing movement keys. The correction subtracts movement already integrated by the engine; collision checks stop added displacement at obstructions. Teleports, life/session changes and blocked input reset carry state.
- Remote weapon banks stay private to remote model resolution. Native material/model references remain available without publishing duplicate names to first-person streaming lookups.
- Radio already playing, including spatial 3D callouts, is smoothly reduced during announcer speech. Death, pain and physical effects remain audible. Speech has one current and one prioritized pending slot; resets clear pending lines. Headshot-kill feedback replaces head-hit feedback, and speech waits for the actual effect duration.
- Short original synthesized start, victory, defeat and draw cues are optional and have a separately persisted volume. They do not play continuously during combat or on death. Disconnects, resets and entry into combat cancel obsolete music; browser audio activation never replays an old cue.
- Play/Retry, connection status, a clearer controls guide, responsive launcher, and an audio dialog available from both the desktop toolbar and touch controls. Existing native game menus are retained.
- Map-load recovery can enter the normal waiting-for-players state after the extended timeout when the dedicated host loaded but clients did not; stale requests are cleared on session reset.

## Verification

- Native C++ build and web host compilation/link succeeded. The recomp/kernel archives were reused; this is not a fresh regeneration of the original game code.
- TDM core, the eight-executable PvP gate and pure tests passed. The sandbox denied LAN sockets in the final discovery component; that exact component was compiled and rerun with local sockets and passed.
- Audio mixer assertions with ASan/UBSan verify existing 2D/3D radio ducking, preserved physical sound levels, sequential speech, cancellation and reset. Leak detection was disabled for the environment.
- Node touch/input and music transition tests passed.
- Real Chrome: launcher desktop/mobile layouts, missing online disc/retry, invalid local ISO/retry, preflight without unsupported downloads, actual synthesized output, speech ducking and persisted mute.
- Two-client browser match: observed 3.73 m horizontal displacement after jumping and releasing input, airborne samples and landing. A simulated worker error exercised the actual handler and a successful restart with a new OffscreenCanvas. This observation is not a universal distance or jump-height specification.
- Texture A/B reproduced chrome guns in the old candidate and textured guns with the isolated banks. Pistols/G36 were checked on both teams in cemetery and Veblensk; an additional bank-dependent remote model was verified.

## Acceptance still requiring playtests

Ramps/rubble at varied frame rates, every weapon, repeated death/respawn and map rotations, physical phones/tablets, and the full 120/300-second stalled-load scenario have not all been homologated by these automated runs. The supplied kill assets still lack a `killing_spree` recording; absent recordings fall back to existing radio rather than fabricated speech.

## Local candidate and test entry points

Runtime: `out/wasm64-refinement`. Packaged site: `out/web-dist-refinement`. Evidence is retained under `out/refinement-review` (ignored build output). Nothing in this work publishes the public site.

- `bash tools/check.sh` (LAN discovery requires local sockets).
- `node tests/test_web_touch.mjs`, `node tests/test_web_input.mjs`, `node tests/test_match_music.mjs`.
- Browser checks: `tests/test_web_launcher_browser.mjs` and `tests/test_web_match_refinement.mjs`. Configure `BLACK_PLAYWRIGHT_MODULE`, optional `BLACK_CHROME`, `BLACK_WEB_URL`, `BLACK_PROBE_BRIDGE`, and `BLACK_REVIEW_OUT`; launch a local page/bridge/dedicated server before the match check. The match test consumes its own new browser profile and injects a controlled worker error near the end.

Progression and player registration remain for a later build.

## Server browser startup refinement

Each fresh browser runtime explicitly opens the native server panel after restoring saved preferences, including retry after worker failure. F10 and the Servers button remain available. The join form uses full-width name, address and optional password fields, a prominent Join server action, and freezes identity/address/password while connecting or connected.

Validation: native build and incremental web build/package passed; input/touch/music Node checks passed. Real Chrome with two clients joined using the actual native Join server button and saved preferences, reached gameplay, and reopened the browser after a controlled worker failure/retry. The fixed-viewport native button coordinate in the browser smoke test must be updated if the layout changes. Local candidate remains out/web-dist-refinement; no deployment.

## Follow-up: native F10, sprint cadence, reload blur and site languages

- The browser now compiles `src/common/menu.cpp`, the existing desktop recomp menu. The small multiplayer-only wrapper was removed. Startup/Servers explicitly select its Multiplayer page; F10 toggles the original menu. Desktop-only settings unsupported by the current WebGPU backend are disabled. Browser adapters supply keyboard capture, saved bindings, sensitivity/inversion, hold aim, walk speed, reload blur and FPS cap; network ticks remain on their existing timer and are not duplicated by DrawUi.
- Sprint speed now uses measured/clamped frame duration, matching native movement timing rather than assuming the fixed 30 Hz guest frame duration. Before the correction, high render rates could leave measured speed below the sprint activation threshold. Temporary probe logs were removed. An isolated measurement before the final native-menu integration observed 5.35 m without Shift versus 8.89 m with Shift over the same 1.2-second input interval. This is an observation on one route, not a universal movement specification.
- The browser animation wrapper now applies the desktop reload-blur enable flag while preserving its existing fire/idle timing corrections. Default is off; the original menu exposes the option.
- Site text supports English and Brazilian Portuguese. Automatic selection follows supported browser language preferences, with English fallback; the manual selection persists and remains visible on mobile. Loading, connection, save and compatibility messages follow the selected site language. Native game assets/chat/logs are not translated by the site layer.

Validation: desktop and incremental web builds and packaging completed; generated input metadata matches the native action table; JavaScript syntax checks pass. Before the user requested manual acceptance, real Chrome language checks passed for en-US/pt-BR/unsupported-language fallback, manual switching/persistence, live status messages, mobile width and blocked storage. The final shared-native-menu integration was compiled but intentionally not opened or playtested afterward: the user explicitly requested to perform the gameplay acceptance. The transport smoke test no longer relies on a fixed native-menu button coordinate. Local preview remains http://localhost:8086/; no production deployment or push.

## Follow-up: remove implicit refresh cap and unsupported menu rows

The WebGPU presentation queue previously released every frame slot at the next display refresh regardless of the configured FPS cap. Unlimited therefore still followed display cadence. VSync OFF now releases the bounded two-frame queue on GPU completion; VSync ON or the Refresh rate cap use the display callback. Refresh rate no longer becomes a hard-coded 60 FPS in the guest pacing function. Explicit numeric FPS limits remain effective. This removes an artificial cap, not the browser/display's own presentation constraints or GPU costs.

The shared native menu now filters out desktop-only settings rather than filling the web settings page with NOT SUPPORTED rows. Render resolution (25–100%), vertical sync, max FPS, reload blur and the existing browser input settings are usable. Render resolution changes apply to the actual WebGPU backend, update the site quality selector and persist there; toolbar quality changes update the native value. VSync persists with the native options. World visuals, movement, audio and connection behavior were otherwise left unchanged in response to the user's report that the rest works.

Validation: desktop and incremental web compilation, local packaging, JS syntax and patch whitespace checks passed. Per the user's instruction, no new browser/gameplay session was launched; user acceptance remains manual. Candidate remains out/web-dist-refinement at the existing local preview, without push or deployment.
