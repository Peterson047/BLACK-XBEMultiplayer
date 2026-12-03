#include "mp_voice_bank.h"

#include "app/app.h"
#include "core/log.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <unordered_map>

namespace game::mp::audio {

namespace {

constexpr std::array<const char*, static_cast<size_t>(VoiceCue::Count)> kCueNames = {{
    // Black Ops (English) - Match Flow
    "MatchStart",
    "MatchStartBravo",
    "EnAreaClear",
    "MatchEnd",
    "EnDefeat",

    // Black Ops (English) - Kills, Headshot, Multi-Kill, Man Down
    "EnemyDown",
    "EnemyDown2",
    "TargetDown",
    "BringDown",
    "FemTargetDown",
    "FemTakeOver",
    "EnHeadshot",
    "EnMultiKill",
    "EnManDown",

    // Black Ops (English) - Grenades, Reload, Spotting & Orders
    "FireInTheHole",
    "EnIncomingGrenade",
    "EnReloading",
    "EnCoverMe",
    "EnContact",
    "RpgKeepMoving",
    "SniperAboveYou",
    "MoveMoveMove",
    "MoveYourAss",
    "Moving",
    "MovingCoverMe",
    "KeepMeCoverInFire",
    "CopyThat",
    "GetFuckOutAreThere",

    // Black Ops (English) - Health & Suppression
    "GotDamage",
    "NeedFix",
    "AdrenalinPhrase",

    // Seventh Wave (Russian) - Match Flow, Kills, Grenades, Reload, Spotting & Damage
    "RuMatchStart",
    "RuToBattle",
    "RuVictory",
    "RuDefeat",
    "RuKillConfirm1",
    "RuKillConfirm2",
    "RuKillConfirm3",
    "RuHeadshot",
    "RuMultiKill",
    "RuManDown",
    "RuGrenade1",
    "RuGrenade2",
    "RuTakeCover",
    "RuReloading1",
    "RuReloading2",
    "RuCoverMe",
    "RuContact",
    "RuUnderFire",
    "RuNeedHelp",
    "RuRadio0034",
    "RuRadio0035",
    "RuRadio0051",
    "RuRadio0083",
    "RuRadio0123",
    "RuRadio0135",

    // Shared Physical Actions & Combat SFX
    "DieAgonizing",
    "AhHit",
    "PainHitFast",
    "PunchWhistle",
    "JumpOrMelee",
}};

uint16_t ReadU16LE(const uint8_t* p) {
    uint16_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

uint32_t ReadU32LE(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

std::string ToUpperAscii(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) {
        c = static_cast<char>(std::toupper(static_cast<uint8_t>(c)));
    }
    return out;
}

std::vector<std::string> SplitPathParts(std::string_view rel_path) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start < rel_path.size()) {
        size_t end = rel_path.find_first_of("/\\", start);
        if (end == std::string_view::npos) end = rel_path.size();
        if (end > start) {
            parts.emplace_back(rel_path.substr(start, end - start));
        }
        start = end + 1;
    }
    return parts;
}

// RFC 4180 CSV line parser supporting quoted fields and escaped quotes ("")
std::vector<std::string> ParseCsvRow(std::string_view line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }
    std::vector<std::string> fields;
    std::string current;
    bool in_quotes = false;

    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (in_quotes) {
            if (c == '"') {
                if (i + 1 < line.size() && line[i + 1] == '"') {
                    current.push_back('"');
                    ++i;
                } else {
                    in_quotes = false;
                }
            } else {
                current.push_back(c);
            }
        } else {
            if (c == '"') {
                in_quotes = true;
            } else if (c == ',') {
                fields.push_back(std::move(current));
                current.clear();
            } else {
                current.push_back(c);
            }
        }
    }
    fields.push_back(std::move(current));
    return fields;
}

// Self-contained Xbox XISO reader for extracting .ssh and .bks banks directly from assets/Black.iso
class XboxIsoArchive {
public:
    struct Entry {
        std::string name;
        uint64_t offset = 0;
        uint32_t size = 0;
        bool is_dir = false;
        std::vector<Entry> children;
    };

