// The game in assets: its files, or a disc image (.iso) with this executable's xbe on it. The xbe must be the one
// this executable was recompiled from; another release's would run its own data under this code. The Europe xbe is
// turned into the US one by europe.patch (tools/europe_patch.py); the rest of the Europe disc is the US files plus
// its languages.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <SDL3/SDL.h>
#endif

#include <algorithm>
#include <cstdlib>
#include <cwctype>
#include <fstream>

#include "app/app.h"
#include "core/log.h"
#include "game_files.h"
#include "image_symbols.h"
#include "kernel/crypto.h"
#include "kernel/disc.h"

extern const char kImageSha1[];  // the xbe recompiled into this executable, written by CMake

#ifndef _WIN32
extern "C" const uint8_t kEuropePatchStart[];
extern "C" const uint8_t kEuropePatchEnd[];
#endif

namespace app {

namespace {

namespace fs = std::filesystem;

// assets beside the exe or in any folder above it (the build output)
fs::path FindAssets() {
    auto dir = ExeDir();
    std::error_code ec;
    for (int i = 0; i < 6; i++) {
        if (fs::is_directory(dir / "assets", ec)) return dir / "assets";
        if (!dir.has_parent_path() || dir.parent_path() == dir) break;
        dir = dir.parent_path();
    }
    return {};
}

std::string Sha1(const std::vector<uint8_t>& data) {
    alignas(8) uint8_t ctx[128];
    uint8_t digest[20];
    crypto::ShaInit(ctx);
    crypto::ShaUpdate(ctx, data.data(), data.size());
    crypto::ShaFinal(ctx, digest);
    std::string hex;
    for (uint8_t b : digest) {
        hex += "0123456789abcdef"[b >> 4];
        hex += "0123456789abcdef"[b & 15];
    }
    return hex;
}

bool ReadHostFile(const fs::path& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

constexpr char kEuropeSha1[] = "796ad8369354e48aa15644d4707dd70bd3bc3b4c";

class PatchReader {
public:
    PatchReader(const uint8_t* data, size_t size) : at_(data), end_(data + size) {}
    bool Done() const { return at_ == end_; }
    bool Failed() const { return failed_; }

    uint8_t Byte() {
        if (at_ == end_) {
            failed_ = true;
            return 0;
        }
        return *at_++;
    }

    // 7 bits a byte, low first
    uint64_t Number() {
        uint64_t n = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            uint8_t b = Byte();
            n |= uint64_t(b & 0x7F) << shift;
            if (b < 0x80) return n;
        }
        failed_ = true;
        return 0;
    }

private:
    const uint8_t* at_;
    const uint8_t* end_;
    bool failed_ = false;
};

// europe.patch applied to the Europe xbe, block by block
struct EuropePatch {
    const std::vector<uint8_t>& from;
    PatchReader patch;
    uint64_t read = 0;
    std::vector<uint8_t> out;

    // bytes copied from the Europe xbe with a few of them changed, new bytes, then a move of the read position
    bool ApplyBlock() {
        uint64_t copy = patch.Number();
        if (read > from.size() || copy > from.size() - read) return false;
        size_t start = out.size();
        out.insert(out.end(), from.begin() + read, from.begin() + read + copy);
        uint64_t changes = patch.Number();
        uint64_t at = 0;
        for (uint64_t i = 0; i < changes && !patch.Failed(); i++) {
            at += patch.Number();
            if (at >= copy) return false;
            out[start + at] += patch.Byte();
            at++;
        }
        uint64_t added = patch.Number();
        for (uint64_t i = 0; i < added && !patch.Failed(); i++) out.push_back(patch.Byte());
        return MoveRead(read + copy) && !patch.Failed();
    }

