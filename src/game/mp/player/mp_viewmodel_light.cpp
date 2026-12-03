#include "mp_viewmodel_light.h"

#include "mp_map_registry.h"
#include "mp_match.h"
#include "game/engine/layout.h"
#include "game/seamless/coop.h"
#include "core/log.h"
#include "xdk/hle.h"
#include "xdk/d3d8.h"

#include <array>
#include <cstring>

using namespace kernel;

namespace game::mp::viewmodel {
std::atomic<bool> drawing{false};
}

namespace {
// Veblensk's values, as the viewmodel's draws receive them there (measured):
// specular colour and strength, the reflection's, the exponent.
constexpr float kShine[4] = {1.0f, 1.0f, 0.502f, 0.06f};
constexpr float kReflection[4] = {1.0f, 1.0f, 1.0f, 0.001f};
constexpr float kExponent = 50.0f;
constexpr uint32_t kMaterialBytes = 0x40;
constexpr uint32_t kWorldLevel = 0x5AEC;

// True whenever the first-person gun is drawing on any map/mission outside
// Veblensk (level 0), in both TDM arenas and Campaign Co-op missions.
bool MultiplayerOutsideVeblensk() {
    if (game::coop::pvp::Enabled()) {
        const auto* map = game::mp::map::ActiveMap();
        return map && map->native_level_index != 0;
    }
    const uint32_t world = R32(layout::kWorld);
    return world && G<int8_t>(world + kWorldLevel) > 0;
}
}  // namespace

// Outside Veblensk, while the gun in the hands draws, a copy of the level's
// shine material with Veblensk's values; the material itself everywhere else,
// so the level's world and soldiers keep their own shine.
static uint32_t ArenaMaterial(uint32_t material) {
    if (!game::mp::viewmodel::drawing.load(std::memory_order_relaxed)) return material;
    if (!MultiplayerOutsideVeblensk() || !material) return material;
    static uint32_t copy = 0;
    if (!copy) copy = mem::AllocSystem(kMaterialBytes, 16);
    if (!copy) return material;
    std::memcpy(HostPtr(copy), HostPtr(material), kMaterialBytes);
    std::memcpy(HostPtr(copy + 0x10), kShine, 16);
    std::memcpy(HostPtr(copy + 0x20), kReflection, 16);
    std::memcpy(HostPtr(copy + 0x30), &kExponent, 4);
    return copy;
}

// The two routines that load the specular registers from the level's shine
// material (its +0x10 to c-75, +0x20 to c-74, +0x30 to c-73), one for each
// kind of draw: sub_0016E850(material, a, b) and sub_0016E700(this, material,
// a, b). The cemetery's (0.30, 0.13, 15) made the guns chrome.
X86_EXTERN_FUNC(__imp__sub_0016E850);
X86_FUNC(sub_0016E850) {
    W32(ctx.esp + 4, ArenaMaterial(R32(ctx.esp + 4)));
    __imp__sub_0016E850(ctx, base);
}

X86_EXTERN_FUNC(__imp__sub_0016E700);
X86_FUNC(sub_0016E700) {
    W32(ctx.esp + 4, ArenaMaterial(R32(ctx.esp + 4)));
    __imp__sub_0016E700(ctx, base);
}

// The shine registers c-75..c-73 (hardware 21..23) are loaded before the
// first person list draws, from the level's material (measured on the web
// client: every gun in the cemetery's hands drew with 0.30 / 0.13 / 15, the
// pistol included, while the routines above ran outside the list). So the
// list itself starts with Veblensk's values in those registers and gives the
// level's back when it ends: the gun shines as on Veblensk, the world and the
// soldiers keep the level's own shine.
namespace {
constexpr uint32_t kShineRegister = 21;  // c-75; c-74 and c-73 follow
std::array<std::array<float, 4>, 3> g_level_shine{};
bool g_shine_swapped = false;
}  // namespace

// The light on the gun in the hands. Daylight missions outside Veblensk are up
// to 2.7x brighter and turn dark grey guns silver: in TDM arenas and Co-op
// missions outside Veblensk the gun models draw with their light (c-94..c-91,
// hardware 2..5) scaled down to Veblensk's level. The world keeps its own light.
namespace game::mp::viewmodel {
void BeginList() {
    drawing.store(true, std::memory_order_relaxed);
    if (!MultiplayerOutsideVeblensk()) return;
    std::lock_guard<std::recursive_mutex> lock(d3d::Lock());
    auto& state = d3d::State();
    for (uint32_t i = 0; i < 3; ++i)
        std::memcpy(g_level_shine[i].data(), state.vsc[kShineRegister + i].data(), 16);
    std::memcpy(state.vsc[kShineRegister].data(), kShine, 16);
    std::memcpy(state.vsc[kShineRegister + 1].data(), kReflection, 16);
    for (int c = 0; c < 4; ++c) state.vsc[kShineRegister + 2][c] = kExponent;
    state.vsc_version++;
    g_shine_swapped = true;
}
void EndList() {
    drawing.store(false, std::memory_order_relaxed);
    if (!g_shine_swapped) return;
    g_shine_swapped = false;
    std::lock_guard<std::recursive_mutex> lock(d3d::Lock());
    auto& state = d3d::State();
    for (uint32_t i = 0; i < 3; ++i)
        std::memcpy(state.vsc[kShineRegister + i].data(), g_level_shine[i].data(), 16);
    state.vsc_version++;
}
}  // namespace game::mp::viewmodel

namespace {
constexpr float kViewmodelLight = 0.4f;

// Every light the gun models get while their list draws (registers 2..5, set
// by whichever routine lights the model) comes through the D3D layer's
// constant hook, scaled there.
void ViewmodelLightFilter(uint32_t reg, float value[4]) {
    if (reg < 2 || reg > 5 || !game::mp::viewmodel::drawing.load(std::memory_order_relaxed)) return;
    if (!MultiplayerOutsideVeblensk()) return;
    for (int c = 0; c < 3; ++c) value[c] *= kViewmodelLight;
}
const bool g_filter_installed = [] {
    d3d::SetVertexConstantFilter(&ViewmodelLightFilter);
    return true;
}();
}  // namespace
