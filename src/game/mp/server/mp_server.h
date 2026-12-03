#pragma once

#include <cstdint>
#include <string>

// The dedicated server's own side: its settings file (server.toml), its
// console and what it says to the players. Nothing here runs on a client or
// on a player's own host; all of it on the main thread, beside the transport.
namespace game::mp::server {

// Reads server.toml before the host starts. A missing file is the defaults;
// a file that does not parse is an error (the server must not start on half
// of its settings). The bans file sits beside it unless the file names one.
bool LoadConfig(const std::string& path, std::string& error);
// After StartHost: applies the settings to the transport and the match, and
// opens the console on console_path (a FIFO on Linux; empty for none).
void Start(const std::string& console_path);
void Stop();
bool Active();
// The map after this match in server.toml's maps list (0: no rotation); Advance moves to it.
uint8_t NextMap();
void AdvanceMap();
// Main thread, every frame: runs the console's commands, greets the players
// who arrive and says who left.
void Tick();

}  // namespace game::mp::server