    // even moves forward by half, odd back by half plus one
    bool MoveRead(uint64_t from_end) {
        uint64_t move = patch.Number();
        uint64_t distance = move >> 1;
        if (distance > from.size()) return false;
        if (!(move & 1)) {
            read = from_end + distance;
            return true;
        }
        if (distance >= from_end) return false;
        read = from_end - distance - 1;
        return true;
    }
};

// europe.patch from the executable's resources or embedded binary
bool LoadEuropePatch(const uint8_t*& data, size_t& size) {
#ifdef _WIN32
    HRSRC res = FindResourceW(nullptr, L"EUROPE", RT_RCDATA);
    if (!res) return false;
    data = static_cast<const uint8_t*>(LockResource(LoadResource(nullptr, res)));
    size = SizeofResource(nullptr, res);
    return data && size;
#else
    data = ::kEuropePatchStart;
    size = size_t(::kEuropePatchEnd - ::kEuropePatchStart);
    return data && size;
#endif
}

// the US xbe in place of the Europe one; false leaves it as it was
bool ConvertEurope(std::vector<uint8_t>& xbe) {
    const uint8_t* data = nullptr;
    size_t size = 0;
    if (!LoadEuropePatch(data, size)) return false;
    EuropePatch europe{xbe, PatchReader(data, size)};
    while (!europe.patch.Done())
        if (!europe.ApplyBlock()) return false;
    xbe = std::move(europe.out);
    return true;
}

}  // namespace

bool FindGame(GameFiles& game) {
    fs::path assets = FindAssets();
    std::vector<fs::path> isos;
    std::error_code ec;
    if (!assets.empty())
        for (auto& e : fs::directory_iterator(assets, ec)) {
            std::wstring ext = e.path().extension().wstring();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) { return wchar_t(std::towlower(c)); });
            if (ext == L".iso" && (e.is_regular_file(ec) || e.is_symlink(ec))) isos.push_back(e.path());
        }
    std::sort(isos.begin(), isos.end());

    // the first copy with this xbe wins, the extracted files before any image; another release is kept to offer
    GameFiles other;
    std::unique_ptr<kernel::Disc> other_disc;
    fs::path other_name;
    auto consider = [&](const fs::path& name, std::vector<uint8_t> xbe, std::unique_ptr<kernel::Disc> disc) {
        std::string sha = Sha1(xbe);
        bool europe = sha == kEuropeSha1;
        if (europe) europe = ConvertEurope(xbe);
        std::string image_sha = europe ? Sha1(xbe) : sha;
        bool match = image_sha == kImageSha1;
        const char* release = europe ? ", Europe release" : "";
        LOGR("Game: %s in %s, sha1 %s%s%s", IMAGE_XBE, name.string().c_str(), sha.c_str(), release,
             match ? "" : ", another release");
        if (match) {
            game = {assets, std::move(xbe)};
            kernel::MountDisc(std::move(disc));
            return true;
        }
        if (other_name.empty()) {
            other = {assets, std::move(xbe)};
            other_disc = std::move(disc);
            other_name = name;
        }
        return false;
    };

    std::vector<uint8_t> xbe;
    bool extracted = !assets.empty() && ReadHostFile(assets / IMAGE_XBE, xbe) && fs::exists(assets / "GlobData.bin", ec);
    if (extracted && consider(assets, std::move(xbe), nullptr)) return true;
    for (const fs::path& iso : isos) {
        auto disc = std::make_unique<kernel::Disc>();
        std::string error;
        if (!disc->Open(iso, error)) {
            LOGW("game: %s: %s", iso.string().c_str(), error.c_str());
            continue;
        }
        if (!disc->Load(IMAGE_XBE, xbe)) {
            LOGW("game: %s has no %s", iso.string().c_str(), IMAGE_XBE);
            continue;
        }
        if (consider(iso, std::move(xbe), std::move(disc))) return true;
    }

    if (other_name.empty()) {
#ifdef _WIN32
        MessageBoxW(nullptr, kGame.missing, kGame.short_title, MB_ICONERROR);
#else
        std::string missing_str;
        if (kGame.missing) {
            for (const wchar_t* p = kGame.missing; *p; p++) missing_str += char(*p);
        }
        std::string title_str;
        if (kGame.short_title) {
            for (const wchar_t* p = kGame.short_title; *p; p++) title_str += char(*p);
        }
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title_str.c_str(), missing_str.c_str(), nullptr);
#endif
        return false;
    }
#ifdef _WIN32
    std::wstring text = other_name.filename().wstring() +
                        L" is a different release of the game than this build was made from, and will most likely "
                        L"crash.\n\nStart it anyway?";
    int answer = MessageBoxW(nullptr, text.c_str(), kGame.short_title, MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2);
    if (answer != IDYES) return false;
#else
    std::string text = other_name.filename().string() +
                       " is a different release of the game than this build was made from, and will most likely crash.\n\nStart it anyway?";
    std::string title_str;
    if (kGame.short_title) {
        for (const wchar_t* p = kGame.short_title; *p; p++) title_str += char(*p);
    }
    const SDL_MessageBoxButtonData buttons[] = {
        { SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "No" },
        { 0, 1, "Yes" },
    };
    SDL_MessageBoxData mbdata = {
        SDL_MESSAGEBOX_WARNING,
        nullptr,
        title_str.c_str(),
        text.c_str(),
        2,
        buttons,
        nullptr
    };
    int buttonid = 0;
    SDL_ShowMessageBox(&mbdata, &buttonid);
    if (buttonid != 1) return false;
#endif
    game = std::move(other);
    kernel::MountDisc(std::move(other_disc));
    return true;
}