    bool Open(const std::filesystem::path& iso_path) {
        file_.open(iso_path, std::ios::binary);
        if (!file_.is_open()) return false;

        constexpr uint32_t kSectorSize = 2048;
        constexpr uint64_t kPartitionBases[] = {0ULL, 0x18300000ULL};
        constexpr uint64_t kVolumeOffset = 32ULL * kSectorSize;
        constexpr char kXboxMagic[] = "MICROSOFT*XBOX*MEDIA";
        constexpr size_t kMagicLen = sizeof(kXboxMagic) - 1;

        for (uint64_t base : kPartitionBases) {
            uint8_t vol[kSectorSize];
            if (!ReadAt(base + kVolumeOffset, vol, kSectorSize)) continue;
            if (std::memcmp(vol, kXboxMagic, kMagicLen) != 0 ||
                std::memcmp(vol + 0x7EC, kXboxMagic, kMagicLen) != 0) {
                continue;
            }
            base_ = base;
            const uint32_t root_sector = ReadU32LE(vol + 0x14);
            const uint32_t root_size = ReadU32LE(vol + 0x18);
            root_ = Entry{"", base_ + static_cast<uint64_t>(root_sector) * kSectorSize, root_size, true, {}};
            if (ReadDirectory(root_, 0)) {
                return true;
            }
        }
        return false;
    }

    const Entry* Find(std::string_view rel_path) const {
        const auto parts = SplitPathParts(rel_path);
        const Entry* cur = &root_;
        for (const auto& part : parts) {
            const std::string want = ToUpperAscii(part);
            auto it = std::find_if(cur->children.begin(), cur->children.end(),
                                   [&](const Entry& e) { return ToUpperAscii(e.name) == want; });
            if (it == cur->children.end()) return nullptr;
            cur = &(*it);
        }
        return cur;
    }

    bool ReadEntrySlice(const Entry& e, uint64_t offset, uint32_t size, std::vector<uint8_t>& out) {
        if (e.is_dir || offset + size > e.size) return false;
        out.resize(size);
        if (size == 0) return true;
        return ReadAt(e.offset + offset, out.data(), size);
    }

private:
    bool ReadAt(uint64_t offset, void* dst, size_t len) {
        file_.clear();
        file_.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        if (!file_) return false;
        return static_cast<bool>(file_.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(len)));
    }

    bool ReadDirectory(Entry& dir, int depth) {
        if (dir.size == 0) return true;
        if (depth > 32 || dir.size > (16u << 20)) return false;

        std::vector<uint8_t> table(dir.size);
        if (!ReadAt(dir.offset, table.data(), dir.size)) return false;

        constexpr uint32_t kEntryHeaderSize = 0x0E;
        constexpr uint8_t kAttrDirectory = 0x10;
        constexpr uint32_t kSectorSize = 2048;

        std::vector<bool> visited(dir.size / 4 + 1, false);
        std::vector<uint32_t> stack{0};
        while (!stack.empty()) {
            const uint32_t at = stack.back();
            stack.pop_back();
            if (at + kEntryHeaderSize > dir.size || visited[at / 4]) continue;
            visited[at / 4] = true;

            const uint16_t left = ReadU16LE(&table[at]);
            const uint16_t right = ReadU16LE(&table[at + 2]);
            if (left == 0xFFFF) continue;

            const uint32_t sector = ReadU32LE(&table[at + 4]);
            const uint32_t entry_size = ReadU32LE(&table[at + 8]);
            const uint8_t attr = table[at + 12];
            const uint8_t name_len = table[at + 13];
            if (at + kEntryHeaderSize + name_len > dir.size) continue;

            if (left) stack.push_back(static_cast<uint32_t>(left) * 4u);
            if (right) stack.push_back(static_cast<uint32_t>(right) * 4u);

            std::string name(reinterpret_cast<const char*>(&table[at + kEntryHeaderSize]), name_len);
            dir.children.push_back(Entry{
                std::move(name),
                base_ + static_cast<uint64_t>(sector) * kSectorSize,
                entry_size,
                (attr & kAttrDirectory) != 0,
                {}
            });
        }

        for (Entry& child : dir.children) {
            if (child.is_dir && !ReadDirectory(child, depth + 1)) return false;
        }
        return true;
    }

    std::ifstream file_;
    uint64_t base_ = 0;
    Entry root_{};
};

// Case-insensitive host file resolver under assets/
bool ResolveHostAssetFile(const std::filesystem::path& assets_root, std::string_view rel_path, std::filesystem::path& out_path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path cur = assets_root;
    const auto parts = SplitPathParts(rel_path);
    for (const auto& part : parts) {
        fs::path direct = cur / part;
        if (fs::exists(direct, ec)) {
            cur = direct;
            continue;
        }
        const std::string want = ToUpperAscii(part);
        bool matched = false;
        for (const auto& entry : fs::directory_iterator(cur, ec)) {
            if (ToUpperAscii(entry.path().filename().string()) == want) {
                cur = entry.path();
                matched = true;
                break;
            }
        }
        if (!matched) return false;
    }
    if (!fs::is_regular_file(cur, ec)) return false;
    out_path = cur;
    return true;
}

