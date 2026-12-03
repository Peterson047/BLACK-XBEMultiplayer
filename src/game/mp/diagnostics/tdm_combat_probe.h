#pragma once
#include <array>
#include <memory>
namespace game::coop { class Body; }
namespace game::tdm::combat_probe {
using Bodies = std::array<std::unique_ptr<coop::Body>, 2>;
void Observe(const Bodies& bodies); // engine thread only
void Summary();                    // atomics only
}
