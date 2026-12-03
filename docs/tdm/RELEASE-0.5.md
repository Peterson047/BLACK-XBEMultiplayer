# v0.5.0-alpha.1

Released 2026-11-12 as `v0.5.0-alpha.1-4fc9b4c` (BLACK-Coop `4fc9b4c`, branch `release/v0.5`). Protocol 4: 0.4.x clients cannot join a 0.5 server. Players only need to reload the page.

From this version on, the browser is the only client. The desktop client is no longer released. The dedicated server is still native.

## New
- **Second map: Naszran Cemetery.** The server rotates between Veblensk City Street and the cemetery after each match.
- **Play in the browser.** Chrome or Edge with WebGPU, nothing to install. Android phones and tablets get touch controls. Use the Chrome app, not a browser inside another app.
- **Kill announcer.** First blood, double/triple/multi kill, 5/10/15 kill streaks, revenge and headshots. The game's radio waits while the announcer speaks.
- **Match music.** Short original cues at the match start and on the result screen (victory, defeat, draw). They have their own volume and a mute toggle, and they never play during combat.
- **Server browser on startup.** It opens when the game loads. F10 opens the game's original menu.
- **Site in English and Portuguese.** The language follows the browser's setting, and you can switch it by hand.
- **Settings.** Render resolution, vertical sync and a maximum FPS (uncapped by default). Reload blur is off by default.

## Gameplay
- **Match cycle.** A 3-second countdown, then 10 minutes or 50 frags. The results stay up for 10 seconds, the server announces "Next map: …" and everyone loads it together. Each map starts a new match at 0–0.
- **F6 after the match.** When at least half the players press F6, the next match starts as soon as the 10 seconds of results end. Without enough votes it starts 5 seconds later anyway. One idle player no longer holds everyone on the result screen.
- **Starting weapon.** The first life of every match starts with the pistol. A weapon bought in the last match no longer carries over, and the cemetery no longer hands out its campaign Uzi. On respawn you keep the weapon you have, as in 0.4.1.
- **Cemetery spawns.** 11 Black Ops spawn points and 8 Seventh Wave spawn points, recorded in the map.
- **Black Ops on the cemetery.** The level has no Black Ops character of its own, so the server loads Veblensk's. The campaign intro, objectives and scripted dialogue no longer play in the arena.
- **Running jump.** A jump while sprinting carries your speed from the takeoff. Walls still stop you.
- **Announcer.** A kill chain lasts 10 seconds. A headshot that does not kill has its own hit sound, and a headshot kill replaces it.
- **Support banner.** A short banner at the bottom of the screen when a level loads and when an online match starts.

## Fixes
- **First-person guns are no longer chrome on the cemetery.** Remote players' weapon banks no longer override your own gun's textures.
- **Running jumps keep their momentum.** Before, a jump while sprinting stopped in place.
- **Sprint works at high frame rates.**
- **Joining a running match on a slower machine works.** A player who is still loading the level gets up to 60 s, where it used to be 15 s. In play the timeout is still 15 s.
- **The map change waits for every player's level.** The server crashed when the first rotation loaded the cemetery.
- **The server no longer shuts down every 6 hours.** The emulated console had the dashboard's Auto Off enabled.
- **A server address saved by an older version no longer blocks the connection.** This site's own server always follows the page you opened. Addresses of other servers are kept.

## Server (deploy)
- Docker stack: native server, WebSocket bridge and web server (`deploy/release/compose.yaml`). The native server is reachable only through the bridge, so no UDP port is open.
- `deploy/release/`: `build-bundle.py` builds an immutable release with SHA256SUMS. `stage.py` installs it beside the running version. `route.py` stages, promotes and rolls back the nginx route.
- The 0.4.1 server and web containers are paused, not removed. Its baseline is saved in `/opt/black-releases/baseline-0.4.1-3dda48b45d`.
- `server.toml`: `maps = ["veblensk", "cemetery"]`, 10 minutes, 50 frags, and the 0.4.1 name and MOTD plus `F6 next match`. The file is bind-mounted, so edit it in place, not with `sed -i`. The console can apply `timelimit`, `fraglimit` and `reload`.

## Known issues
- The browser build still has Auto Off on. A game left without input for 6 hours closes. This is fixed in the source (`43c12a1`) and ships with the next web build.
- Not yet covered by playtests: ramps and rubble at different frame rates, every weapon, many deaths and respawns in a row, and physical phones.
- The `killing_spree` announcer line has no recording yet.
- There is no map vote: maps always follow the rotation.
- The arena outline (5 s to return before the environment kills you) is in the code, but no map has its outline recorded yet, so nothing is enforced.
- Player progression and accounts are planned for a later version.
