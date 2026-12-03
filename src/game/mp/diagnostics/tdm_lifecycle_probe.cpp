#include "tdm_lifecycle_probe.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>

#include "core/log.h"
#include "mp_puppet.h"
#include "tdm_native_session.h"
#include "xdk/hle.h"

namespace game::tdm::lifecycle {
namespace {
using Clock = std::chrono::steady_clock;
std::atomic<unsigned> requests{0}, teardowns{0}, detached{0}, recreated{0}, failures{0}, settled{0};
// Engine-thread state. Never infer a new load from a changed pointer: pools may
// reuse both the manager and actor addresses after a real native teardown.
bool seen=false, armed=false, awaiting_teardown=false, awaiting_recreation=false;
unsigned stable_frames=0;
Clock::time_point ready_at;
std::array<uint32_t,2> animations{};

bool Enabled() {
    static const bool requested=[] {
        const char* value=std::getenv("BLACK_TDM_PROBE_LIFECYCLE");
        return value && std::strcmp(value,"1")==0;
    }();
    return requested && native_session::Enabled();
}
void Fail(const char* reason) {
    ++failures;
    LOGE("tdm_lifecycle: result=failed reason=%s",reason);
}
}

void ObserveProxies(const Bodies& bodies) {
    if (!Enabled() || !bodies[0] || !bodies[1]) return;
    coop::Body::NativeSnapshot snapshots[2];
    if (!bodies[0]->SnapshotNativeBody(&snapshots[0]) ||
        !bodies[1]->SnapshotNativeBody(&snapshots[1])) return;
    if (awaiting_teardown) return;
    if (!seen || awaiting_recreation) {
        if (awaiting_recreation) {
            bool fresh=true;
            for (unsigned i=0;i<2;++i) {
                const auto& report=snapshots[i].procedural;
                fresh=fresh && report.frames<=2 && report.own_writes<=3 &&
                      !report.death_active && !report.reloading && report.shots==0 &&
                      snapshots[i].animation==animations[i];
            }
            if (!fresh) Fail("recreated_context_not_fresh_or_animation_storage_changed");
            ++recreated;
            LOGI("tdm_lifecycle: phase=recreated cycle=%u fresh=%u actor_a=%08X actor_b=%08X anim_a=%08X anim_b=%08X",
                 recreated.load(),fresh?1u:0u,snapshots[0].actor,snapshots[1].actor,
                 snapshots[0].animation,snapshots[1].animation);
        } else {
            for (unsigned i=0;i<2;++i) animations[i]=snapshots[i].animation;
        }
        seen=true;
        awaiting_recreation=false;
        ready_at=Clock::now();
        stable_frames=0;
    }
    ++stable_frames;
    if (recreated.load()==2 && stable_frames==60) {
        settled.store(2);
        LOGI("tdm_lifecycle: phase=settled cycles=2 failures=%u",failures.load());
    }
    if (requests.load()<2 && stable_frames>=60 && Clock::now()-ready_at>=std::chrono::seconds(5))
        armed=true;
}

void EngineFrame() {
    if (!Enabled() || !armed || awaiting_teardown || awaiting_recreation) return;
    armed=false;
    awaiting_teardown=true;
    const unsigned cycle=++requests;
    LOGI("tdm_lifecycle: phase=restart_requested cycle=%u",cycle);
    // Same native RestartMission entry and engine-frame boundary used by the
    // existing runtime. It requests the game's state transition; no actor pool
    // release or synthetic teardown is called by this experiment.
    auto& context=kernel::CurrentContext();
    const auto saved=context;
    kernel::CallGuest(context,0x00124190,{});
    context=saved;
}

void BeforeTeardown(unsigned manager, const Bodies& bodies) {
    if (!Enabled() || !awaiting_teardown) return;
    bool attached=manager!=0;
    for (const auto& body:bodies) attached=attached && body && body->NativeBodyInManager(manager);
    if (!attached) Fail("native_teardown_without_two_attached_bodies");
    ++teardowns;
    LOGI("tdm_lifecycle: phase=native_teardown cycle=%u manager=%08X attached=%u",
         teardowns.load(),manager,attached?1u:0u);
}

void AfterTeardown(unsigned manager, const Bodies& bodies) {
    if (!Enabled() || !awaiting_teardown) return;
    bool clean=true;
    for (const auto& body:bodies) clean=clean && body && body->DetachedNativeBody();
    if (!clean) Fail("body_or_pose_binding_survived_teardown");
    else ++detached;
    LOGI("tdm_lifecycle: phase=detached cycle=%u manager=%08X clean=%u",teardowns.load(),manager,clean?1u:0u);
    awaiting_teardown=false;
    awaiting_recreation=true;
    stable_frames=0;
}

void Summary() {
    if (!Enabled()) return;
    LOGI("tdm_lifecycle: summary requests=%u teardowns=%u detached=%u recreated=%u settled=%u failures=%u",
         requests.load(),teardowns.load(),detached.load(),recreated.load(),settled.load(),failures.load());
}
}
