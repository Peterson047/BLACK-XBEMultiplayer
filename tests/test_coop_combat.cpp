// Standalone test of the pure decisions of the co-op's stage 3
// (docs/COOP-ETAPA3-IA-DANO-GATILHOS.md): the PartnerHurt event, the radial
// dedupe ring and the choice of a trigger's participant. No game, no network.
// Build: clang++ -std=c++20 -Isrc -Isdk/runtime tests/test_coop_combat.cpp \
//        -o /tmp/test_coop_combat && /tmp/test_coop_combat
#include "mp_combat_pure.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>

using namespace game::coop::combat;

namespace {

[[noreturn]] void Fail(const char* message, int line) {
    throw std::runtime_error(std::string("line ") + std::to_string(line) + ": " + message);
}

#define CHECK(expr) do { if (!(expr)) Fail(#expr, __LINE__); } while (false)

Hurt MakeBullet() {
    Hurt h;
    h.kind = HurtKind::kBullet;
    h.damage = 37.5f;
    h.pos[0] = -70.0f; h.pos[1] = 1.3f; h.pos[2] = 25.0f;
    h.dir[0] = 0.0f; h.dir[1] = 0.0f; h.dir[2] = 1.0f;
    h.flags = 0x21;
    h.part = 3;
    h.weapon = 0x1234;
    h.shooter_a = 0xA0006B00;
    h.shooter_b = 0x54461526;
    h.shooter_generation = 17;
    h.shooter_type = 1;
    h.shooter_pos[0] = -60.0f; h.shooter_pos[1] = 0.2f; h.shooter_pos[2] = 30.0f;
    h.frame = 9000;
    return h;
}

void TestRoundTrip() {
    const Hurt h = MakeBullet();
    net::coop::EventState s;
    PackHurt(h, &s);
    CHECK(s.event_type == 24);
    CHECK(s.event_type == static_cast<uint8_t>(net::coop::EventType::PartnerHurt));
    CHECK(s.damage_type == 1);
    CHECK(s.extra == 9000);
    Hurt back;
    CHECK(UnpackHurt(s, &back));
    CHECK(back.kind == HurtKind::kBullet);
    CHECK(back.damage == h.damage);
    CHECK(back.part == 3);
    CHECK(back.weapon == 0x1234);
    CHECK(back.flags == 0x21);
    CHECK(back.shooter_a == h.shooter_a && back.shooter_b == h.shooter_b);
    CHECK(back.shooter_generation == 17 && back.shooter_type == 1);
    for (int i = 0; i < 3; ++i) {
        CHECK(back.pos[i] == h.pos[i]);
        CHECK(back.dir[i] == h.dir[i]);
        CHECK(back.shooter_pos[i] == h.shooter_pos[i]);
    }

    Hurt radial;
    radial.kind = HurtKind::kRadial;
    radial.damage = 400.0f;
    radial.radius = 6.0f;
    radial.type = 2;
    radial.flags = 1;
    PackHurt(radial, &s);
    CHECK(UnpackHurt(s, &back));
    CHECK(back.kind == HurtKind::kRadial && back.radius == 6.0f && back.type == 2 && back.flags == 1);
    CHECK(std::string(HurtKindName(back.kind)) == "radial");
}

void TestRefusals() {
    net::coop::EventState s;
    Hurt back;
    PackHurt(MakeBullet(), &s);
    net::coop::EventState t = s;
    t.event_type = 22;
    CHECK(!UnpackHurt(t, &back));  // not a PartnerHurt
    t = s; t.damage_type = 0;
    CHECK(!UnpackHurt(t, &back));
    t = s; t.damage_type = 4;
    CHECK(!UnpackHurt(t, &back));
    t = s; t.value = 0.0f;
    CHECK(!UnpackHurt(t, &back));
    t = s; t.value = -3.0f;
    CHECK(!UnpackHurt(t, &back));
    t = s; t.value = std::numeric_limits<float>::quiet_NaN();
    CHECK(!UnpackHurt(t, &back));
    t = s; t.value = 1.0e9f;
    CHECK(!UnpackHurt(t, &back));
    t = s; t.pos[1] = std::numeric_limits<float>::infinity();
    CHECK(!UnpackHurt(t, &back));
    t = s; t.radius = -1.0f;
    CHECK(!UnpackHurt(t, &back));
    t = s; t.activation.transform[2] = 1.0e7f;
    CHECK(!UnpackHurt(t, &back));
}

void TestDirection() {
    const float a[3] = {0.0f, 0.0f, 0.0f};
    const float b[3] = {3.0f, 0.0f, 4.0f};
    float d[3];
    DirectionFrom(a, b, d);
    CHECK(std::fabs(d[0] - 0.6f) < 1e-6f && std::fabs(d[2] - 0.8f) < 1e-6f);
    DirectionFrom(a, a, d);
    CHECK(d[0] == 0.0f && d[1] == 1.0f && d[2] == 0.0f);
}

void TestModes() {
    CHECK(ParseRadialMode(nullptr) == RadialMode::kDedupe);
    CHECK(ParseRadialMode("") == RadialMode::kDedupe);
    CHECK(ParseRadialMode("host") == RadialMode::kHost);
    CHECK(ParseRadialMode("local") == RadialMode::kLocal);
    CHECK(ParseRadialMode("dedupe") == RadialMode::kDedupe);
    CHECK(ParseRadialMode("other") == RadialMode::kDedupe);
    CHECK(std::string(RadialModeName(RadialMode::kHost)) == "host");
}

void TestRing() {
    RadialRing ring;
    const float car[3] = {10.0f, 0.0f, 10.0f};
    const float near[3] = {11.5f, 0.5f, 10.5f};
    const float far[3] = {14.0f, 0.0f, 10.0f};
    // Nothing felt yet: nothing matches.
    CHECK(!ring.TakeLocal(car, 1000));
    CHECK(!ring.TakeHost(car, 1000));
    // The guest felt the car first; the host's event 0.8 s later is the same one.
    ring.NoteLocal(car, 1000);
    CHECK(ring.TakeLocal(near, 1800));
    // Consumed: the same explosion is not matched twice.
    CHECK(!ring.TakeLocal(near, 1800));
    // The host's came first; the guest's own delivery is dropped.
    ring.NoteHost(car, 5000);
    CHECK(!ring.TakeHost(far, 5100));  // 4 units away: another explosion
    CHECK(ring.TakeHost(near, 5100));
    // Too late: past the window.
    ring.NoteLocal(car, 9000);
    CHECK(!ring.TakeLocal(car, 10501));
    // Inside the window, even with clocks a little out of order.
    ring.NoteLocal(car, 20000);
    CHECK(ring.TakeLocal(car, 19900));
    // Two barrels side by side pair one to one.
    ring.NoteLocal(car, 30000);
    ring.NoteLocal(near, 30010);
    CHECK(ring.TakeLocal(car, 30200));
    CHECK(ring.TakeLocal(car, 30200));
    CHECK(!ring.TakeLocal(car, 30200));
    // The ring forgets the oldest: eight places.
    for (int i = 0; i < RadialRing::kSize + 2; ++i) {
        const float at[3] = {100.0f + 10.0f * i, 0.0f, 0.0f};
        ring.NoteHost(at, 40000);
    }
    const float first[3] = {100.0f, 0.0f, 0.0f};
    const float last[3] = {100.0f + 10.0f * (RadialRing::kSize + 1), 0.0f, 0.0f};
    CHECK(!ring.TakeHost(first, 40000));
    CHECK(ring.TakeHost(last, 40000));
    ring.Clear();
    CHECK(!ring.TakeHost(last, 40000));
}

void TestParticipant() {
    // No pawn, or a zone: the protagonist.
    CHECK(ChooseParticipant(1, true, false, false, 100.0f, 1.0f) == 0);
    CHECK(ChooseParticipant(1, false, true, true, 100.0f, 1.0f) == 0);
    // Not inside: the nearer one.
    CHECK(ChooseParticipant(0, false, false, true, 100.0f, 1.0f) == 1);
    CHECK(ChooseParticipant(1, false, false, true, 1.0f, 100.0f) == 0);
    // A tie is the protagonist's.
    CHECK(ChooseParticipant(-1, false, false, true, 4.0f, 4.0f) == 0);
    // Inside: sticky, whoever is nearer now.
    CHECK(ChooseParticipant(1, true, false, true, 1.0f, 100.0f) == 1);
    CHECK(ChooseParticipant(0, true, false, true, 100.0f, 1.0f) == 0);
    // Inside with no participant known yet (the flag came from before): nearest.
    CHECK(ChooseParticipant(-1, true, false, true, 100.0f, 1.0f) == 1);

    const float a[3] = {0.0f, 0.0f, 0.0f};
    const float b[3] = {2.0f, 0.0f, 2.0f};
    const float c[3] = {30.0f, 0.0f, 0.0f};
    CHECK(!SweepTooLong(a, b));
    CHECK(SweepTooLong(a, c));
    const float nan[3] = {std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f};
    CHECK(SweepTooLong(a, nan));
}

void TestPush() {
    const float host[3] = {0.0f, 0.0f, 0.0f};
    const float player[3] = {1.0f, 0.0f, 0.0f};
    Push push;
    const float still[3] = {0.01f, 0.0f, 0.0f};
    CHECK(!PushOf(host, still, player, &push));  // under the threshold
    const float moved[3] = {-0.1f, 0.5f, 0.0f};  // the height is not a push
    CHECK(PushOf(host, moved, player, &push));
    CHECK(push.dir[0] == -1.0f && push.dir[1] == 0.0f && push.dir[2] == 0.0f);
    CHECK(std::fabs(push.strength - 40.0f) < 1e-3f);
    const float far_player[3] = {10.0f, 0.0f, 0.0f};
    CHECK(!PushOf(host, moved, far_player, &push));  // nobody near it
    const float big[3] = {0.0f, 0.0f, 1.5f};
    CHECK(PushOf(host, big, player, &push) && push.strength == kPushMax);
    const float tiny[3] = {0.0f, 0.0f, 0.03f};
    CHECK(PushOf(host, tiny, player, &push) && push.strength == kPushMin);
    const float jump[3] = {5.0f, 0.0f, 0.0f};
    CHECK(!PushOf(host, jump, jump, &push));  // a teleport, not a push
}

}  // namespace

int main() {
    try {
        TestRoundTrip();
        TestRefusals();
        TestDirection();
        TestModes();
        TestRing();
        TestParticipant();
        TestPush();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "coop combat test FAILED: %s\n", e.what());
        return 1;
    }
    puts("coop combat test passed");
    return 0;
}