// Criterion Games 19-byte ADPCM -> 32 PCM16 samples decoder
void DecodeCriterionAdpcmBlocks(const uint8_t* src, int num_blocks, int16_t* dst) {
    static constexpr float kC0[4] = {0.0f, 0.9375f, 1.796875f, 1.53125f};
    static constexpr float kC1[4] = {0.0f, 0.0f, -0.8125f, -0.859375f};
    static constexpr float kInv32768 = 1.0f / 32768.0f;

    float scale_lut[16];
    for (int i = 0; i < 16; ++i) {
        scale_lut[i] = 4.65661287e-10f * std::pow(0.5f, static_cast<float>(i));
    }

    for (int b = 0; b < num_blocks; ++b) {
        const uint8_t* blk = src + b * 19;
        int16_t* out = dst + b * 32;

        const uint8_t b0 = blk[0];
        const uint8_t b1 = blk[1];
        const uint8_t b2 = blk[2];
        const uint8_t b3 = blk[3];

        int f_idx = b0 & 0x0F;
        if (f_idx > 3) f_idx = 0;
        const float c0 = kC0[f_idx];
        const float c1 = kC1[f_idx];

        const int16_t raw_h0 = static_cast<int16_t>((static_cast<int8_t>(b1) << 8) | (b0 & 0xF0));
        float s_prev2 = static_cast<float>(raw_h0) * kInv32768;

        const float scale = scale_lut[b2 & 0x0F];

        const int16_t raw_h1 = static_cast<int16_t>((static_cast<int8_t>(b3) << 8) | (b2 & 0xF0));
        float s_prev1 = static_cast<float>(raw_h1) * kInv32768;

        out[0] = static_cast<int16_t>(std::clamp(s_prev2 * 32767.0f, -32768.0f, 32767.0f));
        out[1] = static_cast<int16_t>(std::clamp(s_prev1 * 32767.0f, -32768.0f, 32767.0f));

        int out_idx = 2;
        const uint8_t* data = blk + 4;

        for (int group = 0; group < 3; ++group) {
            for (int i = 0; i < 5; ++i) {
                const uint8_t byte_val = *data++;

                // High nibble
                const int32_t hi_nib = static_cast<int8_t>(byte_val) >> 4;
                const int32_t v_hi = static_cast<int32_t>(static_cast<uint32_t>(hi_nib) << 28);
                const float s_hi = static_cast<float>(v_hi) * scale + s_prev2 * c1 + s_prev1 * c0;
                s_prev2 = s_prev1;
                s_prev1 = s_hi;
                out[out_idx++] = static_cast<int16_t>(std::clamp(s_hi * 32767.0f, -32768.0f, 32767.0f));

                // Low nibble
                int32_t lo_nib = static_cast<int32_t>(byte_val & 0x0F);
                if (lo_nib >= 8) lo_nib -= 16;
                const int32_t v_lo = static_cast<int32_t>(static_cast<uint32_t>(lo_nib) << 28);
                const float s_lo = static_cast<float>(v_lo) * scale + s_prev2 * c1 + s_prev1 * c0;
                s_prev2 = s_prev1;
                s_prev1 = s_lo;
                out[out_idx++] = static_cast<int16_t>(std::clamp(s_lo * 32767.0f, -32768.0f, 32767.0f));
            }
        }
    }
}

std::vector<int16_t> DecodeCriterionStream(const std::vector<uint8_t>& raw_bytes, uint32_t block_size, uint32_t sample_rate) {
    if (raw_bytes.empty()) return {};
    const size_t chunk_size = (block_size > 0) ? block_size : 16384u;
    const size_t blocks_per_chunk = chunk_size / 19u;
    const size_t num_full_chunks = raw_bytes.size() / chunk_size;
    const size_t remainder = raw_bytes.size() % chunk_size;
    const size_t rem_blocks = remainder / 19u;

    const size_t total_blocks = num_full_chunks * blocks_per_chunk + rem_blocks;
    std::vector<int16_t> pcm(total_blocks * 32u);

    size_t dst_sample_offset = 0;
    for (size_t c = 0; c < num_full_chunks; ++c) {
        DecodeCriterionAdpcmBlocks(
            raw_bytes.data() + c * chunk_size,
            static_cast<int>(blocks_per_chunk),
            pcm.data() + dst_sample_offset
        );
        dst_sample_offset += blocks_per_chunk * 32u;
    }
    if (rem_blocks > 0) {
        DecodeCriterionAdpcmBlocks(
            raw_bytes.data() + num_full_chunks * chunk_size,
            static_cast<int>(rem_blocks),
            pcm.data() + dst_sample_offset
        );
    }

    // Trim trailing zero-padding silence (threshold = 40, margin = 60ms)
    constexpr int16_t kSilenceThreshold = 40;
    size_t last_active = 0;
    for (size_t i = pcm.size(); i > 0; --i) {
        const int32_t s = pcm[i - 1];
        if (std::abs(s) > kSilenceThreshold) {
            last_active = i - 1;
            break;
        }
    }
    if (last_active > 0) {
        const size_t margin_samples = (sample_rate * 60u) / 1000u;
        const size_t trimmed_len = std::min(pcm.size(), last_active + margin_samples);
        pcm.resize(trimmed_len);
    }
    return pcm;
}

