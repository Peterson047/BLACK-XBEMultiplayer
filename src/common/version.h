#pragma once

// The multiplayer build's version: the startup log and the server browser show it.
// Bump it with every public release (the network protocol is net/network.h kProtocolVersion).
namespace game {
inline constexpr const char* kModVersion = "0.6.1";
}
