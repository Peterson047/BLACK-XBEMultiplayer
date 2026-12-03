# v0.4.1-alpha.1

Built from BLACK-Coop `095488c`. Protocol 3: v0.4.0 players can still join a v0.4.1 server, but update to get the fixes.

## Fixes
- **Bought weapons work after respawning.** A weapon you bought and died with dealt no damage until you bought it again. You keep it with a full magazine and reserve, and you no longer respawn crouched.
- **Grenades hurt enemies.** On the dedicated server, grenades only damaged the thrower's own team.
- **Lamp glows no longer show through walls.** This also restores the FPS lost near street lights.
- **Cars, lamps and other objects** now take damage from every player's bullets, not only some of them.
- **Fewer resent packets.** The server no longer resends events to players who already left.

## New
- **Footsteps**: the other players' steps in 3D, from the game's own sounds. Crouched players are silent.
- **Server browser**: a "Play online" tab with the official server, your favorites and LAN servers, refreshed on its own, with filters, double-click to join and a separate "Direct connect" tab.
- **Waiting banner**: when the other team is empty, a banner says the match waits for players and lists the main keys.
- **Armory prompt**: "Press [B] to buy a weapon" at the spawn, while the armory is open.
- **Name tags**: aiming at a player shows their name in the team colour.
- Sprint is now +50% (was +40%).
- The version shows in the server browser and the first lines of the log.

## Server (deploy)
- New binary (protocol unchanged).
- `server.toml`: the MOTD in English (`TAB scoreboard | B armory | T chat | V rifle butt`).
- `black-server.service`: `SERVER_VERBOSE=1` commented out. With verbose on, the log grew to millions of lines. In the foreground the log is also split every 50 MB, and only the newest 20 files are kept.