void ResamplePcm16To48kFloat(const std::vector<int16_t>& pcm16, uint32_t src_rate, VoiceBuffer& out_buffer) {
    if (pcm16.empty() || src_rate == 0) return;
    constexpr uint32_t kTargetRate = 48000;

    if (src_rate == kTargetRate) {
        out_buffer.samples.resize(pcm16.size());
        for (size_t i = 0; i < pcm16.size(); ++i) {
            out_buffer.samples[i] = static_cast<float>(pcm16[i]) / 32768.0f;
        }
    } else {
        const double ratio = static_cast<double>(src_rate) / static_cast<double>(kTargetRate);
        const size_t out_frames = static_cast<size_t>(static_cast<double>(pcm16.size()) / ratio);
        out_buffer.samples.resize(out_frames);

        for (size_t i = 0; i < out_frames; ++i) {
            const double src_pos = static_cast<double>(i) * ratio;
            const size_t idx = static_cast<size_t>(src_pos);
            const float frac = static_cast<float>(src_pos - static_cast<double>(idx));

            const float s0 = (idx < pcm16.size()) ? (static_cast<float>(pcm16[idx]) / 32768.0f) : 0.0f;
            const float s1 = (idx + 1 < pcm16.size()) ? (static_cast<float>(pcm16[idx + 1]) / 32768.0f) : s0;
            out_buffer.samples[i] = s0 + (s1 - s0) * frac;
        }
    }
    out_buffer.sample_rate = kTargetRate;
}

} // namespace

const char* VoiceBank::CueToName(VoiceCue cue) {
    const size_t idx = static_cast<size_t>(cue);
    if (idx < kCueNames.size()) {
        return kCueNames[idx];
    }
    return "";
}

bool VoiceBank::NameToCue(std::string_view name, VoiceCue& out_cue) {
    if (name.empty() || name == "-") return false;
    for (size_t i = 0; i < kCueNames.size(); ++i) {
        if (name == kCueNames[i]) {
            out_cue = static_cast<VoiceCue>(i);
            return true;
        }
    }
    return false;
}

std::filesystem::path VoiceBank::FindCatalogFile(const std::filesystem::path& hint) const {
    namespace fs = std::filesystem;
    std::error_code ec;

    if (!hint.empty()) {
        if (fs::is_regular_file(hint, ec)) return hint;
        if (fs::is_regular_file(hint / "config" / "tdm" / "voice_catalog.csv", ec)) {
            return hint / "config" / "tdm" / "voice_catalog.csv";
        }
        if (fs::is_regular_file(hint / "voice_catalog.csv", ec)) {
            return hint / "voice_catalog.csv";
        }
    }

    // from the executable's folder first: a shortcut can start it anywhere
    for (fs::path search : {app::ExeDir(), fs::current_path(ec)}) {
        for (int i = 0; i < 6 && !search.empty(); ++i) {
            const fs::path candidate = search / "config" / "tdm" / "voice_catalog.csv";
            if (fs::is_regular_file(candidate, ec)) {
                return candidate;
            }
            if (!search.has_parent_path() || search.parent_path() == search) break;
            search = search.parent_path();
        }
    }

    return {};
}

std::filesystem::path VoiceBank::FindAssetsDirectory(const std::filesystem::path& hint) const {
    namespace fs = std::filesystem;
    std::error_code ec;

    if (!hint.empty()) {
        if (fs::is_directory(hint / "assets", ec)) return hint / "assets";
        if (fs::is_directory(hint, ec) && fs::exists(hint / "Black.iso", ec)) return hint;
    }

    for (fs::path search : {app::ExeDir(), fs::current_path(ec)}) {
        for (int i = 0; i < 6 && !search.empty(); ++i) {
            if (fs::is_directory(search / "assets", ec)) {
                return search / "assets";
            }
            if (!search.has_parent_path() || search.parent_path() == search) break;
            search = search.parent_path();
        }
    }

    return {};
}

