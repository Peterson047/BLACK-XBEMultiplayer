#include "game/mp/server/mp_server.h"

#include "net/network.h"
#include "mp_match.h"
#include "mp_mode_manager.h"
#include "mp_adapter.h"
#include "common/host.h"
#include "core/log.h"

#include <toml++/toml.hpp>
#include "mp_map_registry.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace game::mp::server {
namespace {
void SetRotation(const std::vector<uint8_t>& maps, uint8_t current);  // below, with the rotation

struct Config {
    std::string name;
    std::string password;
    std::vector<std::string> motd;
    uint32_t max_players = net::kMaxPlayers - 1;
    uint32_t frag_limit = 0, time_limit_min = 0, grenades = 0; // zero: the mode's own
    bool has_grenades = false;
    bool health_regeneration = false;
    uint8_t map = 0;  // the map's id (1 Veblensk, 2 cemetery); zero: the default
    std::vector<uint8_t> maps;  // the rotation, one map a match (two or more)
    std::filesystem::path bans_path;
};

Config config;
std::string config_path;
std::atomic<bool> active{false};
std::atomic<uint64_t> console_generation{0};
std::mutex lifecycle_mutex;
std::thread console_thread;
std::mutex queue_mutex;
std::vector<std::string> queue;
// Who the console last saw in play, to greet and to say goodbye once.
uint8_t greeted = 0;
std::array<std::string, net::kMaxPlayers> names;
std::string control_request_id;
std::string control_payload_hash;
uint32_t control_revision = 0, control_wait_match = 0;
bool control_waiting_match = false, control_waiting_restart = false;
uint32_t control_finished_match = 0;

std::filesystem::path ControlDirectory() {
    const char* directory = std::getenv("BLACK_CONTROL_DIRECTORY");
    return directory && *directory ? std::filesystem::path(directory) : std::filesystem::path{};
}

bool WriteControlTable(const std::filesystem::path& path, const toml::table& table) {
    // Dedicated trusted shared directory. Never follow files planted as symlinks.
    std::error_code error;
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(path, error))) return false;
    auto temporary = path;
    temporary += ".native-tmp";
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(temporary, error))) return false;
    {
        std::ofstream file(temporary, std::ios::trunc);
        if (!file) return false;
        file << table;
        file.flush();
        if (!file) return false;
    }
    std::filesystem::rename(temporary, path, error);
    return !error;
}

