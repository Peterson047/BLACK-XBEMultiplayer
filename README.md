# BLACK Online / BLACK-XBEMultiplayer (`v0.6.1`)

![BLACK Multiplayer](public/cover_mp.png)

An unofficial open-source multiplayer port of the original Xbox game **BLACK** (2006), built on top of a native static recompilation (`x86_64` Linux & Windows via SDL3 + Vulkan, plus an experimental WebAssembly/WebGPU browser client).

It adds **Seamless Campaign Co-op**, **Team Deathmatch (TDM)**, a **dedicated server + WebSocket bridge**, and an optional **self-hosted control plane** for identity, moderation, and Discord notifications.

> [!IMPORTANT]
> **No original game assets are included in this repository.**
> You must supply `default.xbe` and the game files (or `.iso` disc image) from your own legally acquired copy of **BLACK** (original Xbox, USA or Europe release) to build or play.

---

## Features

### Multiplayer
- **Seamless Campaign Co-op** — Play through campaign missions together with player names, revive mechanics, NPC/world synchronization, and room-code relay support (native and browser).
- **Team Deathmatch (TDM)** — Black Ops vs. Seventh Wave up to 8 players, with host/guest and dedicated server support, weapon armory, scoreboard, killfeed, killmarks, spatialized gunshot/footstep audio, optional health regeneration, and map rotation.
- **Browser Client (Wasm64 / WebGPU)** — Play in modern WebGPU-capable browsers (desktop & mobile touch controls) via the included WebSocket-to-UDP bridge (`server/web_bridge.py`).
- **Dedicated Server & Self-Hosted Stack** — Headless dedicated server (`--dedicated`, fixed 60 Hz tick, null renderer), Docker Compose deployment (`deploy/`), optional control plane (`server/control_plane/`), admin UI (`server/admin_ui/`), and Discord webhook notifications (`deploy/discord-notify/`).
- **Tactical UI & Localization** — Unified `F10` overlay menu with English and Brazilian Portuguese (`en` / `pt-BR`) interface support.

### Base Port Enhancements
- **Display** — Monitor selection, Fullscreen/Borderless/Windowed (Wayland & X11), arbitrary output & render resolution (20%–200%), horizontal & viewmodel FOV, unlimited or custom FPS cap (replacing the original 30 FPS cap), V-Sync, FPS counter, and FMV aspect scaling.
- **Graphics** — MSAA (2x/4x/8x), SMAA, anisotropic filtering, extended draw distance (2x/4x/8x), ambient occlusion (SSAO/GTAO), and reload blur toggle.
- **Input** — Full mouse & keyboard with relative mouse mode, rebindable controls, sprint, scroll-wheel scope zoom, SDL3 controller support, and mobile touch controls on web.
- **General** — Skip intro, pause on focus loss, and custom menu cursor (`cursor.png` / `cursor.dds`).

---

## System Requirements

### Minimum (Native Linux / Windows)
- **OS**: 64-bit Linux (Ubuntu 22.04+, Fedora 39+, Arch Linux, etc.) or 64-bit Windows
- **CPU**: 2+ cores with SSE4.2 and POPCNT (`x86-64-v2`)
- **GPU**: Vulkan 1.2+ capable GPU (NVIDIA GTX 900+, AMD GCN 1.2+ / RADV, Intel HD 500+ / ANV)
- **Memory**: 4 GB RAM
- **Storage**: 2 GB for game files and saves

---

## Building from Source

### 1. Clone the Repository
```bash
git clone https://github.com/Peterson047/BLACK-XBEMultiplayer.git
cd BLACK-XBEMultiplayer
```

### 2. Add Your Game Files
Place your legally obtained game files in the `assets/` folder:
- `default.xbe` from the **USA** release is required for static recompilation.
- Place either the extracted game files or the `.iso` disc image (USA or Europe release) alongside it in `assets/`.

### 3. Install Dependencies (Linux)
Install `clang`, `lld`, `cmake`, `ninja`, and the Vulkan/X11/Wayland/audio development headers:

- **Ubuntu / Debian / Linux Mint / Pop!\_OS:**
  ```bash
  sudo apt update && sudo apt install -y \
      clang lld cmake ninja-build git pkg-config \
      libvulkan-dev libshaderc-dev \
      libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxfixes-dev \
      libwayland-dev wayland-protocols libxkbcommon-dev \
      libasound2-dev libpulse-dev
  ```

