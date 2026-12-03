#include "mp_killfeed_pure.h"

#include <cassert>
#include <cstdio>
#include <iostream>

using namespace game::coop::pvp;

void TestKillFeedLifecycle() {
    KillFeedManager feed;
    assert(feed.Size() == 0);

    feed.Add(0, 1, "Player1", "Player2", "AK47", true, 1);
    assert(feed.Size() == 1);

    auto list = feed.Snapshot();
    assert(list.size() == 1);
    assert(list[0].killer_name == "Player1");
    assert(list[0].victim_name == "Player2");
    assert(list[0].weapon_name == "AK47");
    assert(list[0].is_headshot == true);
    assert(list[0].match_id == 1);
    assert(list[0].time_remaining == KillFeedManager::kDefaultDuration);

    // Update with 2 seconds
    feed.Update(2.0f);
    list = feed.Snapshot();
    assert(list.size() == 1);
    assert(list[0].time_remaining == 3.0f);

    // Add another kill
    feed.Add(1, 0, "Player2", "Player1", "P90", false, 1);
    assert(feed.Size() == 2);
    list = feed.Snapshot();
    // Newest at index 0
    assert(list[0].killer_name == "Player2");
    assert(list[0].weapon_name == "P90");
    assert(list[0].is_headshot == false);
    assert(list[1].killer_name == "Player1");

    // Advance 3.5 seconds (first kill expires, second kill remains)
    feed.Update(3.5f);
    list = feed.Snapshot();
    assert(list.size() == 1);
    assert(list[0].killer_name == "Player2");

    // Advance 2 more seconds -> all expired
    feed.Update(2.0f);
    assert(feed.Size() == 0);

    std::cout << "test_coop_killfeed: TestKillFeedLifecycle passed" << std::endl;
}

void TestKillFeedMaxEntries() {
    KillFeedManager feed;
    for (int i = 0; i < 10; ++i) {
        feed.Add(0, 1, "Killer", "Victim", "MP5", false, 1);
    }
    assert(feed.Size() == KillFeedManager::kMaxEntries);
    assert(feed.Size() == 5);

    feed.Clear();
    assert(feed.Size() == 0);
    std::cout << "test_coop_killfeed: TestKillFeedMaxEntries passed" << std::endl;
}

void TestLookupWeaponName() {
    assert(LookupWeaponName(6) == "AK47");
    assert(LookupWeaponName(10) == "P90");
    assert(LookupWeaponName(13) == "M16 A2");
    assert(LookupWeaponName(0xFFFF) == "Boundary");
    assert(LookupWeaponName(9999) == "Unknown");
    std::cout << "test_coop_killfeed: TestLookupWeaponName passed" << std::endl;
}

int main() {
    TestKillFeedLifecycle();
    TestKillFeedMaxEntries();
    TestLookupWeaponName();
    std::cout << "coop killfeed pure tests: all passed" << std::endl;
    return 0;
}