bool VoiceBank::LoadCatalogCsv(const std::filesystem::path& csv_path) {
    std::ifstream file(csv_path);
    if (!file.is_open()) return false;

    catalog_.clear();
    cue_to_catalog_idx_.fill(-1);

    std::string line;
    bool is_header = true;
    while (std::getline(file, line)) {
        if (line.empty()) continue;
        if (is_header) {
            is_header = false;
            continue;
        }
        const auto cols = ParseCsvRow(line);
        if (cols.size() < 12) continue;

        VoiceCatalogEntry entry{};
        entry.in_game_id = cols[0];
        entry.cue_name = cols[1];
        entry.category = cols[2];
        entry.scope = cols[3];
        entry.ssh_rel_path = cols[4];
        entry.bks_rel_path = cols[5];
        entry.track_index = static_cast<uint32_t>(std::strtoul(cols[6].c_str(), nullptr, 10));
        entry.sector_offset = static_cast<uint32_t>(std::strtoul(cols[7].c_str(), nullptr, 10));
        entry.sector_count = static_cast<uint32_t>(std::strtoul(cols[8].c_str(), nullptr, 10));
        entry.duration_seconds = std::strtof(cols[9].c_str(), nullptr);
        entry.language = cols[10];
        entry.transcription = cols[11];

        const int32_t catalog_idx = static_cast<int32_t>(catalog_.size());
        VoiceCue mapped_cue{};
        if (NameToCue(entry.cue_name, mapped_cue)) {
            cue_to_catalog_idx_[static_cast<size_t>(mapped_cue)] = catalog_idx;
        }
        catalog_.push_back(std::move(entry));
    }

    return !catalog_.empty();
}

bool VoiceBank::LoadCuesFromIso(const std::filesystem::path& assets_dir) {
    namespace fs = std::filesystem;
    std::error_code ec;

    // Locate any Xbox ISO inside assets_dir as primary container
    XboxIsoArchive iso;
    bool iso_open = false;
    std::vector<fs::path> iso_candidates;
    for (const auto& entry : fs::directory_iterator(assets_dir, ec)) {
        std::string ext = ToUpperAscii(entry.path().extension().string());
        if (ext == ".ISO" && (entry.is_regular_file(ec) || entry.is_symlink(ec))) {
            iso_candidates.push_back(entry.path());
        }
    }
    std::sort(iso_candidates.begin(), iso_candidates.end());
    for (const auto& iso_path : iso_candidates) {
        if (iso.Open(iso_path)) {
            iso_open = true;
            break;
        }
    }

    auto read_full_file = [&](std::string_view rel_path, std::vector<uint8_t>& out) -> bool {
        fs::path host_file;
        if (ResolveHostAssetFile(assets_dir, rel_path, host_file)) {
            std::ifstream f(host_file, std::ios::binary);
            if (!f) return false;
            out.assign(std::istreambuf_iterator<char>(f), {});
            return !out.empty();
        }
        if (iso_open) {
            const auto* entry = iso.Find(rel_path);
            if (entry && !entry->is_dir) {
                return iso.ReadEntrySlice(*entry, 0, entry->size, out);
            }
        }
        return false;
    };

    auto read_file_slice = [&](std::string_view rel_path, uint64_t offset, uint32_t size, std::vector<uint8_t>& out) -> bool {
        fs::path host_file;
        if (ResolveHostAssetFile(assets_dir, rel_path, host_file)) {
            std::ifstream f(host_file, std::ios::binary);
            if (!f) return false;
            f.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
            if (!f) return false;
            out.resize(size);
            return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size)));
        }
        if (iso_open) {
            const auto* entry = iso.Find(rel_path);
            if (entry && !entry->is_dir) {
                return iso.ReadEntrySlice(*entry, offset, size, out);
            }
        }
        return false;
    };

    // Cache .ssh header files by path so each bank header is read only once
    std::unordered_map<std::string, std::vector<uint8_t>> ssh_cache;
    size_t loaded_count = 0;

    for (size_t cue_i = 0; cue_i < cue_to_catalog_idx_.size(); ++cue_i) {
        const int32_t cat_idx = cue_to_catalog_idx_[cue_i];
        if (cat_idx < 0 || static_cast<size_t>(cat_idx) >= catalog_.size()) continue;

        const VoiceCatalogEntry& desc = catalog_[static_cast<size_t>(cat_idx)];
        auto it = ssh_cache.find(desc.ssh_rel_path);
        if (it == ssh_cache.end()) {
            std::vector<uint8_t> ssh_bytes;
            if (!read_full_file(desc.ssh_rel_path, ssh_bytes)) {
                continue;
            }
            it = ssh_cache.emplace(desc.ssh_rel_path, std::move(ssh_bytes)).first;
        }

        const auto& ssh_data = it->second;
        if (ssh_data.size() < 32) continue;

        uint32_t block_size = ReadU32LE(ssh_data.data() + 16);
        if (block_size == 0) block_size = 16384;
        const uint16_t track_count = ReadU16LE(ssh_data.data() + 22);
        const uint32_t table_offset = ReadU32LE(ssh_data.data() + 24);

        if (desc.track_index >= track_count) continue;
        const size_t entry_offset = static_cast<size_t>(table_offset) + static_cast<size_t>(desc.track_index) * 8u;
        if (entry_offset + 8u > ssh_data.size()) continue;

        const uint16_t sector_offset = ReadU16LE(ssh_data.data() + entry_offset);
        const uint16_t sector_count = ReadU16LE(ssh_data.data() + entry_offset + 2);
        uint32_t sample_rate = ReadU32LE(ssh_data.data() + entry_offset + 4);
        if (sample_rate == 0) sample_rate = 32000;

        const uint64_t byte_offset = static_cast<uint64_t>(sector_offset) * 2048ULL;
        const uint32_t byte_size = static_cast<uint32_t>(sector_count) * 2048u;
        if (byte_size == 0) continue;

        std::vector<uint8_t> raw_adpcm;
        if (!read_file_slice(desc.bks_rel_path, byte_offset, byte_size, raw_adpcm)) {
            continue;
        }

        const auto pcm16 = DecodeCriterionStream(raw_adpcm, block_size, sample_rate);
        if (pcm16.empty()) continue;

        ResamplePcm16To48kFloat(pcm16, sample_rate, buffers_[cue_i]);
        if (!buffers_[cue_i].samples.empty()) {
            ++loaded_count;
        }
    }

    return loaded_count > 0;
}