- **Fedora:**
  ```bash
  sudo dnf install -y \
      clang lld cmake ninja-build git pkgconf-pkg-config \
      vulkan-loader-devel libshaderc-devel \
      libX11-devel libXext-devel libXrandr-devel libXcursor-devel libXi-devel libXfixes-devel \
      wayland-devel wayland-protocols-devel libxkbcommon-devel \
      alsa-lib-devel pulseaudio-libs-devel
  ```

- **Arch Linux / CachyOS / Manjaro:**
  ```bash
  sudo pacman -S --needed \
      clang lld cmake ninja git pkgconf \
      vulkan-headers vulkan-icd-loader shaderc \
      libx11 libxext libxrandr libxcursor libxi libxfixes \
      wayland wayland-protocols libxkbcommon \
      alsa-lib libpulse
  ```

> [!TIP]
> `./build.sh` automatically checks for required tools and libraries and can install missing packages on Ubuntu/Debian (`apt`), Fedora (`dnf`), and Arch Linux (`pacman`).

### 4. Build
- **Linux:**
  ```bash
  ./build.sh
  ```
  The first build statically recompiles the game executable and can take 30–90 minutes depending on your CPU. When finished, run:
  ```bash
  ./out/build/release/BLACK
  ```
- **Windows:** See [docs/BUILD-WINDOWS.md](docs/BUILD-WINDOWS.md) and `build.bat`.

---

## Self-Hosting & Deployment

All server and deployment configurations use neutral placeholders (`example.com`, `127.0.0.1`) by default. Copy the `.example` templates and configure your own environment:

- **Native Dedicated Server:** Copy `server/server.toml.example` to `server/server.toml` — see [server/README.md](server/README.md).
- **WebSocket Bridge & Browser Client:** See [server/WEB-MULTIPLAYER.md](server/WEB-MULTIPLAYER.md) and [deploy/web/README.md](deploy/web/README.md).
- **Parallel Release & Control Plane Stack (Docker):** See [deploy/release/README.md](deploy/release/README.md) and [docs/v0.6/DB-RUNBOOK-F4.md](docs/v0.6/DB-RUNBOOK-F4.md).
- **Discord Notifications:** Copy `deploy/discord-notify/discord-notify.env.example` — see [deploy/discord-notify/README.md](deploy/discord-notify/README.md).

---

## Testing

- **PvP / Core C++ test suite:**
  ```bash
  bash tools/pvp_dev_check.sh
  ```
- **Python & Node.js test suites (bridge, control plane, web client):**
  ```bash
  python3 -m unittest discover -s tests -p "test_*.py"
  node tests/test_web_input.mjs
  node tests/test_interface_language.mjs
  ```

See [tests/README.md](tests/README.md) and [docs/README.md](docs/README.md) for more details.

---

## Repository Structure

| Path | Description |
| --- | --- |
| `src/` | Native C++ host, Vulkan/D3D12 renderers, SDL3/audio, TDM multiplayer (`src/game/mp/`), seamless co-op (`src/game/seamless/`), network (`src/net/`), and WebAssembly bindings (`src/web/`) |
| `sdk/` | Xbox XBE recompilation runtime SDK (upstream MIT) |
| `web/` | Browser client (Wasm64/WebGPU loader, input/touch, i18n, co-op relay, identity) |
| `server/` | Dedicated server scripts, WebSocket bridge (`web_bridge.py`), control plane API, and admin UI |
| `deploy/` | Dockerfiles, Compose stacks, nginx templates, release bundler, and Discord notifier |
| `supabase/` | SQL migrations and rollbacks for the optional control plane |
| `tests/` | C++, Python, and Node.js automated tests |
| `docs/` | Architecture notes, build guides, and release documentation |

---

## Credits & Acknowledgments

This project builds directly on the work of:

- **[BLACK-XBERecomp](https://github.com/TGP482/BLACK-XBERecomp)** and **[XboxXBE-Recomp](https://github.com/TGP482/XboxXBE-Recomp)** by **TGP482** (MIT License — see [sdk/LICENSE](sdk/LICENSE)).
- **[black-seamless-coop](src/game/seamless/README.md)** by **Murilo D'agustin** (MIT License — see [src/game/seamless/LICENSE](src/game/seamless/LICENSE)).

---

## License

This project is released under the **MIT License** — see [LICENSE](LICENSE) for details.

**BLACK** is a trademark and copyright of Criterion Games / Electronic Arts. This project is an independent, non-commercial fan project and is not affiliated with or endorsed by Criterion Games, Electronic Arts, or Microsoft.
