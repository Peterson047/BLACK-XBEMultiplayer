#pragma once

#include <array>
#include <memory>

namespace game::coop { class Body; }
namespace game::tdm::lifecycle {
using Bodies = std::array<std::unique_ptr<coop::Body>, 2>;
// Explicit probe only. All callbacks except Summary run on the engine thread.
void EngineFrame();
void ObserveProxies(const Bodies& bodies);
void BeforeTeardown(unsigned manager, const Bodies& bodies);
void AfterTeardown(unsigned manager, const Bodies& bodies);
void Summary(); // atomics only
}
