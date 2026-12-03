#pragma once
#include <array>
#include <memory>
namespace game::coop { class Body; }
namespace game::tdm::shot_probe {
using Bodies=std::array<std::unique_ptr<coop::Body>,2>;
void Observe(const Bodies& bodies); // Engine thread only.
void Summary();                    // Atomics only.
}
