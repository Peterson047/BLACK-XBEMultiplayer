#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace game::mp::audio {

enum class VoiceCue : uint32_t {
    // Black Ops (English) - Match Flow
    MatchStart = 0,
    MatchStartBravo,
    EnAreaClear,
    MatchEnd,
    EnDefeat,

    // Black Ops (English) - Kills, Headshot, Multi-Kill, Man Down
    EnemyDown,
    EnemyDown2,
    TargetDown,
    BringDown,
    FemTargetDown,
    FemTakeOver,
    EnHeadshot,
    EnMultiKill,
    EnManDown,

    // Black Ops (English) - Grenades, Reload, Spotting & Orders
    FireInTheHole,
    EnIncomingGrenade,
    EnReloading,
    EnCoverMe,
    EnContact,
    RpgKeepMoving,
    SniperAboveYou,
    MoveMoveMove,
    MoveYourAss,
    Moving,
    MovingCoverMe,
    KeepMeCoverInFire,
    CopyThat,
    GetFuckOutAreThere,

    // Black Ops (English) - Health & Suppression
    GotDamage,
    NeedFix,
    AdrenalinPhrase,

    // Seventh Wave (Russian) - Match Flow, Kills, Grenades, Reload, Spotting & Damage
    RuMatchStart,
    RuToBattle,
    RuVictory,
    RuDefeat,
    RuKillConfirm1,
    RuKillConfirm2,
    RuKillConfirm3,
    RuHeadshot,
    RuMultiKill,
    RuManDown,
    RuGrenade1,
    RuGrenade2,
    RuTakeCover,
    RuReloading1,
    RuReloading2,
    RuCoverMe,
    RuContact,
    RuUnderFire,
    RuNeedHelp,
    RuRadio0034,
    RuRadio0035,
    RuRadio0051,
    RuRadio0083,
    RuRadio0123,
    RuRadio0135,

    // Shared Physical Actions & Combat SFX
    DieAgonizing,
    AhHit,
    PainHitFast,
    PunchWhistle,
    JumpOrMelee,

    Count
};

// Entry loaded from config/tdm/voice_catalog.csv linking Whisper transcription to ISO bank/track
struct VoiceCatalogEntry {
    std::string in_game_id;         // e.g. "level_07_EN#0011"
    std::string cue_name;           // e.g. "FireInTheHole" or "-"
    std::string category;           // e.g. "grenade_hazard"
    std::string scope;              // e.g. "Spatial3D_and_Team"
    std::string ssh_rel_path;       // e.g. "levels/level_07/spch_EN.ssh"
    std::string bks_rel_path;       // e.g. "levels/level_07/spch_EN.bks"
    uint32_t track_index = 0;       // Track index inside .ssh/.bks
    uint32_t sector_offset = 0;     // 2048-byte sector offset inside .bks
    uint32_t sector_count = 0;      // 2048-byte sector count
    float duration_seconds = 0.0f;  // Duration in seconds
    std::string language;           // "en", "ru", "sfx"
    std::string transcription;      // Local Whisper transcription
};

struct VoiceBuffer {
    std::vector<float> samples; // 48 kHz Mono Float32
    uint32_t sample_rate = 48000;
};

class VoiceBank {
public:
    VoiceBank() = default;
    ~VoiceBank() = default;

    VoiceBank(const VoiceBank&) = delete;
    VoiceBank& operator=(const VoiceBank&) = delete;

    // 1. Loads the versioned transcription catalog table (config/tdm/voice_catalog.csv)
    // 2. Resolves each VoiceCue by cue_name / transcription in the catalog
    // 3. Extracts and decodes the Criterion 19-byte ADPCM streams directly from assets/Black.iso
    bool Initialize(const std::filesystem::path& custom_root = {});
    bool IsLoaded() const { return loaded_; }
    void Unload();

    const VoiceBuffer* Get(VoiceCue cue) const;
    const VoiceCatalogEntry* GetCueCatalogEntry(VoiceCue cue) const;

    // Catalog lookup helpers (by Whisper transcription substring or in-game ID)
    const std::vector<VoiceCatalogEntry>& GetCatalog() const { return catalog_; }
    const VoiceCatalogEntry* FindByTranscription(std::string_view text_query, std::string_view language_filter = {}) const;
    const VoiceCatalogEntry* FindByInGameId(std::string_view in_game_id) const;

    static const char* CueToName(VoiceCue cue);
    static bool NameToCue(std::string_view name, VoiceCue& out_cue);

    // Faction-aware selectors (team 0 = Black Ops [EN], team 1 = Seventh Wave [RU])
    VoiceCue SelectMatchStart(uint8_t team = 0) const;
    VoiceCue SelectMatchEnd(uint8_t team = 0, bool won = true) const;
    VoiceCue SelectKillConfirm(bool female = false) const;
    VoiceCue SelectFactionKillConfirm(uint8_t team, bool headshot = false, bool multikill = false, bool female = false) const;
    VoiceCue SelectManDown(uint8_t team) const;
    VoiceCue SelectGrenadeThrow(uint8_t team) const;
    VoiceCue SelectIncomingGrenade(uint8_t team) const;
    VoiceCue SelectReloadCallout(uint8_t team) const;
    VoiceCue SelectEnemySpotted(uint8_t team) const;
    VoiceCue SelectRussianChatter() const;
    VoiceCue SelectTacticalOrder(uint8_t team = 0) const;
    VoiceCue SelectDamageVoice(uint8_t team = 0) const;
    VoiceCue SelectPainGrunt() const;

private:
    std::filesystem::path FindCatalogFile(const std::filesystem::path& hint) const;
    std::filesystem::path FindAssetsDirectory(const std::filesystem::path& hint) const;
    bool LoadCatalogCsv(const std::filesystem::path& csv_path);
    bool LoadCuesFromIso(const std::filesystem::path& assets_dir);

    std::vector<VoiceCatalogEntry> catalog_;
    std::array<int32_t, static_cast<size_t>(VoiceCue::Count)> cue_to_catalog_idx_{};
    std::array<VoiceBuffer, static_cast<size_t>(VoiceCue::Count)> buffers_;
    bool loaded_ = false;
};

VoiceBank& GetVoiceBank();

} // namespace game::mp::audio
