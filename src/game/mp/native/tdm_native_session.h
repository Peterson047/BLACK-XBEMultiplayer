#pragma once

// Native bootstrap of the dedicated-server TDM path (--tdm-session-server/-client and the
// --tdm-*-probe runs): it boots the map without the campaign protagonist driving a match
// and owns the native bodies of the TDM runtimes. The host/guest path never enables it.
namespace game::tdm::native_session {
bool Start(bool proxies = false); // main thread, before kernel boot
bool Enabled();
void Pump();                      // main SDL loop; never accesses guest memory
void Summary();                   // only atomics, safe from native teardown
bool BlockCampaignSpawn();        // engine hooks, no pool mutation
void ObserveWorld();              // engine thread, AFTER native world update
bool OwnsActor(unsigned actor);   // engine thread only
void BeforeLevelTeardown(unsigned manager); // engine thread, before native pool release
}