bool Parse(const std::string& path, Config& out, std::string& error) {
    out = Config{};
    out.bans_path = std::filesystem::path(path).parent_path() / "bans.txt";
    std::error_code exists_error;
    if (!std::filesystem::exists(path, exists_error)) return true;
    toml::table t;
    try {
        t = toml::parse_file(path);
    } catch (const toml::parse_error& e) {
        std::ostringstream message;
        message << path << ": " << e.description() << " (line " << e.source().begin.line << ")";
        error = message.str();
        return false;
    }
    out.name = t["name"].value_or(std::string{});
    out.password = t["password"].value_or(std::string{});
    if (const auto* lines = t["motd"].as_array()) {
        for (const auto& line : *lines)
            if (auto text = line.value<std::string>()) out.motd.push_back(*text);
    } else if (auto text = t["motd"].value<std::string>()) {
        out.motd.push_back(*text);
    }
    out.max_players = std::clamp<uint32_t>(t["max_players"].value_or(out.max_players), 1, net::kMaxPlayers - 1);
    out.frag_limit = std::clamp<uint32_t>(t["frag_limit"].value_or(0u), 0, 1000);
    out.time_limit_min = std::clamp<uint32_t>(t["time_limit"].value_or(0u), 0, 120);
    if (const auto* value = t.get("health_regeneration")) {
        const auto enabled = value->value<bool>();
        if (!value->is_boolean() || !enabled) {
            error = path + ": health_regeneration must be true or false";
            return false;
        }
        out.health_regeneration = *enabled;
    }
    if (auto grenades = t["grenades"].value<int64_t>()) {
        out.has_grenades = true;
        out.grenades = static_cast<uint32_t>(std::clamp<int64_t>(*grenades, 0, 9));
    }
    // map = 2, or a name: "veblensk", "cemetery" (any part of the map's name, any case)
    auto find_map = [&](const toml::node& node, uint8_t& found) -> bool {
        if (auto id = node.value<int64_t>()) {
            if (!game::mp::map::MapRegistry::Get().Find(uint8_t(std::clamp<int64_t>(*id, 0, 255)))) return false;
            found = uint8_t(*id);
            return true;
        }
        auto name = node.value<std::string>();
        if (!name) return false;
        std::string want = *name;
        std::transform(want.begin(), want.end(), want.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if (want == "cemiterio") want = "cemetery";
        for (uint8_t id = 1; id < 16; ++id) {
            const auto* m = game::mp::map::MapRegistry::Get().Find(id);
            if (!m) continue;
            std::string label = m->name;
            std::transform(label.begin(), label.end(), label.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            if (label.find(want) != std::string::npos) { found = id; return true; }
        }
        return false;
    };
    // maps = ["veblensk", "cemetery"]: a map a match, in this order, round and round
    if (const auto* list = t["maps"].as_array()) {
        for (const auto& node : *list) {
            uint8_t id = 0;
            if (!find_map(node, id)) {
                error = path + ": unknown map in maps";
                return false;
            }
            out.maps.push_back(id);
        }
        if (!out.map && !out.maps.empty()) out.map = out.maps.front();
    }
    if (const auto* node = t.get("map")) {
        uint8_t id = 0;
        if (!find_map(*node, id)) {
            error = path + ": unknown map \"" + node->value_or(std::string("?")) + "\"";
            return false;
        }
        out.map = id;
    }
    if (auto bans = t["bans_file"].value<std::string>()) {
        std::filesystem::path p(*bans);
        out.bans_path = p.is_absolute() ? p : std::filesystem::path(path).parent_path() / p;
    }
    return true;
}

std::vector<std::string> LoadBans(const std::filesystem::path& path) {
    std::vector<std::string> bans;
    std::ifstream file(path);
    for (std::string line; std::getline(file, line);) {
        line = line.substr(0, line.find('#'));
        std::erase_if(line, [](unsigned char c) { return std::isspace(c); });
        if (!line.empty()) bans.push_back(line);
    }
    return bans;
}

// One address a line; what the console knew of the player after the '#'.
void SaveBans(const std::string& note_address = {}, const std::string& note = {}) {
    std::vector<std::string> notes;
    {
        std::ifstream file(config.bans_path);
        for (std::string line; std::getline(file, line);) notes.push_back(line);
    }
    std::ofstream file(config.bans_path, std::ios::trunc);
    if (!file) {
        LOGW("console: could not write %s", config.bans_path.string().c_str());
        return;
    }
    file << "# banned addresses, one a line; written by the server's ban command\n";
    for (const auto& address : net::NetworkManager::Get().GetBans()) {
        std::string comment = address == note_address ? note : std::string{};
        for (const auto& line : notes) {
            const auto hash = line.find('#');
            std::string ip = line.substr(0, hash);
            std::erase_if(ip, [](unsigned char c) { return std::isspace(c); });
            if (ip == address && hash != std::string::npos && comment.empty()) comment = line.substr(hash + 1);
        }
        file << address;
        if (!comment.empty()) file << "  #" << (comment.front() == ' ' ? "" : " ") << comment;
        file << '\n';
    }
}

void SetLimits(uint32_t frags, uint32_t minutes, bool set_grenades, uint32_t grenades) {
    auto* mode = ActiveMode();
    char buf[32];
    if (frags) {
        mode->SetFragLimit(frags);
        std::snprintf(buf, sizeof(buf), "%u", frags);
        host::SetEnv("BLACK_PVP_FRAG_LIMIT", buf);
    }
    if (minutes) {
        mode->SetTimeLimitSec(minutes * 60);
        std::snprintf(buf, sizeof(buf), "%u", minutes * 60);
        host::SetEnv("BLACK_PVP_TIME_LIMIT", buf);
    }
    if (set_grenades) {
        mode->SetStartingGrenades(grenades);
        std::snprintf(buf, sizeof(buf), "%u", grenades);
        host::SetEnv("BLACK_PVP_GRENADES", buf);
    }
}

void Apply() {
    auto& net = net::NetworkManager::Get();
    if (!config.name.empty()) net.SetServerName(config.name);
    net.SetPassword(config.password);
    net.SetMaxClients(static_cast<uint8_t>(config.max_players));
    net.SetBans(LoadBans(config.bans_path));
    SetLimits(config.frag_limit, config.time_limit_min, config.has_grenades, config.grenades);
    const bool regeneration_changed = match::HealthRegenerationEnabled() != config.health_regeneration;
    match::SetHealthRegeneration(config.health_regeneration);
    if (regeneration_changed) net.SendServerMessage(255, config.health_regeneration
        ? "TDM health regeneration: ON (5 s without damage, 10 HP/s)."
        : "TDM health regeneration: OFF.");
    LOGI("console: settings name=\"%s\" max_players=%u password=%s frag_limit=%u time_limit=%u min grenades=%u bans=%zu (%s)",
         net.GetServerName().c_str(), config.max_players, config.password.empty() ? "no" : "yes",
         ActiveMode()->GetFragLimit(), static_cast<unsigned>(ActiveMode()->GetDurationMs() / 60000),
         ActiveMode()->GetStartingGrenades(), net.GetBans().size(), config.bans_path.string().c_str());
}

toml::table EffectiveControlConfig() {
    toml::array maps;
    for (const uint8_t id : config.maps) maps.push_back(id == 2 ? "cemetery" : "veblensk");
    if (maps.empty()) maps.push_back(config.map == 2 ? "cemetery" : "veblensk");
    return toml::table{{"name", net::NetworkManager::Get().GetServerName()},
        {"max_players", int64_t(net::NetworkManager::Get().GetMaxClients())},
        {"frag_limit", int64_t(ActiveMode()->GetFragLimit())},
        {"time_limit_min", int64_t(ActiveMode()->GetDurationMs() / 60000)},
        {"grenades", int64_t(ActiveMode()->GetStartingGrenades())},
        {"health_regeneration", match::HealthRegenerationEnabled()}, {"maps", std::move(maps)}};
}

void NativeControlTick() {
    // Dedicated, trusted-volume channel only. No network, SQL or shell in the tick.
    const auto directory = ControlDirectory();
    if (directory.empty() || !net::NetworkManager::Get().IsDedicated()) return;
    static auto next_poll = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (now < next_poll) return;
    next_poll = now + std::chrono::milliseconds(100);
    const char* instance = std::getenv("BLACK_SERVER_INSTANCE_ID");
    const char* server = std::getenv("BLACK_SERVER_ID");
    if (!instance || !*instance || !server || !*server) return;
    std::error_code error;
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(directory, error))) return;
    const auto request = directory / "config-request.toml";
    auto acknowledge = [&](const char* status, const std::string& id, uint32_t revision) {
        const toml::table receipt{{"instance_id", instance}, {"request_id", id},
            {"payload_hash", control_payload_hash},
            {"revision", int64_t(revision)}, {"status", status},
            {"effective_config", EffectiveControlConfig()}};
        return WriteControlTable(directory / "config-ack.toml", receipt);
    };
    const auto state = match::MatchStatus();
    if (control_waiting_match && state.id != control_wait_match && state.id) {
        control_waiting_match = false;
        if (!control_waiting_restart) acknowledge("applied", control_request_id, control_revision);
    }
    auto process_request = [&]() {
    if (std::filesystem::is_regular_file(std::filesystem::symlink_status(request, error)) &&
        std::filesystem::file_size(request, error) <= 32768) {
        try {
            auto document = toml::parse_file(request.string());
            const auto id = document["control_request_id"].value<std::string>();
            const auto revision = document["control_revision"].value<int64_t>();
            const auto request_instance = document["control_instance_id"].value<std::string>();
            const auto request_server = document["control_server_id"].value<std::string>();
            const auto payload_hash = document["control_payload_hash"].value<std::string>();
            if (!id || id->size() < 8 || id->size() > 64 ||
                !std::all_of(id->begin(), id->end(), [](unsigned char c) { return std::isalnum(c) || c == '-' || c == '_'; }) ||
                !revision || *revision < 1 || *revision > 0x7fffffff ||
                !request_instance || *request_instance != instance || !request_server || *request_server != server ||
                !payload_hash || payload_hash->size() != 64 || !std::all_of(payload_hash->begin(), payload_hash->end(), [](unsigned char c) { return std::isxdigit(c); })) return;
            if (control_request_id == *id && control_revision == uint32_t(*revision)) {
                if (control_payload_hash != *payload_hash) {
                    acknowledge("rejected", *id, uint32_t(*revision));
                    return;
                }
                acknowledge(control_waiting_match || control_waiting_restart ? "desired" : "applied", control_request_id, control_revision);
                return;
            }
            if (uint32_t(*revision) <= control_revision || control_waiting_restart || control_waiting_match) {
                acknowledge("rejected", *id, uint32_t(*revision));
                return;
            }
            Config fresh;
            std::string failure;
            if (!Parse(request.string(), fresh, failure)) {
                acknowledge("rejected", *id, uint32_t(*revision));
                return;
            }
            // Do not persist transport metadata or expose any path supplied over HTTP.
            for (const char* key : {"control_request_id", "control_revision", "control_instance_id", "control_server_id", "control_payload_hash"}) document.erase(key);
            if (!WriteControlTable(config_path, document)) {
                acknowledge("rejected", *id, uint32_t(*revision));
                return;
            }
            const bool next_match_change = fresh.frag_limit != config.frag_limit ||
                fresh.time_limit_min != config.time_limit_min || fresh.grenades != config.grenades || fresh.maps != config.maps;
            control_waiting_restart = fresh.name != config.name || fresh.max_players != config.max_players;
            control_waiting_match = next_match_change && state.id &&
                (state.phase == uint32_t(match::MatchPhase::Playing) || state.phase == uint32_t(match::MatchPhase::Countdown));
            control_wait_match = state.id;
            // Startup-only fields remain at their running values until process restart.
            if (control_waiting_restart) {
                fresh.name = config.name;
                fresh.max_players = config.max_players;
            }
            config = std::move(fresh);
            const auto* current = game::mp::map::ActiveMap();
            SetRotation(config.maps, current ? current->id : config.map);
            Apply();
            control_request_id = *id;
            control_payload_hash = *payload_hash;
            control_revision = uint32_t(*revision);
            acknowledge(control_waiting_match || control_waiting_restart ? "desired" : "applied", control_request_id, control_revision);
        } catch (const toml::parse_error&) {
            // Malformed/incomplete requests never alter the active configuration.
        }
    }
    };
    process_request();
    if (state.id && state.phase == uint32_t(match::MatchPhase::Finished) && control_finished_match != state.id) {
        const auto* map = game::mp::map::ActiveMap();
        const toml::table result{{"instance_id", instance}, {"match_id", int64_t(state.id)},
            {"map", map && map->id == 2 ? "cemetery" : "veblensk"},
            {"reason", int64_t(state.end)}, {"winner", int64_t(state.winner)},
            {"score_a", int64_t(std::max(0, state.frags[0]))},
            {"score_b", int64_t(std::max(0, state.frags[1]))}};
        // Keep each result until the gateway confirms ingestion. A single latest
        // file silently lost earlier results while the API/gateway was offline.
        const auto result_path = directory / ("match-finished-" + std::to_string(state.id) + ".toml");
        if (WriteControlTable(result_path, result)) control_finished_match = state.id;
    }
}

