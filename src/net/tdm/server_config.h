#pragma once

#include "net/tdm/admin_policy.h"
#include <toml++/toml.hpp>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>
#include <string_view>
#include <vector>

namespace net::tdm {

// Initial schema: server endpoint/identity and Admin policy only. Rules,
// passwords, logs and test-controller settings are not implemented yet.
struct ServerConfig {
    std::string name, bind, certificate, private_key, client_ca;
    uint16_t port = 1508;
    std::vector<PrincipalId> admins;
    bool operator==(const ServerConfig&) const = default;
};
struct ConfigResult {
    std::optional<ServerConfig> config;
    std::string error;
};

inline ConfigResult ParseServerConfig(std::string_view text) {
    if (text.size() > 65536) return {{}, "config: maximum size is 65536 bytes"};
    try {
        const auto table = toml::parse(text);
        auto only = [](const toml::table& source, std::initializer_list<std::string_view> allowed) {
            for (const auto& [key, node] : source) {
                (void)node;
                if (std::find(allowed.begin(), allowed.end(), key.str()) == allowed.end())
                    throw std::runtime_error("unknown field: " + std::string(key.str()));
            }
        };
        auto integer = [](const toml::node_view<const toml::node>& node, std::string_view field) {
            if (!node.is_integer()) throw std::runtime_error(std::string(field) + ": expected integer");
            return *node.value<int64_t>();
        };
        auto string = [](const toml::node_view<const toml::node>& node, std::string_view field) {
            if (!node.is_string()) throw std::runtime_error(std::string(field) + ": expected string");
            auto value = *node.value<std::string>();
            if (value.empty() || value.size() > 1024 ||
                std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; }))
                throw std::runtime_error(std::string(field) + ": invalid string");
            return value;
        };
        only(table, {"config_version", "server", "identity", "admin"});
        if (integer(table["config_version"], "config_version") != 1)
            return {{}, "config_version: unsupported version"};
        const auto* server = table["server"].as_table();
        const auto* identity = table["identity"].as_table();
        const auto* admin = table["admin"].as_table();
        if (!server || !identity || !admin) return {{}, "server, identity and admin tables are required"};
        only(*server, {"name", "bind", "port", "mode", "map", "capacity", "team_capacity"});
        only(*identity, {"certificate", "private_key", "client_ca"});
        only(*admin, {"keys"});
        ServerConfig config;
        config.name = string((*server)["name"], "server.name");
        if (config.name.size() > 64) return {{}, "server.name: maximum is 64 bytes"};
        config.bind = string((*server)["bind"], "server.bind");
        // Only numeric IPv4 bind addresses in this initial transport contract.
        size_t offset = 0;
        for (unsigned part = 0; part < 4; ++part) {
            const size_t start = offset;
            unsigned value = 0, digits = 0;
            while (offset < config.bind.size() && config.bind[offset] >= '0' && config.bind[offset] <= '9') {
                value = value * 10 + unsigned(config.bind[offset++] - '0');
                if (++digits > 3 || value > 255) return {{}, "server.bind: invalid IPv4 address"};
            }
            if (!digits || (digits > 1 && config.bind[start] == '0')) return {{}, "server.bind: invalid IPv4 address"};
            if (part < 3 && (offset == config.bind.size() || config.bind[offset++] != '.'))
                return {{}, "server.bind: invalid IPv4 address"};
        }
        if (offset != config.bind.size()) return {{}, "server.bind: invalid IPv4 address"};
        const auto port = integer((*server)["port"], "server.port");
        if (port < 1 || port > 65535) return {{}, "server.port: outside 1..65535"};
        config.port = uint16_t(port);
        if (string((*server)["mode"], "server.mode") != "tdm" ||
            integer((*server)["map"], "server.map") != 1 ||
            integer((*server)["capacity"], "server.capacity") != 8 ||
            integer((*server)["team_capacity"], "server.team_capacity") != 4)
            return {{}, "server: only TDM/map1/capacity8/team_capacity4 supported"};
        config.certificate = string((*identity)["certificate"], "identity.certificate");
        config.private_key = string((*identity)["private_key"], "identity.private_key");
        config.client_ca = string((*identity)["client_ca"], "identity.client_ca");
        const auto* keys = (*admin)["keys"].as_array();
        if (!keys || keys->size() > AdminPolicy::kMaxKeys) return {{}, "admin.keys: expected at most 64 keys"};
        for (const auto& key : *keys) {
            if (!key.is_string()) return {{}, "admin.keys: expected hexadecimal strings"};
            const auto hex = *key.value<std::string>();
            if (hex.size() != 64) return {{}, "admin.keys: fingerprint must have 64 hex digits"};
            PrincipalId principal;
            auto nibble = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            for (size_t i = 0; i < principal.bytes.size(); ++i) {
                const int high = nibble(hex[i * 2]), low = nibble(hex[i * 2 + 1]);
                if (high < 0 || low < 0) return {{}, "admin.keys: invalid hex digit"};
                principal.bytes[i] = uint8_t((high << 4) | low);
            }
            config.admins.push_back(principal);
        }
        AdminPolicy validate;
        if (!validate.Replace(config.admins)) return {{}, "admin.keys: duplicate or zero identity"};
        return {std::move(config), {}};
    } catch (const toml::parse_error&) {
        // Do not echo the source line: configuration may eventually contain
        // credentials. Field validation likewise never includes field values.
        return {{}, "config: invalid TOML syntax"};
    } catch (const std::runtime_error& error) {
        return {{}, error.what()};
    }
}

// Single authority-thread owner. Parsing, policy construction and revision are
// committed together. Resource/credential validation still belongs to bootstrap.
class ServerConfigStore {
public:
    std::string Load(std::string_view text) {
        auto result = ParseServerConfig(text);
        if (!result.config) return result.error;
        if (state_) {
            const auto& old = state_->config;
            const auto& next = *result.config;
            if (old.bind != next.bind || old.port != next.port ||
                old.certificate != next.certificate || old.private_key != next.private_key ||
                old.client_ca != next.client_ca)
                return "config: endpoint or identity changes require restart";
            if (old == next) return {};
            if (state_->revision == std::numeric_limits<uint64_t>::max())
                return "config: revision exhausted";
        }
        State staged;
        if (!staged.policy.Replace(result.config->admins)) return "admin.keys: invalid policy";
        staged.config = std::move(*result.config);
        staged.revision = state_ ? state_->revision + 1 : 1;
        state_ = std::move(staged);
        return {};
    }
    std::optional<ServerConfig> Current() const {
        return state_ ? std::optional{state_->config} : std::nullopt;
    }
    uint64_t Revision() const { return state_ ? state_->revision : 0; }
    bool AllowsAdmin(const Participants& participants, const ParticipantRef& ref) const {
        return state_ && state_->policy.Allows(participants, ref);
    }
private:
    struct State {
        ServerConfig config;
        AdminPolicy policy;
        uint64_t revision = 0;
    };
    std::optional<State> state_;
};

} // namespace net::tdm
