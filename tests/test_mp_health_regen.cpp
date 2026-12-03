#include "mp_health_regen.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>

using game::mp::match::HealthRegen;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (false)
bool Near(float a, float b) { return std::abs(a - b) < 0.002f; }

int main() {
    {
        HealthRegen clock;
        clock.Damaged(1000);
        CHECK(clock.Advance(5999, 40, true) == 40);
        CHECK(clock.Advance(6000, 40, true) == 40);
        CHECK(Near(clock.Advance(6100, 40, true), 41));
        // Damage restarts the whole delay, including damage during healing.
        clock.Damaged(6100);
        CHECK(clock.Advance(11100, 20, true) == 20);
        CHECK(Near(clock.Advance(11200, 20, true), 21));
    }
    {
        // A frame straddling the boundary heals only for its eligible part.
        HealthRegen clock;
        clock.Damaged(0);
        CHECK(clock.Advance(4950, 40, true) == 40);
        CHECK(Near(clock.Advance(5050, 40, true), 40.5f));
    }
    {
        // The rate is independent of common frame rates (updates <= 250 ms).
        auto recover = [](uint64_t step) {
            HealthRegen clock; clock.Damaged(0);
            float hp = 40;
            for (uint64_t now = step; now < 8000; now += step) hp = clock.Advance(now, hp, true);
            return clock.Advance(8000, hp, true);
        };
        CHECK(Near(recover(10), 70));
        CHECK(Near(recover(16), 70));
        CHECK(Near(recover(33), 70));
        CHECK(Near(recover(100), 70));
    }
    {
        HealthRegen clock; clock.Damaged(0);
        CHECK(clock.Advance(10000, 25, false) == 25); // off/waiting/unloaded
        CHECK(Near(clock.Advance(10100, 25, true), 26)); // no stored 5 s of healing
        CHECK(clock.Advance(10200, 26, false) == 26);
        CHECK(Near(clock.Advance(10300, 26, true), 27));
        // A long engine stall cannot instantly restore all missing health.
        CHECK(Near(clock.Advance(100000, 27, true), 29.5f));
    }
    {
        HealthRegen clock; clock.Damaged(0);
        clock.Advance(5000, 99, true);
        CHECK(clock.Advance(5250, 99, true) == 100);
        CHECK(clock.Advance(5500, 100, true) == 100);
        CHECK(clock.Advance(5750, 0, true) == 0); // no resurrection
        CHECK(clock.Advance(6000, -1, true) == -1);
        CHECK(std::isnan(clock.Advance(6250, std::numeric_limits<float>::quiet_NaN(), true)));
        clock.Reset(7000); // new life/checkpoint/session cannot inherit a timer
        CHECK(clock.Advance(11999, 60, true) == 60);
        CHECK(clock.Advance(12000, 60, true) == 60);
        CHECK(Near(clock.Advance(12100, 60, true), 61));
        CHECK(clock.Advance(100, 61, true) == 61); // backward clock resets safely
        CHECK(clock.Advance(5100, 61, true) == 61);
    }
    std::puts("Health regeneration: delay, damage reset, rate, eligibility, cap and lifecycle passed");
}
