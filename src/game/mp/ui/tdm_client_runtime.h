#pragma once

#include <cstdint>
#include <string>

namespace game::tdm::client_runtime {
// Experimental native TDM client. Configure before kernel boot; the native
// map-ready hook starts asynchronous TLS. Combat input is not implemented.
bool Configure(const std::string& path, std::string& error);
enum class ConnectionState { Idle, Queued, Connecting, Connected, Admitted, Failed };
struct ClientStatus {
    ConnectionState state = ConnectionState::Idle;
    bool connecting = false, connected = false, admitted = false;
    unsigned participants = 0, rigs = 0;
    std::string error;
};
// UI thread: validates in-memory input and queues one bounded request. Does
// not access files, sockets, Participants or guest memory. No automatic retry.
bool RequestConnect(std::string config_path, std::string numeric_address, uint16_t port, std::string& error);
ClientStatus Status(); // copied/atomic status, safe for UI
bool Enabled();
void CapturePad(int16_t x, int16_t y, uint32_t flags, bool fire = false, uint32_t actions = 0); // copied input, any input thread
void CaptureLook(float dx, float dy); // raw counts; finite deltas only
void DrawHUD(); // UI thread; copied state and bounded command queue only
bool UICapturing();
void DismissUI();
bool GameplayInputEnabled(); // atomic readiness; safe for input hooks
void ApplyView(uint32_t controller); // engine thread, verified local controller only
void ObserveWorld(); // engine thread, after native update
void BeforeLevelTeardown(uint32_t manager); // before native actor-pool release
bool OwnsActor(uint32_t actor); // engine thread
void Pump(); // main thread, counters only
void Summary(); // counters only
void Stop(); // main thread, after engine stops using this runtime
} // namespace game::tdm::client_runtime