bool VoiceBank::Initialize(const std::filesystem::path& custom_root) {
    Unload();

    // Without the catalog the match has no voices at all (announcer, radio,
    // kill lines): say so, the bank used to give up without a word.
    const auto csv_path = FindCatalogFile(custom_root);
    if (csv_path.empty() || !LoadCatalogCsv(csv_path)) {
        LOGW("voice: bank result=no_catalog path=%s (config/tdm/voice_catalog.csv next to the game)",
             csv_path.empty() ? "none" : csv_path.string().c_str());
        return false;
    }

    const auto assets_dir = FindAssetsDirectory(custom_root);
    if (assets_dir.empty()) {
        LOGW("voice: bank result=no_assets catalog=%s", csv_path.string().c_str());
        return false;
    }

    loaded_ = LoadCuesFromIso(assets_dir);
    LOGI("voice: bank result=%s catalog=%s entries=%zu", loaded_ ? "loaded" : "no_cues",
         csv_path.string().c_str(), catalog_.size());
    return loaded_;
}

void VoiceBank::Unload() {
    for (auto& buf : buffers_) {
        buf.samples.clear();
        buf.samples.shrink_to_fit();
    }
    catalog_.clear();
    cue_to_catalog_idx_.fill(-1);
    loaded_ = false;
}

const VoiceBuffer* VoiceBank::Get(VoiceCue cue) const {
    const size_t idx = static_cast<size_t>(cue);
    if (idx >= buffers_.size()) return nullptr;
    if (buffers_[idx].samples.empty()) return nullptr;
    return &buffers_[idx];
}

const VoiceCatalogEntry* VoiceBank::GetCueCatalogEntry(VoiceCue cue) const {
    const size_t idx = static_cast<size_t>(cue);
    if (idx >= cue_to_catalog_idx_.size()) return nullptr;
    const int32_t cat_idx = cue_to_catalog_idx_[idx];
    if (cat_idx < 0 || static_cast<size_t>(cat_idx) >= catalog_.size()) return nullptr;
    return &catalog_[static_cast<size_t>(cat_idx)];
}