#ifndef _WIN32
// A FIFO opened for reading and writing never reads an end of file when a
// writer (server/cmd.sh) closes it: poll with a short timeout so Stop() exits cleanly.
void ReadConsole(std::string path, uint64_t generation) {
    struct stat info {};
    if (stat(path.c_str(), &info) != 0) {
        if (mkfifo(path.c_str(), 0660) != 0) { // the server's group (its admins) may send commands
            LOGW("console: could not create %s: %s", path.c_str(), std::strerror(errno));
            return;
        }
    } else if (!S_ISFIFO(info.st_mode)) {
        LOGW("console: %s is not a FIFO; the console is off", path.c_str());
        return;
    }
    const int fd = open(path.c_str(), O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        LOGW("console: could not open %s: %s", path.c_str(), std::strerror(errno));
        return;
    }
    LOGI("console: listening on %s (server/cmd.sh help)", path.c_str());
    std::string buffer;
    char chunk[256];
    while (active.load(std::memory_order_acquire) &&
           console_generation.load(std::memory_order_acquire) == generation) {
        pollfd pfd{fd, POLLIN, 0};
        const int ready = poll(&pfd, 1, 50);
        if (ready <= 0) continue;
        if (!(pfd.revents & POLLIN)) break;
        const ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n <= 0) {
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
            break;
        }
        buffer.append(chunk, static_cast<size_t>(n));
        if (buffer.size() > 4096) buffer.erase(0, buffer.size() - 512);
        size_t pos = 0;
        while ((pos = buffer.find('\n')) != std::string::npos) {
            std::string command = buffer.substr(0, pos);
            buffer.erase(0, pos + 1);
            while (!command.empty() && command.back() == '\r') command.pop_back();
            if (command.empty()) continue;
            std::lock_guard<std::mutex> lock(queue_mutex);
            if (queue.size() < 64) queue.push_back(std::move(command));
        }
    }
    close(fd);
}
#endif