namespace {

// Quoted for a shell command line; paths in practice don't carry a literal '"'.
std::string Quoted(const fs::path& p) { return "\"" + p.string() + "\""; }

bool Quiet(const std::string& command) {
#ifdef _WIN32
    // cmd.exe's /C quote-stripping only leaves a command's own quoted segments alone when the
    // whole command line is wrapped in one more, outermost pair of quotes; with more than one
    // quoted argument (the interpreter's path and each script argument, here) and no outer pair,
    // it strips the first and last quote on the line instead, breaking the command it finds.
    return std::system(("\"" + command + " >NUL 2>&1\"").c_str()) == 0;
#else
    return std::system((command + " >/dev/null 2>&1").c_str()) == 0;
#endif
}

// A Windows package can carry its own Python (python/python.exe, beside tools/ and windows/) so
// players never need one installed; checked first, by full path, so it's used regardless of PATH.
// Falls back to whatever "python3"/"python" is on PATH otherwise (every platform, and a Windows
// package without the bundled folder). The first of these that actually runs (--version) wins.
std::string FindPython(const fs::path& root) {
#ifdef _WIN32
    fs::path bundled = root / "python" / "python.exe";
    std::error_code ec;
    if (fs::exists(bundled, ec) && Quiet(Quoted(bundled) + " --version")) return Quoted(bundled);
#endif
    for (const char* name : {"python3", "python"})
        if (Quiet(std::string(name) + " --version")) return name;
    return {};
}

}  // namespace

void EnsureMultiplayerAssets(const fs::path& assets) {
    std::error_code ec;
    fs::path iso;
    for (auto& e : fs::directory_iterator(assets, ec)) {
        std::wstring ext = e.path().extension().wstring();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](wchar_t c) { return wchar_t(std::towlower(c)); });
        if (ext == L".iso" && (e.is_regular_file(ec) || e.is_symlink(ec))) {
            iso = e.path();
            break;
        }
    }
    if (iso.empty()) return;  // extracted files instead of a disc image: nothing to build

    const fs::path package = assets / "levels" / "level_mp00";
    const bool have_weapons = fs::is_directory(package / "fpguns", ec) && !fs::is_empty(package / "fpguns", ec);
    const bool have_audio = fs::exists(assets / "pvp_audio" / "arsenal.bin", ec) &&
                             fs::exists(assets / "pvp_audio" / "arsenal.awd", ec);
    // The cemetery (level 5) ships only half of the arsenal's guns on the disc: buying a
    // missing one (the M16, the P90...) was the game's "dirty disc" screen. The same
    // pairs as Veblensk's package go into its folder, which the game reads before the disc.
    const fs::path cemetery = assets / "levels" / "level_05";
    const bool have_cemetery = fs::exists(cemetery / "fpguns" / "bg1_m16.db", ec);
    if (have_weapons && have_audio && have_cemetery) return;  // already built, most runs take this path

    const fs::path root = assets.parent_path();
    const fs::path extract_script = root / "tools" / "extract_mp_map.py";
    const fs::path weapons_script = root / "tools" / "prepare_pvp_weapons.py";
    if (!fs::exists(extract_script, ec) || !fs::exists(weapons_script, ec)) return;  // a dev checkout without tools/

    const std::string python = FindPython(root);
    if (python.empty()) {
        LOGW("setup: no Python interpreter found (bundled or on PATH); run windows\\setup.bat (or "
             "tools/extract_mp_map.py and tools/prepare_pvp_weapons.py by hand) to enable multiplayer");
        return;
    }

    if (!have_weapons || !have_audio) {
        LOGI("setup: building the multiplayer package from %s (first run only)", iso.string().c_str());
        std::string extract = python + " " + Quoted(extract_script) + " --iso " + Quoted(iso) + " --out " + Quoted(package);
        if (!Quiet(extract)) {
            LOGW("setup: extract_mp_map.py failed; run windows\\setup.bat by hand to see why");
            return;
        }
        std::string weapons = python + " " + Quoted(weapons_script) + " --iso " + Quoted(iso) + " --package " + Quoted(package);
        if (!Quiet(weapons)) {
            LOGW("setup: prepare_pvp_weapons.py failed; run windows\\setup.bat by hand to see why");
            return;
        }
        LOGI("setup: multiplayer package ready");
    }
    if (!have_cemetery) {
        fs::create_directories(cemetery, ec);
        std::string weapons = python + " " + Quoted(weapons_script) + " --iso " + Quoted(iso) + " --package " + Quoted(cemetery);
        if (!Quiet(weapons)) {
            LOGW("setup: the cemetery's guns failed (prepare_pvp_weapons.py --package levels/level_05)");
            return;
        }
        LOGI("setup: the cemetery's guns are ready");
    }
}

}  // namespace app
