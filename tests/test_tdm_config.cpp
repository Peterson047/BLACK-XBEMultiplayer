#include "net/tdm/server_config.h"
#include <cassert>
#include <fstream>
#include <iostream>
#include <iterator>

using namespace net::tdm;

std::string Replace(std::string value, const std::string& from, const std::string& to) {
    const auto offset = value.find(from);
    assert(offset != std::string::npos);
    value.replace(offset, from.size(), to);
    return value;
}
int main() {
    std::ifstream file("config/tdm/server.example.toml");
    assert(file);
    const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    auto parsed = ParseServerConfig(text);
    assert(parsed.config && parsed.error.empty());
    assert(parsed.config->port == 1508 && parsed.config->admins.empty());
    ServerConfigStore store;
    assert(!store.Current());
    assert(!store.Load("invalid TOML!").empty() && !store.Current());
    assert(store.Load(text).empty());
    assert(store.Revision() == 1);
    assert(store.Load(text).empty() && store.Revision() == 1);
    const auto previous = store.Current();
    for (const auto& invalid : {
        Replace(text, "port = 1508", "port = 0"),
        Replace(text, "port = 1508", "port = 65536"),
        Replace(text, "port = 1508", "port = 1508.0"),
        Replace(text, "port = 1508", "port = true"),
        Replace(text, "127.0.0.1", "256.0.0.1"),
        Replace(text, "127.0.0.1", "127.0.0.1:1508"),
        Replace(text, "config_version = 1", "config_version = 2"),
        Replace(text, "capacity = 8", "capacity = 9"),
        Replace(text, "map = 1", "map = 2"),
        Replace(text, "keys = []", "keys = [123]"),
        Replace(text, "keys = []", "keys = [\"not-a-key\"]"),
        Replace(text, "keys = []", "keys = [\"" + std::string(64, '0') + "\"]"),
        Replace(text, "keys = []", "keys = [\"" + std::string(64, 'g') + "\"]"),
        Replace(text, "keys = []", "keys = [\"" + std::string(64, 'a') + "\",\"" + std::string(64, 'A') + "\"]"),
        Replace(text, "keys = []", "keys = []\nunknown = 7"),
        Replace(text, "private_key =", "private_keey ="),
        std::string(65537, ' '),
        text + "\n[server]\nport=12\n"
    }) {
        assert(!store.Load(invalid).empty());
        assert(store.Current() == previous && store.Revision() == 1);
    }
    const auto configured = Replace(text, "keys = []", "keys = [\"" + std::string(64, 'a') + "\"]");
    assert(store.Load(configured).empty());
    assert(store.Current()->admins.size() == 1 && store.Revision() == 2);
    for (const auto& restart_only : {
        Replace(configured, "port = 1508", "port = 1509"),
        Replace(configured, "127.0.0.1", "0.0.0.0"),
        Replace(configured, "identity/server.key", "identity/other.key"),
        Replace(configured, "identity/server.crt", "identity/other.crt"),
        Replace(configured, "identity/client-ca.crt", "identity/other-ca.crt")
    }) {
        assert(!store.Load(restart_only).empty());
        assert(store.Current() == ParseServerConfig(configured).config && store.Revision() == 2);
    }
    assert(store.Current()->admins[0].bytes[0] == 0xaa);

    ServerRunId run; run.bytes[0] = 1;
    Participants participants(run);
    PrincipalId administrator = store.Current()->admins[0];
    PrincipalId ordinary; ordinary.bytes[0] = 3;
    const auto admin = participants.AdmitVerified(administrator);
    const auto player = participants.AdmitVerified(ordinary);
    assert(admin.ref && player.ref);
    assert(store.AllowsAdmin(participants, *admin.ref));
    assert(!store.AllowsAdmin(participants, *player.ref));
    const auto invalid_reload = Replace(configured, "keys = [", "unknown = [");
    assert(!store.Load(invalid_reload).empty());
    assert(store.Revision() == 2 && store.AllowsAdmin(participants, *admin.ref));
    assert(store.Load(text).empty());
    assert(store.Revision() == 3 && store.Current()->admins.empty());
    assert(!store.AllowsAdmin(participants, *admin.ref));
    assert(store.Load(configured).empty() && store.Revision() == 4);
    assert(store.AllowsAdmin(participants, *admin.ref));
    auto detached = store.Current();
    detached->admins.clear();
    assert(store.AllowsAdmin(participants, *admin.ref));
    AdminPolicy policy;
    assert(!policy.Allows(participants, *admin.ref)); // default denial
    assert(policy.Replace(store.Current()->admins));
    assert(policy.Allows(participants, *admin.ref));
    assert(!policy.Allows(participants, *player.ref));
    const std::array<PrincipalId, 2> duplicate{administrator, administrator};
    assert(!policy.Replace(duplicate));
    assert(policy.Allows(participants, *admin.ref)); // invalid reload preserves policy
    assert(policy.Replace({})); // revocation applies to next authorization
    assert(!policy.Allows(participants, *admin.ref));
    assert(policy.Replace(store.Current()->admins));
    assert(participants.Remove(*admin.ref));
    auto replacement = participants.AdmitVerified(PrincipalId{{4}});
    assert(replacement.ref && replacement.ref->slot == admin.ref->slot);
    assert(!policy.Allows(participants, *admin.ref));
    assert(!policy.Allows(participants, *replacement.ref));
    std::cout << "TDM config/Admin: strict schema, staged reload, default denial and revocation passed\n";
}