const VoiceCatalogEntry* VoiceBank::FindByTranscription(std::string_view text_query, std::string_view language_filter) const {
    if (text_query.empty()) return nullptr;
    const std::string want = ToUpperAscii(text_query);
    const std::string want_lang = ToUpperAscii(language_filter);

    for (const auto& entry : catalog_) {
        if (!want_lang.empty() && ToUpperAscii(entry.language) != want_lang) continue;
        if (ToUpperAscii(entry.transcription).find(want) != std::string::npos) {
            return &entry;
        }
    }
    return nullptr;
}

const VoiceCatalogEntry* VoiceBank::FindByInGameId(std::string_view in_game_id) const {
    for (const auto& entry : catalog_) {
        if (entry.in_game_id == in_game_id) {
            return &entry;
        }
    }
    return nullptr;
}

VoiceCue VoiceBank::SelectMatchStart(uint8_t team) const {
    static thread_local std::mt19937 rng(std::random_device{}());
    if (team == 1) {
        static const VoiceCue ru_starts[] = {
            VoiceCue::RuMatchStart,
            VoiceCue::RuToBattle,
            VoiceCue::RuRadio0123
        };
        std::uniform_int_distribution<size_t> dist(0, std::size(ru_starts) - 1);
        return ru_starts[dist(rng)];
    }
    static const VoiceCue en_starts[] = {
        VoiceCue::MatchStartBravo,
        VoiceCue::MatchStart,
        VoiceCue::EnAreaClear
    };
    std::uniform_int_distribution<size_t> dist(0, std::size(en_starts) - 1);
    return en_starts[dist(rng)];
}

VoiceCue VoiceBank::SelectMatchEnd(uint8_t team, bool won) const {
    if (team == 1) {
        return won ? VoiceCue::RuVictory : VoiceCue::RuDefeat;
    }
    return won ? VoiceCue::MatchEnd : VoiceCue::EnDefeat;
}

VoiceCue VoiceBank::SelectKillConfirm(bool female) const {
    return SelectFactionKillConfirm(0, false, false, female);
}

VoiceCue VoiceBank::SelectFactionKillConfirm(uint8_t team, bool headshot, bool multikill, bool female) const {
    static thread_local std::mt19937 rng(std::random_device{}());
    if (team == 1) {
        if (multikill) return VoiceCue::RuMultiKill;
        if (headshot) return VoiceCue::RuHeadshot;
        static const VoiceCue ru_kills[] = {
            VoiceCue::RuKillConfirm1,
            VoiceCue::RuKillConfirm2,
            VoiceCue::RuKillConfirm3
        };
        std::uniform_int_distribution<size_t> dist(0, std::size(ru_kills) - 1);
        return ru_kills[dist(rng)];
    }

    if (multikill) return VoiceCue::EnMultiKill;
    if (headshot) {
        static const VoiceCue hs_cues[] = {
            VoiceCue::EnHeadshot,
            VoiceCue::FemTargetDown,
            VoiceCue::TargetDown
        };
        std::uniform_int_distribution<size_t> dist(0, std::size(hs_cues) - 1);
        return hs_cues[dist(rng)];
    }
    if (female) {
        std::uniform_int_distribution<int> dist(0, 1);
        return dist(rng) == 0 ? VoiceCue::FemTargetDown : VoiceCue::FemTakeOver;
    }
    static const VoiceCue male_cues[] = {
        VoiceCue::EnemyDown,
        VoiceCue::EnemyDown2,
        VoiceCue::TargetDown,
        VoiceCue::BringDown
    };
    std::uniform_int_distribution<size_t> dist(0, std::size(male_cues) - 1);
    return male_cues[dist(rng)];
}

VoiceCue VoiceBank::SelectManDown(uint8_t team) const {
    static thread_local std::mt19937 rng(std::random_device{}());
    if (team == 1) {
        static const VoiceCue ru_mandown[] = {
            VoiceCue::RuManDown,
            VoiceCue::RuRadio0034,
            VoiceCue::RuRadio0035
        };
        std::uniform_int_distribution<size_t> dist(0, std::size(ru_mandown) - 1);
        return ru_mandown[dist(rng)];
    }
    return VoiceCue::EnManDown;
}

VoiceCue VoiceBank::SelectGrenadeThrow(uint8_t team) const {
    static thread_local std::mt19937 rng(std::random_device{}());
    if (team == 1) {
        std::uniform_int_distribution<int> dist(0, 1);
        return dist(rng) == 0 ? VoiceCue::RuGrenade1 : VoiceCue::RuGrenade2;
    }
    return VoiceCue::FireInTheHole;
}

VoiceCue VoiceBank::SelectIncomingGrenade(uint8_t team) const {
    if (team == 1) {
        return VoiceCue::RuTakeCover;
    }
    return VoiceCue::EnIncomingGrenade;
}

