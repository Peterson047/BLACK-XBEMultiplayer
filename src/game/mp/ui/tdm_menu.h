#pragma once

#include "net/tdm/discovery.h"
#include <functional>
#include <string>

namespace game::tdm::menu {
struct Status {bool connecting=false;std::string message;};
struct Options {
    std::string favorites_path;
    // Called on the UI thread: enqueue the attempt and return immediately.
    // The config supplies certificate, private key, CA, hostname and server pin.
    std::function<bool(const net::tdm::discovery::Endpoint&,const std::string&,std::string&)> on_connect;
    // Without an identity file: join a dedicated server or a P2P host over
    // the plain UDP transport (MultiplayerManager::ConnectDirect).
    // With the name and the password typed in the tab (the password may be empty).
    std::function<bool(const net::tdm::discovery::Endpoint&,const std::string& name,const std::string& password)> on_connect_direct;
    std::string player_name; // the name field starts with it
    std::string last_server; // "ip:port", the address field starts with it
    uint16_t discovery_port=1510; // where the UDP hosts answer the LAN search
    std::function<Status()> on_status;
};
// Init/Draw/Shutdown belong to the UI thread. Discovery owns its socket worker;
// these functions never access guest memory; joining goes through the callbacks.
void Init(Options options);
bool Enabled();
void Draw();
void Shutdown();
}
