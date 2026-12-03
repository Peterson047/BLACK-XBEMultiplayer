# v0.5.1

Branch `release/v0.5.1`, built on v0.5.0-alpha.1. Players only need to reload the page. The Team Deathmatch is the same as 0.5 and still uses protocol 4.

## New: campaign co-op

- **Play the campaign together, up to 8 players, in the browser.** Press **F10 → CO-OP → Create room**. The panel shows a 6-letter code. Your friends open the same page, go to F10 → CO-OP, type or paste the code and click **Join by code**.
- **The host plays the mission.** When the host starts a mission, everyone joins it, with the same difficulty and progress, even halfway through a level.
- **Teammates are real soldiers of the game.** They walk, run, crouch, aim, react to hits and fall like the campaign's own characters, and the enemies see and shoot every player.
- **Shared world.** Enemies, deaths, crates, barrels, breakable scenery, grenades, rockets, area triggers, objectives and secondary pickups are the same for everyone.
- **Lives.** A player who dies is down and watches a teammate (A or Space switches to the next one). Down players come back at the next checkpoint. The mission fails only when everyone is down.
- **Areas load for everyone.** The first player at the next area's door waits for the others. If you get lost or stuck, hold **L3 + R3** on a controller for a second to go to a teammate.
- **Keep the host's tab in front.** The browser slows down hidden tabs, and with them the whole room.

The co-op is the [black-seamless-coop](https://github.com/MuriloDagustin/black-seamless-coop) mod by Murilo D'agustin (MIT license), adapted to the browser. Since a browser cannot host a game server, rooms go through the site's relay (`/coop`).

## Fixes
- **Copy and paste in the game's text fields.** "Copy code" writes the system clipboard, and Ctrl+V pastes into the room code, name and address fields.

## Not yet
- Cutscenes are not synchronized, and vehicles do not work in co-op.
- There are no name tags over teammates in the browser yet.
- F8 ("go to a teammate") is not on the keyboard in the browser yet; use L3 + R3.