VoiceCue VoiceBank::SelectReloadCallout(uint8_t team) const {
    static thread_local std::mt19937 rng(std::random_device{}());
    if (team == 1) {
        static const VoiceCue ru_reloads[] = {
            VoiceCue::RuReloading1,
            VoiceCue::RuReloading2,
            VoiceCue::RuCoverMe
        };
        std::uniform_int_distribution<size_t> dist(0, std::size(ru_reloads) - 1);
        return ru_reloads[dist(rng)];
    }
    static const VoiceCue en_reloads[] = {
        VoiceCue::EnReloading,
        VoiceCue::EnCoverMe,
        VoiceCue::KeepMeCoverInFire
    };
    std::uniform_int_distribution<size_t> dist(0, std::size(en_reloads) - 1);
    return en_reloads[dist(rng)];
}

VoiceCue VoiceBank::SelectEnemySpotted(uint8_t team) const {
    static thread_local std::mt19937 rng(std::random_device{}());
    if (team == 1) {
        static const VoiceCue ru_spots[] = {
            VoiceCue::RuContact,
            VoiceCue::RuRadio0083,
            VoiceCue::RuRadio0123
        };
        std::uniform_int_distribution<size_t> dist(0, std::size(ru_spots) - 1);
        return ru_spots[dist(rng)];
    }
    static const VoiceCue en_spots[] = {
        VoiceCue::EnContact,
        VoiceCue::SniperAboveYou,
        VoiceCue::RpgKeepMoving
    };
    std::uniform_int_distribution<size_t> dist(0, std::size(en_spots) - 1);
    return en_spots[dist(rng)];
}

VoiceCue VoiceBank::SelectRussianChatter() const {
    static thread_local std::mt19937 rng(std::random_device{}());
    static const VoiceCue ru_cues[] = {
        VoiceCue::RuRadio0034,
        VoiceCue::RuRadio0035,
        VoiceCue::RuRadio0051,
        VoiceCue::RuRadio0083,
        VoiceCue::RuRadio0123,
        VoiceCue::RuRadio0135
    };
    std::uniform_int_distribution<size_t> dist(0, std::size(ru_cues) - 1);
    return ru_cues[dist(rng)];
}

VoiceCue VoiceBank::SelectTacticalOrder(uint8_t team) const {
    static thread_local std::mt19937 rng(std::random_device{}());
    if (team == 1) {
        static const VoiceCue ru_orders[] = {
            VoiceCue::RuRadio0051,
            VoiceCue::RuRadio0123,
            VoiceCue::RuRadio0135,
            VoiceCue::RuCoverMe
        };
        std::uniform_int_distribution<size_t> dist(0, std::size(ru_orders) - 1);
        return ru_orders[dist(rng)];
    }
    static const VoiceCue order_cues[] = {
        VoiceCue::MoveMoveMove,
        VoiceCue::MoveYourAss,
        VoiceCue::Moving,
        VoiceCue::MovingCoverMe,
        VoiceCue::KeepMeCoverInFire,
        VoiceCue::CopyThat
    };
    std::uniform_int_distribution<size_t> dist(0, std::size(order_cues) - 1);
    return order_cues[dist(rng)];
}

VoiceCue VoiceBank::SelectDamageVoice(uint8_t team) const {
    static thread_local std::mt19937 rng(std::random_device{}());
    if (team == 1) {
        static const VoiceCue ru_damage[] = {
            VoiceCue::RuUnderFire,
            VoiceCue::RuNeedHelp,
            VoiceCue::RuRadio0035
        };
        std::uniform_int_distribution<size_t> dist(0, std::size(ru_damage) - 1);
        return ru_damage[dist(rng)];
    }
    static const VoiceCue damage_cues[] = {
        VoiceCue::GotDamage,
        VoiceCue::NeedFix,
        VoiceCue::AdrenalinPhrase
    };
    std::uniform_int_distribution<size_t> dist(0, std::size(damage_cues) - 1);
    return damage_cues[dist(rng)];
}

VoiceCue VoiceBank::SelectPainGrunt() const {
    static thread_local std::mt19937 rng(std::random_device{}());
    static const VoiceCue grunts[] = {
        VoiceCue::AhHit,
        VoiceCue::PainHitFast
    };
    std::uniform_int_distribution<size_t> dist(0, std::size(grunts) - 1);
    return grunts[dist(rng)];
}

VoiceBank& GetVoiceBank() {
    static VoiceBank instance;
    return instance;
}

} // namespace game::mp::audio