bool ParseSlot(const std::string& text, uint8_t& slot) {
    char* end = nullptr;
    const unsigned long value = std::strtoul(text.c_str(), &end, 10);
    if (text.empty() || *end || value == 0 || value >= net::kMaxPlayers) return false;
    slot = static_cast<uint8_t>(value);
    return true;
}

bool ParseNumber(const std::string& text, uint32_t low, uint32_t high, uint32_t& out) {
    char* end = nullptr;
    const unsigned long value = std::strtoul(text.c_str(), &end, 10);
    if (text.empty() || *end || value < low || value > high) return false;
    out = static_cast<uint32_t>(value);
    return true;
}

const char* PhaseName(uint32_t phase) {
    switch (static_cast<match::MatchPhase>(phase)) {
    case match::MatchPhase::Countdown: return "countdown";
    case match::MatchPhase::Playing: return "playing";
    case match::MatchPhase::Finished: return "finished";
    default: return "waiting";
    }
}

void Status() {
    auto& net = net::NetworkManager::Get();
    const auto state = match::MatchStatus();
    const unsigned remaining = (state.remaining_ms + 999) / 1000;
    LOGI("console: status name=\"%s\" port=%u match=%u phase=%s score=%d:%d (Black Ops:Seventh Wave) time_left=%u:%02u "
         "frag_limit=%u password=%s health_regeneration=%s",
         net.GetServerName().c_str(), net.GetPort(), state.id, PhaseName(state.phase), state.frags[0], state.frags[1],
         remaining / 60, remaining % 60, state.frag_limit, net.HasPassword() ? "yes" : "no",
         match::HealthRegenerationEnabled() ? "on" : "off");
    unsigned count = 0;
    for (const auto& player : net.GetPlayers()) {
        if (player.id == 0) continue;
        ++count;
        LOGI("console: status player=%u name=\"%s\" team=%s kills=%u deaths=%u ping=%.0f ip=%s", player.id,
             player.name.c_str(), ActiveMode()->GetTeamName(ActiveMode()->GetTeam(player.id)), match::Kills(player.id),
             match::Deaths(player.id), player.ping_ms, net.GetClientAddress(player.id).c_str());
    }
    LOGI("console: status players=%u/%u", count, net.GetMaxClients());
}

