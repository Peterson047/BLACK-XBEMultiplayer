#include "tdm_runtime.h"
#include "tdm_client_runtime.h"
#include "tdm_native_session.h"
#include "tdm_shot_probe.h"
#include "tdm_combat_probe.h"
#include "tdm_lifecycle_probe.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <limits>
#include <random>
#include <vector>

#include "core/log.h"
#include "coop_mission.h"
#include "mp_puppet.h"
#include "mp_world.h"
#include "layout.h"
#include "net/tdm/participants.h"
#include "xdk/hle.h"
#include "common/dev_hooks.h"
#include "mp_map_registry.h"

namespace game::tdm::native_session {
namespace {
std::atomic<bool> enabled{false};
std::atomic<uint64_t> pumps{0}, engine_ticks{0}, collision_queries{0}, collision_hits{0}, blocked{0};
std::atomic<uint32_t> observed_frame{0}, stage{0};
const char* StageName(uint32_t value) {
    switch (value) {
    case 0: return "awaiting_world_hook";
    case 1: return "awaiting_world";
    case 2: return "unexpected_map";
    case 3: return "awaiting_objectives";
    case 4: return "observing";
    }
    return "invalid";
}
std::unique_ptr<net::tdm::Participants> participants; // main-thread owner only
std::chrono::steady_clock::time_point started, next_report;
// The following state is only touched by the engine thread.
uint32_t scratch = 0, previous_world = 0, previous_frame = 0, last_hook_frame = 0;
bool have_frame = false;
std::atomic<bool> proxy_mode{false};
std::atomic<uint64_t> proxy_samples{0}, proxy_failures{0};
std::array<std::unique_ptr<game::coop::Body>, 2> proxies;
float anchor[3]{}, lateral[2]{1, 0};
bool have_anchor = false;

// Cosmetic input timeline. Time advances only with the native world clock.
struct TransitionTrial {
    float started = -1;
    std::atomic<uint32_t> evidence{0};
    std::atomic<uint64_t> samples{0}, failures{0};
} transition;
constexpr uint32_t kTransitionEvidence = 0x7ff;
bool ShotsEnabled() {
    static const bool requested=[] {
        const char* value=std::getenv("BLACK_TDM_PROBE_SHOTS");
        return value && std::strcmp(value,"1")==0;
    }();
    return requested;
}
bool CombatEnabled() {
    static const bool requested=[] {
        const char* value=std::getenv("BLACK_TDM_PROBE_COMBAT");
        return value && std::strcmp(value,"1")==0;
    }();
    return requested;
}
bool TransitionsEnabled() {
    static const bool value = [] {
        const char* setting = std::getenv("BLACK_TDM_PROBE_TRANSITIONS");
        return setting && std::strcmp(setting, "1") == 0;
    }();
    return value;
}
// Match observation to the map selected for this session.
uint8_t ExpectedNativeLevel() {
    return game::mp::map::ActiveMap()->native_level_index;
}
bool SameReport(const game::coop::pose_layer::Report& a,
                const game::coop::pose_layer::Report& b) {
    return a.frames == b.frames && a.own_writes == b.own_writes &&
        a.crouch == b.crouch && a.pitch == b.pitch && a.recoil == b.recoil &&
        a.reload == b.reload && a.reload_time == b.reload_time && a.shots == b.shots &&
        a.reloading == b.reloading && a.death_active == b.death_active &&
        a.death_held == b.death_held && a.death_generation == b.death_generation &&
        a.death_elapsed == b.death_elapsed && a.registered == b.registered;
}
float TrialTime() {
    const uint32_t world = kernel::R32(layout::kWorld);
    const float now = world ? kernel::G<float>(world + 0x20) : 0;
    if (transition.started < 0) transition.started = now;
    return std::fmax(0.f, now - transition.started);
}
void TrialMotion(unsigned body, float time, game::coop::pose_layer::BodyMotion& motion) {
    motion.generation = body == 0 ? (time >= 12.5f ? 2 : 1) : (time >= 19 ? 8 : 7);
    motion.shots = body == 0 ? (time < 2 ? 0 : time < 4 ? 1 + uint32_t((time-2)*5) : 10) :
                              (time < 6 ? 0 : time < 8 ? 1 + uint32_t((time-6)*5) : 10);
    motion.reload = body == 0 ? time >= 6 && time < 8 : time >= 2 && time < 4;
    motion.dead = body == 0 ? time >= 10 && time < 15 : time >= 16 && time < 19;
}
void CheckTransitions(float time, const game::coop::Body::NativeSnapshot& first,
                       const game::coop::Body::NativeSnapshot& second, bool isolated) {
    const auto& a = first.procedural;
    const auto& b = second.procedural;
    ++transition.samples;
    if (!isolated) ++transition.failures;
    uint32_t evidence = transition.evidence;
    if (time > 1 && time < 2 && a.recoil < .01f && b.recoil < .01f &&
        a.reload < .01f && b.reload < .01f) evidence |= 1;
    if (time > 2.5f && time < 4 && a.recoil > .15f && b.recoil < .01f &&
        b.reload > .8f && a.reload < .01f && b.reload_time > .3f) evidence |= 2;
    if (time > 5 && time < 6 && a.recoil < .01f && b.reload < .01f) evidence |= 4;
    if (time > 6.5f && time < 8 && b.recoil > .15f && a.recoil < .01f &&
        a.reload > .8f && b.reload < .01f && a.reload_time > .3f) evidence |= 8;
    if (time > 9 && time < 10 && b.recoil < .01f && a.reload < .01f) evidence |= 16;
    if (time > 11 && time < 12.5f && a.death_active && a.death_held &&
        a.death_generation == 1 && a.death_elapsed > 1 && !b.death_active) evidence |= 32;
    if (time > 15.3f && time < 16 && !a.death_active && !b.death_active && !a.death_held && !b.death_held &&
        a.frames > 0 && a.crouch > .9f && a.recoil < .01f && a.reload < .01f) evidence |= 64;
    if (time > 17 && time < 19 && b.death_active && b.death_held &&
        b.death_generation == 7 && b.death_elapsed > 1 && !a.death_active) evidence |= 128;
    if (time > 20 && !a.death_active && !b.death_active && !a.death_held && !b.death_held && b.frames > 0 &&
        b.crouch < .1f && b.recoil < .01f && b.reload < .01f) evidence |= 256;
    if (time >= 12.5f && time < 12.9f && a.death_active && !a.death_held &&
        a.death_generation == 2 && a.death_elapsed < .4f && !b.death_active) evidence |= 512;
    if (time > 14 && time < 15 && a.death_active && a.death_held &&
        a.death_generation == 2 && a.death_elapsed > 1 && !b.death_active) evidence |= 1024;
    if (evidence != transition.evidence) {
        transition.evidence = evidence;
        LOGI("tdm_probe: transitions elapsed=%.3f evidence=%u required=%u samples=%llu failures=%llu "
             "recoil=%.3f,%.3f reload=%.3f,%.3f death=%u,%u held=%u,%u generation=%u,%u",
             time, evidence, kTransitionEvidence, static_cast<unsigned long long>(transition.samples.load()),
             static_cast<unsigned long long>(transition.failures.load()), a.recoil, b.recoil, a.reload, b.reload,
             a.death_active ? 1u : 0u, b.death_active ? 1u : 0u,
             a.death_held ? 1u : 0u, b.death_held ? 1u : 0u, a.death_generation, b.death_generation);
    }
}

void TickProxies(uint32_t frame) {
    if (!proxy_mode.load()) return;
    using Body = game::coop::Body;
    for (auto& proxy : proxies) if (!proxy) proxy = Body::MakeNativeBody();
    if (!proxies[0] || !proxies[1]) return;
    if (ShotsEnabled()) { shot_probe::Observe(proxies); return; }
    if (CombatEnabled()) { combat_probe::Observe(proxies); return; }
    if (!have_anchor) return;
    Body::NativeSnapshot old_second, after_first, first, second, first_after;
    const bool had_second = proxies[1]->SnapshotNativeBody(&old_second);
    Body::NativePose pose;
    static const bool procedural = [] {
        const char* value=std::getenv("BLACK_TDM_PROBE_POSE");
        return value && std::strcmp(value,"1")==0;
    }();
    pose.procedural=procedural;
    const float trial_time = TransitionsEnabled() ? TrialTime() : 0;
    if (TransitionsEnabled()) TrialMotion(0, trial_time, pose.motion);
    pose.motion.pitch=0.4f;
    pose.motion.crouch=true;
    std::copy_n(anchor, 3, pose.position);
    pose.position[0] -= lateral[0] * 0.9f;
    pose.position[2] -= lateral[1] * 0.9f;
    // Distinct facing poses exercise different actor matrices with shared,
    // immutable character resources and separately owned animation buffers.
    pose.yaw = 0;
    if (!proxies[0]->TickNativeBody(pose)) return;
    const bool second_unchanged = !had_second ||
        (proxies[1]->SnapshotNativeBody(&after_first) && after_first.pose == old_second.pose &&
         after_first.bones == old_second.bones);
    if (!proxies[0]->SnapshotNativeBody(&first)) return;
    pose.position[0] += lateral[0] * 1.8f;
    pose.position[2] += lateral[1] * 1.8f;
    pose.yaw = 3.14159265f;
    pose.motion.pitch=-0.3f;
    pose.motion.crouch=false;
    if (TransitionsEnabled()) TrialMotion(1, trial_time, pose.motion);
    if (!proxies[1]->TickNativeBody(pose) || !proxies[1]->SnapshotNativeBody(&second) ||
        !proxies[0]->SnapshotNativeBody(&first_after)) return;
    const uint64_t bytes = sizeof(first.bones);
    const bool distinct = first.actor != second.actor && first.animation != second.animation &&
                          first.clip != second.clip &&
        (uint64_t(first.pose) + bytes <= second.pose || uint64_t(second.pose) + bytes <= first.pose);
    const bool placed = std::fabs(first.position[0] - (anchor[0] - lateral[0] * 0.9f)) < 0.05f &&
                        std::fabs(second.position[0] - (anchor[0] + lateral[0] * 0.9f)) < 0.05f &&
                        std::fabs(first.position[2] - (anchor[2] - lateral[1] * 0.9f)) < 0.05f &&
                        std::fabs(second.position[2] - (anchor[2] + lateral[1] * 0.9f)) < 0.05f;
    const auto& a=first.procedural;
    const auto& b=second.procedural;
    const bool states = !procedural || (a.own_writes>0 && b.own_writes>0 &&
        SameReport(a, first_after.procedural) &&
        (!had_second || SameReport(old_second.procedural, after_first.procedural)) &&
        (a.frames<60 || (a.crouch>0.9f && b.crouch<0.1f && a.pitch>0.3f && b.pitch < -0.2f)));
    const bool isolated = states && distinct && placed && second_unchanged && first.pose == first_after.pose &&
                          first.bones == first_after.bones;
    if (TransitionsEnabled()) CheckTransitions(trial_time, first, second, isolated);
    lifecycle::ObserveProxies(proxies);
    const uint64_t sample = ++proxy_samples;
    if (!isolated) ++proxy_failures;
    if (sample == 1 || frame % 150 == 0 || !isolated)
        LOGI("tdm_probe: proxies frame=%u samples=%llu isolated=%u actor_a=%08X actor_b=%08X "
             "anim_a=%08X anim_b=%08X clip_a=%08X clip_b=%08X pose_a=%08X pose_b=%08X "
             "x_a=%.3f x_b=%.3f procedural_pose=%s crouch=%.3f,%.3f pitch=%.3f,%.3f own=%u,%u network_participants=0",
             frame, static_cast<unsigned long long>(sample), isolated ? 1u : 0u,
             first.actor, second.actor, first.animation, second.animation, first.clip, second.clip,
             first.pose, second.pose, first.position[0], second.position[0], procedural ? "on" : "off", a.crouch,b.crouch,a.pitch,b.pitch,a.own_writes,b.own_writes);
}
}

bool Start(bool with_proxies) {
    if (Enabled()) return false;
    net::tdm::ServerRunId run;
    try {
        std::random_device random;
        for (auto& byte : run.bytes) byte = static_cast<uint8_t>(random());
        if (!run.Valid()) return false;
        participants = std::make_unique<net::tdm::Participants>(run);
    } catch (...) {
        LOGE("tdm_probe: startup failed creating run identity");
        return false;
    }
    started = next_report = std::chrono::steady_clock::now();
    proxy_mode.store(with_proxies);
    enabled.store(true, std::memory_order_release);
    LOGI("tdm_probe: role=bootstrap_probe legacy_network=offline network_participants=0 listener=none "
         "native_protagonist=unobserved independence=unproven proxies=%u", with_proxies ? 1u : 0u);
    return true;
}

bool Enabled() { return enabled.load(std::memory_order_acquire); }

void Pump() {
    if (!Enabled()) return;
    ++pumps;
    const auto now = std::chrono::steady_clock::now();
    if (now < next_report) return;
    next_report = now + std::chrono::seconds(2);
    LOGI("tdm_probe: pump=%llu elapsed_ms=%llu network_participants=%zu native_ticks=%llu "
         "native_frame=%u collision_queries=%llu collision_hits=%llu stage=%s",
         static_cast<unsigned long long>(pumps.load()),
         static_cast<unsigned long long>(std::chrono::duration_cast<std::chrono::milliseconds>(now - started).count()),
         participants->Size(), static_cast<unsigned long long>(engine_ticks.load()), observed_frame.load(),
         static_cast<unsigned long long>(collision_queries.load()), static_cast<unsigned long long>(collision_hits.load()),
         StageName(stage.load()));
}

void Summary() {
    if (!Enabled()) return;
    lifecycle::Summary();
    combat_probe::Summary();
    shot_probe::Summary();
    LOGI("tdm_probe: summary pumps=%llu native_ticks=%llu collision_queries=%llu collision_hits=%llu "
         "blocked=%llu network_participants=0 listener=none independence=unproven proxy_samples=%llu proxy_failures=%llu",
         static_cast<unsigned long long>(pumps.load()), static_cast<unsigned long long>(engine_ticks.load()),
         static_cast<unsigned long long>(collision_queries.load()), static_cast<unsigned long long>(collision_hits.load()),
         static_cast<unsigned long long>(blocked.load()), static_cast<unsigned long long>(proxy_samples.load()),
         static_cast<unsigned long long>(proxy_failures.load()));
    if (TransitionsEnabled())
        LOGI("tdm_probe: transitions_summary evidence=%u required=%u samples=%llu failures=%llu",
             transition.evidence.load(), kTransitionEvidence, static_cast<unsigned long long>(transition.samples.load()),
             static_cast<unsigned long long>(transition.failures.load()));
}

bool OwnsActor(unsigned actor) {
    if (!actor || !Enabled()) return false;
    if (runtime::OwnsActor(actor) || client_runtime::OwnsActor(actor)) return true;
    for (const auto& proxy : proxies) if (proxy && proxy->Actor() == actor) return true;
    return false;
}

void BeforeLevelTeardown(unsigned manager) {
    if (!Enabled()) return;
    runtime::BeforeLevelTeardown(manager);
    client_runtime::BeforeLevelTeardown(manager);
    lifecycle::BeforeTeardown(manager,proxies);
    for (auto& proxy : proxies) if (proxy) proxy->OnLevelTeardown(manager);
    lifecycle::AfterTeardown(manager,proxies);
    have_anchor = false;
    have_frame = false;
}

bool BlockCampaignSpawn() {
    if (!Enabled()) return false;
    ++blocked;
    return true;
}

void ObserveWorld() {
    if (!Enabled()) return;
    using namespace kernel;
    const uint32_t world = R32(layout::kWorld), game_object = R32(layout::kGame);
    if (!world || !game_object || !mem::IsCommitted(world + layout::kWorldPlayer + layout::coop::kActorHealth)) {
        stage.store(1); return;
    }
    if (G<uint8_t>(game_object + 0x2020C) != ExpectedNativeLevel()) { stage.store(2); return; }
    const auto objectives = game::coop::Mission::Get().ReadObjectives();
    if (!objectives.count || objectives.count > game::coop::kMaxObjectives) { stage.store(3); return; }
    stage.store(4);
    const uint32_t frame = R32(layout::coop::kFrameCount);
    if (have_frame && world == previous_world && frame == last_hook_frame) return;
    last_hook_frame = frame;
    const bool new_world = !have_frame || world != previous_world || frame < previous_frame;
    const uint32_t distance = frame - previous_frame;
    observed_frame.store(frame);
    ++engine_ticks;
    if (new_world) have_anchor = false;
    runtime::ObserveWorld();
    client_runtime::ObserveWorld();
    TickProxies(frame);
    if (!new_world && distance < 150) return;
    previous_world = world; previous_frame = frame; have_frame = true;
    const uint32_t player = world + layout::kWorldPlayer;
    const bool protagonist = R32(player) != 0;
    uint32_t npcs = 0;
    std::vector<uint32_t> actors;
    game::coop::World::Get().EnumerateActors(&actors);
    for (uint32_t actor : actors) {
        if (actor != player && !OwnsActor(actor) && R32(actor + layout::coop::kActorState) == 0) ++npcs;
    }
    bool hit = false;
    const char* collision = "skipped";
    float fraction = 0;
    float impact[3]{};
    const float* feet = static_cast<const float*>(HostPtr(player + layout::coop::kActorPosition));
    if (!scratch) scratch = mem::AllocSystem(0x100, 16);
    if (scratch && std::isfinite(feet[0]) && std::isfinite(feet[1]) && std::isfinite(feet[2])) {
        const float from[4] = {feet[0], feet[1] + 2, feet[2], 1};
        const float to[4] = {feet[0], feet[1] - 20, feet[2], 1};
        std::memcpy(HostPtr(scratch), from, sizeof from);
        std::memcpy(HostPtr(scratch + 16), to, sizeof to);
        std::memset(HostPtr(scratch + 32), 0, 64);
        G<float>(scratch + 64) = std::numeric_limits<float>::quiet_NaN();
        auto& ctx = CurrentContext();
        const auto saved = ctx;
        ctx.eax = scratch; ctx.ecx = scratch + 16;
        hit = (CallGuest(ctx, 0x001DAFF0, {world, 3, 0, 1, scratch + 32}) & 0xff) != 0;
        ctx = saved;
        ++collision_queries;
        collision = "miss";
        if (hit) {
            std::memcpy(impact, HostPtr(scratch + 32), sizeof impact);
            fraction = G<float>(scratch + 64);
            hit = std::isfinite(fraction) && fraction >= 0 && fraction <= 1 &&
                  std::isfinite(impact[0]) && std::isfinite(impact[1]) && std::isfinite(impact[2]);
            collision = hit ? "hit" : "invalid_result";
            if (hit) {
                ++collision_hits;
                if (!have_anchor) {
                    const float fx = G<float>(player + 0xF0), fz = G<float>(player + 0xF8);
                    const float length = std::hypot(fx, fz);
                    if (std::isfinite(length) && length > 0.1f) {
                        std::copy_n(impact, 3, anchor);
                        anchor[0] += fx / length * 4;
                        anchor[1] += 0.08f;
                        anchor[2] += fz / length * 4;
                        lateral[0] = fz / length; lateral[1] = -fx / length;
                        have_anchor = true;
                    }
                }
            }
        }
    }
    LOGI("tdm_probe: world=%08X frame=%u new_world=%u objectives=%u native_protagonist=%s "
         "enumerated_live_actors=%u blocked=%llu collision=%s fraction=%.6f hit=%.3f,%.3f,%.3f network_participants=0",
         world, frame, new_world ? 1u : 0u, objectives.count, protagonist ? "present" : "absent",
         npcs, static_cast<unsigned long long>(blocked.load()), collision, fraction,
         impact[0], impact[1], impact[2]);
}
} // namespace game::tdm::native_session
