#pragma once
#include <string>
namespace game::tdm::runtime {
// Explicit native integration. Requires BLACK_TDM_TLS and a provisioned config.
bool ConfigureServer(const std::string& path,std::string& error);
bool Enabled();
void ObserveWorld(); // engine thread, after update
void BeforeLevelTeardown(unsigned manager);
bool OwnsActor(unsigned actor);
void Pump(); // main thread, atomics only
void Stop(); // main thread after engine stops using transport
void Summary();
void DrawServerMenu();
}