void Run(const std::string& line) {
    auto& net = net::NetworkManager::Get();
    std::istringstream words(line);
    std::string command, argument;
    words >> command;
    std::getline(words >> std::ws, argument);
    std::transform(command.begin(), command.end(), command.begin(), [](unsigned char c) { return std::tolower(c); });
    // the log is read by whoever reads the logs: a new password stays out of it
    LOGI("console: > %s", command == "password" && !argument.empty() && argument != "-" ? "password ***" : line.c_str());
    uint8_t slot = 0;
    uint32_t number = 0;
    if (command == "help") {
        LOGI("console: commands: status | say <text> | kick <id> | ban <id> | unban <ip> | bans | restart | "
             "slay <id> | fraglimit <n> | timelimit <minutes> | grenades <n> | healthregen <on|off> | maxplayers <n> | password <text or -> | reload");
    } else if (command == "status") {
        Status();
    } else if (command == "say") {
        if (argument.empty()) LOGI("console: say needs a text");
        else net.SendServerMessage(255, argument);
    } else if (command == "kick" || command == "ban") {
        if (!ParseSlot(argument, slot) || net.GetClientAddress(slot).empty()) {
            LOGI("console: no player %s (status lists them)", argument.c_str());
            return;
        }
        std::string name;
        for (const auto& player : net.GetPlayers()) if (player.id == slot) name = player.name;
        net.SendServerMessage(255, name + (command == "ban" ? " was banned." : " was kicked."));
        if (command == "kick") {
            net.KickPlayer(slot);
            LOGI("console: kicked %u (%s)", slot, name.c_str());
        } else {
            const std::string address = net.BanPlayer(slot);
            char when[32];
            const std::time_t now = std::time(nullptr);
            std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M UTC", std::gmtime(&now));
            SaveBans(address, name + ", " + when);
            LOGI("console: banned %u (%s, %s)", slot, name.c_str(), address.c_str());
        }
    } else if (command == "unban") {
        if (net.Unban(argument)) {
            SaveBans();
            LOGI("console: unbanned %s", argument.c_str());
        } else {
            LOGI("console: %s is not banned", argument.c_str());
        }
    } else if (command == "bans") {
        const auto bans = net.GetBans();
        if (bans.empty()) LOGI("console: no bans");
        for (const auto& address : bans) LOGI("console: banned %s", address.c_str());
    } else if (command == "slay") {
        if (!ParseSlot(argument, slot) || net.GetClientAddress(slot).empty()) {
            LOGI("console: no player %s (status lists them)", argument.c_str());
            return;
        }
        match::RequestSlay(slot);
        LOGI("console: slay %u requested", slot);
    } else if (command == "restart") {
        match::RequestHostResetMatch();
        net.SendServerMessage(255, "The match was restarted by the server.");
        LOGI("console: match restart requested");
    } else if (command == "fraglimit" || command == "timelimit" || command == "grenades") {
        const bool frags = command == "fraglimit", minutes = command == "timelimit";
        if (!ParseNumber(argument, frags ? 1 : minutes ? 1 : 0, frags ? 1000 : minutes ? 120 : 9, number)) {
            LOGI("console: %s needs a number (%s)", command.c_str(), frags ? "1-1000" : minutes ? "1-120" : "0-9");
            return;
        }
        SetLimits(frags ? number : 0, minutes ? number : 0, !frags && !minutes, number);
        LOGI("console: %s=%u from the next match (restart applies it now)", command.c_str(), number);
    } else if (command == "healthregen") {
        if (argument != "on" && argument != "off") {
            LOGI("console: healthregen needs on or off");
            return;
        }
        config.health_regeneration = argument == "on";
        match::SetHealthRegeneration(config.health_regeneration);
        net.SendServerMessage(255, config.health_regeneration
            ? "TDM health regeneration: ON (5 s without damage, 10 HP/s)."
            : "TDM health regeneration: OFF.");
        LOGI("console: health_regeneration=%s applied now (edit server.toml to persist)", argument.c_str());
    } else if (command == "maxplayers") {
        if (!ParseNumber(argument, 1, net::kMaxPlayers - 1, number)) {
            LOGI("console: maxplayers needs a number (1-%zu)", net::kMaxPlayers - 1);
            return;
        }
        net.SetMaxClients(static_cast<uint8_t>(number));
        LOGI("console: maxplayers=%u (players already in keep their slot)", number);
    } else if (command == "password") {
        net.SetPassword(argument == "-" ? std::string{} : argument);
        LOGI("console: password %s", argument == "-" || argument.empty() ? "cleared" : "set");
    } else if (command == "reload") {
        std::string error;
        Config fresh;
        if (!Parse(config_path, fresh, error)) {
            LOGW("console: reload failed, settings kept: %s", error.c_str());
            return;
        }
        config = std::move(fresh);
        // the new list, from the map that is on now
        const auto* current = game::mp::map::ActiveMap();
        SetRotation(config.maps, current ? current->id : config.map);
        Apply();
    } else {
        LOGI("console: unknown command \"%s\" (help lists them)", command.c_str());
    }
}

}  // namespace

