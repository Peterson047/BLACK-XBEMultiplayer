#include "net/tdm/combat_binding.h"

#include <cassert>
#include <cstdio>
#include <limits>
#include <type_traits>

using namespace net::tdm;
using namespace net::tdm::combat;

namespace {
ServerRunId Run(uint8_t value) { ServerRunId run; run.bytes[0]=value; return run; }
PrincipalId Principal(uint8_t value) { PrincipalId principal; principal.bytes[0]=value; return principal; }
ParticipantRef Admit(Participants& registry,uint8_t principal) {
    const auto admission=registry.AdmitVerified(Principal(principal));
    assert(admission.status==AdmissionStatus::Accepted && admission.ref);
    return *admission.ref;
}
size_t Count(const std::array<std::optional<BoundState>,kClientCapacity>& snapshot) {
    size_t count=0; for(const auto& entry:snapshot) if(entry) ++count; return count;
}
void Expect(const BoundShotResult& result,BindingStatus binding,std::optional<ShotStatus> combat={}) {
    assert(result.binding==binding && result.combat==combat);
}
}

int main() {
    static_assert(!std::is_copy_constructible_v<Bindings>);
    static_assert(!std::is_move_constructible_v<Bindings>);
    static_assert(!std::is_constructible_v<Bindings,Participants&&>);
    static_assert(!std::is_constructible_v<Bindings,const Participants&&>);
    Participants registry(Run(1));
    Bindings bindings(registry);
    auto a=Admit(registry,1),b=Admit(registry,2);
    auto wrong_run=a; wrong_run.run=Run(2);
    auto wrong_slot=a; wrong_slot.slot=b.slot;
    assert(!bindings.SpawnBinding(wrong_run,Team::BlackOps,100));
    assert(!bindings.SpawnBinding(wrong_slot,Team::BlackOps,100));
    assert(!bindings.Resolve(wrong_run) && !bindings.Resolve(wrong_slot));
    assert(!bindings.SpawnBinding(a,Team::BlackOps,0));
    assert(!bindings.SpawnBinding(a,Team::BlackOps,std::numeric_limits<float>::quiet_NaN()));
    assert(Count(bindings.Snapshot())==0);

    auto life_a=*bindings.SpawnBinding(a,Team::BlackOps,100);
    auto life_b=*bindings.SpawnBinding(b,Team::SeventhWave,80);
    assert(life_a.entity!=life_b.entity);
    assert(!bindings.SpawnBinding(a,Team::SeventhWave,500));
    assert(bindings.Resolve(a)->life==life_a && bindings.Resolve(a)->health==100);
    assert(Count(bindings.Snapshot())==2);
    Expect(bindings.ApplyResolvedShot(wrong_run,{life_a,1,Impact::Hit,life_b,10}),BindingStatus::InvalidParticipant);
    Expect(bindings.ApplyResolvedShot(wrong_slot,{life_a,1,Impact::Hit,life_b,10}),BindingStatus::InvalidParticipant);
    Expect(bindings.ApplyResolvedShot(a,{life_b,1,Impact::Hit,life_a,10}),BindingStatus::StaleLife);
    Expect(bindings.ApplyResolvedShot(a,{{EntityId{999},1},1,Impact::Hit,life_b,10}),BindingStatus::StaleLife);
    assert(bindings.Resolve(a)->last_sequence==0 && bindings.Resolve(b)->health==80);

    Expect(bindings.ApplyResolvedShot(a,{life_a,1,Impact::Hit,life_b,20}),BindingStatus::Resolved,ShotStatus::Hit);
    assert(bindings.Resolve(b)->health==60 && bindings.Resolve(a)->health==100);
    Expect(bindings.ApplyResolvedShot(a,{life_a,1,Impact::Hit,life_b,20}),BindingStatus::Resolved,ShotStatus::InvalidSequence);
    assert(bindings.Resolve(b)->health==60);
    assert(!bindings.SpawnBinding(a,Team::BlackOps,100));
    assert(bindings.Resolve(a)->last_sequence==1); // Duplicate binding never resets sequence or health.

    // Every const lookup and action rejects a removed owner before any sweep.
    assert(registry.Remove(b));
    assert(!bindings.Resolve(b) && Count(bindings.Snapshot())==1);
    Expect(bindings.ApplyResolvedShot(b,{life_b,1,Impact::Hit,life_a,10}),BindingStatus::InvalidParticipant);
    Expect(bindings.ApplyResolvedShot(a,{life_a,2,Impact::Hit,life_b,10}),BindingStatus::InvalidTarget);
    assert(bindings.Resolve(a)->last_sequence==1);
    assert(!bindings.Respawn(b,life_b));
    assert(bindings.SweepDisconnected()==1 && bindings.SweepDisconnected()==0);
    const auto reconnected_b=Admit(registry,2);
    assert(reconnected_b.slot==b.slot && reconnected_b.connection>b.connection);
    const auto new_b=*bindings.SpawnBinding(reconnected_b,Team::SeventhWave,80);
    assert(new_b.entity!=life_b.entity && bindings.Resolve(reconnected_b)->health==80);
    assert(!bindings.Unbind(b));
    assert(bindings.Resolve(reconnected_b)->life==new_b);
    Expect(bindings.ApplyResolvedShot(a,{life_a,2,Impact::Hit,life_b,10}),BindingStatus::InvalidTarget);
    Expect(bindings.ApplyResolvedShot(b,{life_b,1,Impact::Hit,life_a,10}),BindingStatus::InvalidParticipant);

    Expect(bindings.ApplyResolvedShot(a,{life_a,2,Impact::Hit,new_b,100}),BindingStatus::Resolved,ShotStatus::Killed);
    Expect(bindings.ApplyResolvedShot(reconnected_b,{new_b,1,Impact::Miss,{},0}),BindingStatus::Resolved,ShotStatus::DeadShooter);
    assert(!bindings.Respawn(a,life_a));
    const auto respawned_b=*bindings.Respawn(reconnected_b,new_b);
    assert(respawned_b.entity==new_b.entity && respawned_b.generation==new_b.generation+1);
    assert(bindings.Resolve(reconnected_b)->health==80 && bindings.Resolve(reconnected_b)->last_sequence==0);
    assert(!bindings.Respawn(reconnected_b,new_b));
    Expect(bindings.ApplyResolvedShot(reconnected_b,{new_b,1,Impact::Miss,{},0}),BindingStatus::StaleLife);
    Expect(bindings.ApplyResolvedShot(a,{life_a,3,Impact::Hit,new_b,10}),BindingStatus::InvalidTarget);
    Expect(bindings.ApplyResolvedShot(reconnected_b,{respawned_b,1,Impact::Miss,{},0}),BindingStatus::Resolved,ShotStatus::Miss);

    // A delayed disconnect can release its own orphan but never a replacement.
    assert(registry.Remove(reconnected_b));
    assert(bindings.Unbind(reconnected_b));
    assert(!bindings.Unbind(reconnected_b));
    auto replacement_b=Admit(registry,3);
    const auto replacement_life=*bindings.SpawnBinding(replacement_b,Team::SeventhWave,100);
    assert(!bindings.Unbind(reconnected_b));
    assert(bindings.Resolve(replacement_b)->life==replacement_life);

    // Map reset preserves authenticated connections and monotonic entity IDs.
    const auto connection_snapshot=registry.Snapshot();
    assert(bindings.ResetMap()==2 && bindings.ResetMap()==0);
    assert(registry.Snapshot()==connection_snapshot && registry.Size()==2);
    assert(!bindings.Resolve(a) && !bindings.Resolve(replacement_b));
    assert(Count(bindings.Snapshot())==0);
    Expect(bindings.ApplyResolvedShot(a,{life_a,3,Impact::Miss,{},0}),BindingStatus::Unbound);
    const auto map_a=*bindings.SpawnBinding(a,Team::BlackOps,100);
    const auto map_b=*bindings.SpawnBinding(replacement_b,Team::SeventhWave,100);
    assert(map_a.entity.value>replacement_life.entity.value && map_b.entity.value>map_a.entity.value);
    assert(bindings.Resolve(a)->last_sequence==0);
    Expect(bindings.ApplyResolvedShot(a,{life_a,1,Impact::Miss,{},0}),BindingStatus::StaleLife);
    Expect(bindings.ApplyResolvedShot(a,{map_a,1,Impact::Hit,replacement_life,10}),BindingStatus::InvalidTarget);
    Expect(bindings.ApplyResolvedShot(a,{map_a,1,Impact::Hit,map_b,10}),BindingStatus::Resolved,ShotStatus::Hit);

    // Full occupancy and repeated stale-owner cleanup must not leak entities.
    for(uint8_t principal=4;registry.Size()<kClientCapacity;++principal) {
        const auto ref=Admit(registry,principal);
        assert(bindings.SpawnBinding(ref,Team::BlackOps,100));
    }
    assert(Count(bindings.Snapshot())==kClientCapacity);
    const auto full=registry.Snapshot();
    const auto removed=full.back()->ref;
    assert(registry.Remove(removed));
    const auto reused=Admit(registry,50);
    assert(reused.slot==removed.slot && reused!=removed);
    // SpawnBinding sweeps orphaned entities, freeing the capacity itself.
    assert(bindings.SpawnBinding(reused,Team::SeventhWave,100));
    assert(!bindings.Unbind(removed) && bindings.Resolve(reused));
    assert(Count(bindings.Snapshot())==kClientCapacity && bindings.SweepDisconnected()==0);
    assert(bindings.ResetMap()==kClientCapacity);
    for(const auto& participant:registry.Snapshot())
        if(participant) assert(bindings.SpawnBinding(participant->ref,Team::BlackOps,100));
    assert(Count(bindings.Snapshot())==kClientCapacity);
    std::puts("TDM combat binding: current authenticated references, exclusive entities, disconnect/reconnect, life and map reset passed");
}