namespace {
// The rotation: its own copy of the maps list and the place in it, under a lock.
// The engine thread asks for the next map; the console's reload replaces the list.
std::mutex rotation_mutex;
std::vector<uint8_t> rotation;
size_t rotation_at = 0;  // the place of the current map in the rotation

// The current map's place; a map outside the list starts the rotation at its first.
void SetRotation(const std::vector<uint8_t>& maps, uint8_t current) {
    std::lock_guard<std::mutex> lock(rotation_mutex);
    rotation = maps;
    rotation_at = rotation.empty() ? 0 : rotation.size() - 1;
    for (size_t i = 0; i < rotation.size(); ++i)
        if (rotation[i] == current) { rotation_at = i; break; }
}
}  // namespace

uint8_t NextMap() {
    std::lock_guard<std::mutex> lock(rotation_mutex);
    if (!active.load(std::memory_order_acquire) || rotation.size() < 2) return 0;
    return rotation[(rotation_at + 1) % rotation.size()];
}

void AdvanceMap() {
    std::lock_guard<std::mutex> lock(rotation_mutex);
    if (rotation.size() < 2) return;
    rotation_at = (rotation_at + 1) % rotation.size();
}

void StopLocked() {
    active.store(false, std::memory_order_release);
    console_generation.fetch_add(1, std::memory_order_acq_rel);
    if (console_thread.joinable()) console_thread.join();
    {
        std::lock_guard<std::mutex> lock(queue_mutex);
        queue.clear();
    }
    greeted = 0;
    names.fill({});
    match::SetHealthRegeneration(false);
}

bool LoadConfig(const std::string& path, std::string& error) {
    std::lock_guard<std::mutex> lock(lifecycle_mutex);
    Config fresh;
    if (!Parse(path, fresh, error)) return false;
    config_path = path;
    config = std::move(fresh);
    // the map the host loads and announces (the launch reads the active map)
    if (config.map && game::mp::map::MapRegistry::Get().SetActiveMap(config.map))
        LOGI("console: map=%u (%s)", config.map, game::mp::map::ActiveMap()->name);
    SetRotation(config.maps, config.map);
    if (config.maps.size() > 1) LOGI("console: rotation of %zu maps", config.maps.size());
    return true;
}

void Start(const std::string& console_path) {
    std::lock_guard<std::mutex> lock(lifecycle_mutex);
    StopLocked();
    active.store(true, std::memory_order_release);
    Apply();
    if (console_path.empty()) return;
#ifdef _WIN32
    LOGW("console: --console is only available on Linux");
#else
    const uint64_t generation = console_generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    console_thread = std::thread(ReadConsole, console_path, generation);
#endif
}

void Stop() {
    std::lock_guard<std::mutex> lock(lifecycle_mutex);
    StopLocked();
}

bool Active() { return active.load(std::memory_order_acquire); }

void Tick() {
    if (!active.load(std::memory_order_acquire)) return;
    NativeControlTick();
    std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex);
    if (!active.load(std::memory_order_acquire)) return;
    std::vector<std::string> pending;
    {
        std::lock_guard<std::mutex> lock(queue_mutex);
        pending.swap(queue);
    }
    for (const auto& line : pending) Run(line);

    // In play: in the session with the level loaded. A line sent before the
    // level is up is drawn on the loading screen and gone when the match shows.
    auto& net = net::NetworkManager::Get();
    const uint8_t present = net.GetPresentMask();
    const uint8_t in_play = present & ::game::coop::Adapter::Get().Session().GetLoadedMask();
    std::array<std::string, net::kMaxPlayers> current;
    for (const auto& player : net.GetPlayers()) if (player.id < net::kMaxPlayers) current[player.id] = player.name;
    for (uint8_t id = 1; id < net::kMaxPlayers; ++id) {
        const uint8_t bit = static_cast<uint8_t>(1u << id);
        if ((greeted & bit) && !(present & bit)) {
            greeted &= static_cast<uint8_t>(~bit);
            net.SendServerMessage(255, names[id] + " left the game.");
        } else if (!(greeted & bit) && (in_play & bit)) {
            greeted |= bit;
            names[id] = current[id];
            net.SendServerMessage(255, current[id] + " joined the game.");
            for (const auto& line : config.motd) net.SendServerMessage(id, line);
            net.SendServerMessage(id, match::HealthRegenerationEnabled()
                ? "TDM health regeneration: ON (5 s without damage, 10 HP/s)."
                : "TDM health regeneration: OFF.");
        } else if (greeted & bit) {
            names[id] = current[id];
        }
    }
}

}  // namespace game::mp::server
