// The application host on Linux and Windows: an SDL3 window, the Vulkan renderer and
// SDL3 audio, plus the multiplayer start-up (--host, --connect, --name). See common/host.h.
#include "common/version.h"
#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <limits.h>
#include <unistd.h>
#include <dlfcn.h>
#include <signal.h>
#include <ucontext.h>
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#ifdef _WIN32
#include <SDL3/SDL_main.h>  // WinMain for the WIN32 subsystem, calling main below
#endif
#include <imgui.h>
#include <backends/imgui_impl_sdl3.h>

#include "app/app.h"
#include "core/input.h"
#include "core/log.h"
#include "common/game_files.h"
#include "common/host.h"
#include "common/mouse_keyboard.h"
#include "common/menu.h"
#include "common/options.h"
#include "common/ui_fonts.h"
#include "gpu/backend.h"
#include "d3d/gpu_frame.h"
#include "image_symbols.h"
#include "kernel/kernel.h"
#include "net/network.h"
#include "mp_adapter.h"
#include "mp_match.h"
#include "multiplayer.h"
#include "game/mp/server/mp_server.h"
#include "common/dev_hooks.h"
#include "tdm_native_session.h"
#include "tdm_runtime.h"
#include "tdm_client_runtime.h"
#include "tdm_menu.h"

namespace app {

namespace {

SDL_Window* g_window = nullptr;
bool g_fullscreen = false;

void DumpThreads() {
    gpu::g_capture = true;
    for (auto& t : kernel::Threads()) {
        if (t->ctx) {
            LOGI("thread %X", t->id);
            kernel::LogGuestStack(*t->ctx, 32);
        }
    }
}

}  // namespace

void ApplyNow() {
    if (!g_window) return;
    const Settings& s = Get();
    Mode out = Output();

    if (s.display_mode == DisplayMode::Fullscreen) {
        SDL_SetWindowBordered(g_window, false);
        SDL_SetWindowFullscreen(g_window, true);
        g_fullscreen = true;
    } else if (s.display_mode == DisplayMode::Borderless) {
        SDL_SetWindowFullscreen(g_window, false);
        SDL_SetWindowBordered(g_window, false);
        SDL_SetWindowSize(g_window, int(out.width), int(out.height));
        SDL_SetWindowPosition(g_window, 0, 0);
        g_fullscreen = false;
    } else {
        SDL_SetWindowFullscreen(g_window, false);
        SDL_SetWindowBordered(g_window, true);
        SDL_SetWindowSize(g_window, int(out.width), int(out.height));
        SDL_SetWindowPosition(g_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
        g_fullscreen = false;
    }
}

std::filesystem::path ExeDir() {
#ifdef _WIN32
    wchar_t p[MAX_PATH] = {};
    const DWORD len = GetModuleFileNameW(nullptr, p, MAX_PATH);
    if (len > 0 && len < MAX_PATH) return std::filesystem::path(p).parent_path();
    return std::filesystem::current_path();
#else
    char p[PATH_MAX] = {};
    ssize_t len = readlink("/proc/self/exe", p, sizeof(p) - 1);
    if (len > 0) {
        p[len] = '\0';
        return std::filesystem::path(p).parent_path();
    }
    return std::filesystem::current_path();
#endif
}

int Instance() {
    // Check command line arguments for --instance
    return 0;
}

void* Window() { return g_window; }

std::recursive_mutex& UiLock() {
    static std::recursive_mutex m;
    return m;
}

void ApplyDisplay() { ApplyNow(); }
void OpenGameWindow(bool apply) {
    if (apply) ApplyNow();
    if (g_window) SDL_ShowWindow(g_window);
}

void Pace() {
    using clock = std::chrono::steady_clock;
    static clock::time_point next = clock::now();
    uint32_t cap = Get().fps_cap;
    auto now = clock::now();
    if (!cap) {
        next = now;
        return;
    }
    auto period = std::chrono::nanoseconds(1000000000ull / cap);
    next += period;
    if (next < now - period) next = now;
    while (clock::now() + std::chrono::milliseconds(2) < next) SDL_Delay(1);
    while (clock::now() < next) std::this_thread::yield();
}

}  // namespace app

// The summary a polite shutdown leaves behind, the same as a crash's.
static void LogShutdownSummary() {
    game::tdm::native_session::Summary();
    game::tdm::runtime::Summary();
    game::tdm::client_runtime::Summary();
    game::coop::Adapter::Get().LogSummary();
}

#ifdef _WIN32
static void ShutdownSignal(int) {
    LogShutdownSummary();
    logx::Flush();
    _exit(0);
}

static LONG WINAPI CrashFilter(EXCEPTION_POINTERS* info) {
    const auto* record = info ? info->ExceptionRecord : nullptr;
    const uintptr_t pc = record ? reinterpret_cast<uintptr_t>(record->ExceptionAddress) : 0;
    const uintptr_t image_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    LOGE("Caught exception %08lX at host address %p (image + 0x%llx)", record ? record->ExceptionCode : 0ul,
         reinterpret_cast<const void*>(pc), static_cast<unsigned long long>(pc - image_base));
    if (kernel::Thread* t = kernel::Current(); t && t->ctx) {
        LOGE("Guest thread %X crashed", t->id);
        LOGE("Guest last indirect call %08X", t->ctx->last_icall);
        kernel::LogGuestStack(*t->ctx, 256);
    }
    logx::Flush();
    return EXCEPTION_EXECUTE_HANDLER;
}
#else
static void CrashHandler(int sig, siginfo_t* info, void* context) {
    if (sig == SIGTERM || sig == SIGINT) {
        // The co-op's summary, so the log gate has something to read.
        LogShutdownSummary();
        logx::Flush();
        _exit(0);
    }
    LOGE("Caught signal %d at host address %p", sig, info ? info->si_addr : nullptr);
#if defined(__x86_64__) && defined(REG_RIP)
    const auto* uc = static_cast<const ucontext_t*>(context);
    const uintptr_t pc = static_cast<uintptr_t>(uc->uc_mcontext.gregs[REG_RIP]);
    Dl_info image{};
    if (dladdr(reinterpret_cast<const void*>(pc), &image) && image.dli_fbase) {
        const uintptr_t image_base = reinterpret_cast<uintptr_t>(image.dli_fbase);
        LOGE("Native RIP %p (image + 0x%lx, %s)", reinterpret_cast<const void*>(pc),
             static_cast<unsigned long>(pc - image_base), image.dli_fname ? image.dli_fname : "unknown image");
    } else {
        LOGE("Native RIP %p", reinterpret_cast<const void*>(pc));
    }
#endif
    if (kernel::Thread* t = kernel::Current(); t && t->ctx) {
        LOGE("Guest thread %X crashed", t->id);
        LOGE("Guest last indirect call %08X", t->ctx->last_icall);
        kernel::LogGuestStack(*t->ctx, 256);
    }
    logx::Flush();
    _exit(1);
}
#endif

int main(int argc, char** argv) {
#ifdef _WIN32
    SetUnhandledExceptionFilter(CrashFilter);
    std::signal(SIGINT, ShutdownSignal);
    std::signal(SIGTERM, ShutdownSignal);
#else
    struct sigaction crash_action{};
    crash_action.sa_sigaction = CrashHandler;
    sigemptyset(&crash_action.sa_mask);
    crash_action.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &crash_action, nullptr);
    sigaction(SIGABRT, &crash_action, nullptr);
    sigaction(SIGFPE, &crash_action, nullptr);
    // A polite shutdown has to leave the same trace behind as a crash: the
    // co-op prints its summary, so a test can read the round.
    sigaction(SIGTERM, &crash_action, nullptr);
    sigaction(SIGINT, &crash_action, nullptr);
#endif

    static std::atomic<bool> tdm_client_activation{false};
    std::string tdm_server_config,tdm_client_config;
    bool tdm_session_requested=false,tdm_client_requested=false;
    bool relaunched = false;
    bool is_host = false;
    bool dedicated_host = false; // --dedicated: slot 0 (the host) is never an active player
    // --server-config: server.toml (default: beside the executable); --console: the FIFO of its console
    std::string server_config, server_console;
    std::string connect_password; // --password: what --connect offers a server that asks for one
    bool tdm_probe = false, tdm_proxies = false, connect_requested = false, probe_legacy_option = false;
    // Scan exclusive flags before value parsing: a missing --connect/--name
    // value must not swallow the probe flag and enter the legacy host path.
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--tdm-session-server") == 0) {tdm_probe = true;tdm_session_requested=true;}
        if (std::strcmp(argv[i], "--tdm-session-client") == 0) {tdm_probe = true;tdm_client_requested=true;}
        if (std::strcmp(argv[i], "--tdm-server-probe") == 0) tdm_probe = true;
        if (std::strcmp(argv[i], "--tdm-proxy-probe") == 0) { tdm_probe = true; tdm_proxies = true; }
        if (std::strcmp(argv[i], "--host") == 0 || std::strcmp(argv[i], "--connect") == 0)
            probe_legacy_option = true;
    }
    uint16_t host_port = net::kDefaultPort;
    std::string connect_ip = "";
    uint16_t connect_port = net::kDefaultPort;
    std::string player_name = "";

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--relaunched") == 0) {
            relaunched = true;
        } else if (std::strcmp(argv[i], "--tdm-session-server") == 0) {
            if (i+1>=argc || argv[i+1][0]=='-') {std::fprintf(stderr,"--tdm-session-server requires config path\n");return 2;}
            tdm_server_config=argv[++i];tdm_probe=true;
        } else if (std::strcmp(argv[i], "--tdm-session-client") == 0) {
            if (i+1>=argc || argv[i+1][0]=='-') {std::fprintf(stderr,"--tdm-session-client requires config path\n");return 2;}
            tdm_client_config=argv[++i];tdm_probe=true;
        } else if (std::strcmp(argv[i], "--tdm-server-probe") == 0 || std::strcmp(argv[i], "--tdm-proxy-probe") == 0) {
            tdm_probe = true;
        } else if (std::strcmp(argv[i], "--host") == 0) {
            is_host = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                host_port = static_cast<uint16_t>(std::atoi(argv[++i]));
            }
        } else if (std::strcmp(argv[i], "--dedicated") == 0) {
            dedicated_host = true;
        } else if (std::strcmp(argv[i], "--password") == 0) {
            if (i + 1 >= argc) {std::fprintf(stderr,"--password requires a value\n");return 2;}
            connect_password = argv[++i];
        } else if (std::strcmp(argv[i], "--server-config") == 0 || std::strcmp(argv[i], "--console") == 0) {
            const bool config = argv[i][2] == 's';
            if (i + 1 >= argc) {std::fprintf(stderr,"%s requires a path\n",argv[i]);return 2;}
            (config ? server_config : server_console) = argv[++i];
        } else if (std::strcmp(argv[i], "--connect") == 0) {
            connect_requested = true;
            if (i + 1 < argc) {
                std::string arg = argv[++i];
                size_t colon = arg.find(':');
                if (colon != std::string::npos) {
                    connect_ip = arg.substr(0, colon);
                    connect_port = static_cast<uint16_t>(std::atoi(arg.substr(colon + 1).c_str()));
                } else {
                    connect_ip = arg;
                }
            }
        } else if (std::strcmp(argv[i], "--coop") == 0 || std::strcmp(argv[i], "--multiplayer") == 0) {
            // Accepted, and a no-op: multiplayer is supported.
        } else if (std::strcmp(argv[i], "--tdm") == 0) {
            host::SetEnv("BLACK_TDM_MODE", "1");
        } else if (std::strcmp(argv[i], "--pvp") == 0) {
            host::SetEnv("BLACK_PVP_ARENA", "1");
        } else if (std::strcmp(argv[i], "--name") == 0 || std::strcmp(argv[i], "--player-name") == 0) {
            if (i + 1 < argc) {
                player_name = argv[++i];
            }
        }
    }

    if (dedicated_host && !is_host) {std::fprintf(stderr,"--dedicated requires --host\n");return 2;}
    if ((tdm_client_requested && tdm_client_config.empty()) || (tdm_client_requested && tdm_session_requested) || (tdm_client_requested && tdm_proxies)) {std::fprintf(stderr,"TDM client requires config and an exclusive role\n");return 2;}
    if (tdm_session_requested && tdm_server_config.empty()) {std::fprintf(stderr,"--tdm-session-server requires an explicit config path\n");return 2;}
    if (tdm_probe && (is_host || connect_requested || probe_legacy_option)) {
        std::fprintf(stderr, "--tdm-server-probe cannot be combined with --host or --connect\n");
        return 2;
    }
    std::string log = app::kGame.log;
    logx::Init((app::ExeDir() / "logs").string(), log, relaunched);
    app::Load();
    // The dedicated server draws nothing (d3d/null_backend.cpp): its frames
    // are the game's update and the network, held to a fixed tick by the
    // frame rate cap. BLACK_SERVER_RENDER=1 keeps the real renderer.
    // BLACK_NULL_RENDER=1 (dev): a client that draws nothing either, for headless multiplayer tests
    const bool null_renderer = (dedicated_host && !(std::getenv("BLACK_SERVER_RENDER") &&
                                                     std::getenv("BLACK_SERVER_RENDER")[0] == '1')) ||
                               (dev::Env("BLACK_NULL_RENDER") && dev::Env("BLACK_NULL_RENDER")[0] == '1');
    if (null_renderer) {
        gpu::g_null_renderer.store(true);
        uint32_t tick = 60;
        if (const char* value = std::getenv("BLACK_SERVER_TICK"); value && *value)
            tick = uint32_t(std::clamp(std::atoi(value), 20, 128));
        auto& settings = app::Get();
        settings.fps_cap = tick;
        settings.vsync = false;
        settings.display_mode = app::DisplayMode::Windowed;
        settings.width = 320;
        settings.height = 240;
        game::Opt().pause_on_focus_loss = false; // nobody focuses a server
        // no X server needed: SDL's offscreen video driver gives the window
        if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY")) SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
        LOGI("server: null renderer, tick %u Hz", tick);
    }
    if (app::kGame.init) app::kGame.init();
    if (relaunched && !logx::kVerbose) LOGR("Relaunched: %s", IMAGE_XBE);
    else app::LogSystem();
    LOGI("BLACK Multiplayer %s", game::kModVersion);

    // the name first: the menu's name field starts from it
    if (!player_name.empty()) {
        net::NetworkManager::Get().SetLocalPlayerName(player_name);
    }
    game::MultiplayerManager::Get().Init();
#if defined(BLACK_TDM_TLS)
    if(!is_host && !connect_requested && (!tdm_probe || tdm_client_requested)) {
        game::tdm::menu::Options options;
        options.favorites_path=(app::ExeDir()/"tdm-favorites.txt").string();
        options.on_connect=[](const net::tdm::discovery::Endpoint& endpoint,const std::string& path,std::string& error) {
            if(!game::tdm::client_runtime::RequestConnect(path,endpoint.address,endpoint.port,error))return false;
            tdm_client_activation.store(true);return true;
        };
        options.on_connect_direct=[](const net::tdm::discovery::Endpoint& endpoint,const std::string& name,const std::string& password) {
            return game::MultiplayerManager::Get().ConnectDirect(endpoint.address,endpoint.port,name,password);
        };
        options.player_name=game::MultiplayerManager::Get().PlayerName();
        options.last_server=game::Opt().last_server;
        options.discovery_port=uint16_t(game::Opt().discovery_port);
        options.on_status=[] {
            const std::string direct=game::MultiplayerManager::Get().DirectJoinStatus();
            if(!direct.empty())return game::tdm::menu::Status{false,direct};
            const auto value=game::tdm::client_runtime::Status();
            game::tdm::menu::Status result;result.connecting=value.connecting;
            result.message=value.admitted?("Connected - "+std::to_string(value.participants)+"/8 players"):
                value.connecting?"Connecting...":value.error.empty()?"Select a server to join.":("Could not connect: "+value.error);
            return result;
        };
        game::tdm::menu::Init(std::move(options));
        if(!tdm_probe)app::OpenMultiplayerMenu();
    }
#endif
    if (tdm_probe) {
        if (!tdm_server_config.empty()) {
            std::string error;
            if (tdm_proxies || !game::tdm::runtime::ConfigureServer(tdm_server_config,error)) {
                std::fprintf(stderr,"TDM server: %s\n",error.c_str());return 2;
            }
        }
        if (!tdm_client_config.empty()) {
            std::string error;
            if (!game::tdm::client_runtime::Configure(tdm_client_config,error)) {
                std::fprintf(stderr,"TDM client: %s\n",error.c_str());return 2;
            }
        }
        if (!game::tdm::native_session::Start(tdm_proxies)) return 1;
        game::MultiplayerManager::Get().RequestDirectMapLaunch();
    } else if (is_host) {
        // A multiplayer session: the host owns the world and the guest reacts to it.
        // --dedicated: the host's own slot never becomes an active player (net/network.h).
        if (dedicated_host) {
            const std::string path = server_config.empty() ? (app::ExeDir() / "server.toml").string() : server_config;
            std::string error;
            if (!game::mp::server::LoadConfig(path, error)) {
                LOGE("Server settings: %s", error.c_str());
                std::fprintf(stderr, "server settings: %s\n", error.c_str());
                return 2;
            }
        }
        game::coop::Adapter::Get().Enable();
        net::NetworkManager::Get().StartHost(host_port, dedicated_host);
        if (dedicated_host) game::mp::server::Start(server_console);
        game::MultiplayerManager::Get().RequestDirectMapLaunch();
    } else if (!connect_ip.empty()) {
        game::coop::Adapter::Get().Enable();
        net::NetworkManager::Get().ConnectTo(connect_ip, connect_port, connect_password);
    }

    app::GameFiles game;
    if (!app::FindGame(game)) {
        LOGE("Game files not found");
        return 1;
    }
    app::EnsureMultiplayerAssets(game.dir);

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD)) {
        LOGE("SDL_Init failed: %s", SDL_GetError());
        return 1;
    }

    // The local two-player / four-player launcher keeps windows tiled and visible.
    // These are session overrides, so the user's saved single-player settings survive.
    const char* coop_slot_value = std::getenv("BLACK_COOP_WINDOW_SLOT");
    const int coop_slot = coop_slot_value ? std::atoi(coop_slot_value) : 0;
    const char* four_way_env = std::getenv("BLACK_COOP_4WAY");
    const bool is_4way = (four_way_env && (four_way_env[0] == '1' || four_way_env[0] == 'y')) || (coop_slot > 2);
    SDL_Rect coop_bounds{};
    if (coop_slot && SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &coop_bounds)) {
        auto& settings = app::Get();
        settings.display_mode = app::DisplayMode::Windowed;
        if (is_4way) {
            settings.width = std::max(480, coop_bounds.w / 2 - 20);
            settings.height = std::max(270, (coop_bounds.h - 80) / 2 - 30);
        } else {
            settings.width = std::max(640, coop_bounds.w / 2 - 20);
            settings.height = std::min(int(settings.width * 9 / 16), coop_bounds.h - 100);
        }
        settings.vsync = false;
        settings.fps_cap = 60;
        game::Opt().pause_on_focus_loss = false;
    }

    app::Mode out = app::Output();
    uint32_t w = out.width ? out.width : 1280;
    uint32_t h = out.height ? out.height : 720;

    SDL_Window* window = SDL_CreateWindow(
        "Black - XBE Recomp",
        int(w), int(h),
        null_renderer ? SDL_WINDOW_HIDDEN : (SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE)
    );
    if (!window) {
        LOGE("SDL_CreateWindow failed: %s", SDL_GetError());
        return 1;
    }
    app::g_window = window;
    if (!null_renderer) app::OpenGameWindow(true); // the server's window stays hidden
    if (coop_slot && coop_bounds.w) {
        if (is_4way) {
            const int col = (coop_slot - 1) % 2;
            const int row = (coop_slot - 1) / 2;
            const int x = coop_bounds.x + col * (coop_bounds.w / 2) + 10;
            const int y = coop_bounds.y + 35 + row * ((coop_bounds.h - 70) / 2 + 10);
            SDL_SetWindowPosition(window, x, y);

            char title[128];
            const char* team_tag = (coop_slot % 2 == 1) ? "Black Ops" : "Seventh Wave";
            std::snprintf(title, sizeof(title), "BLACK TDM [%d/4] — %s (%s)",
                          coop_slot, is_host ? "Host" : "Guest", team_tag);
            SDL_SetWindowTitle(window, title);
        } else {
            SDL_SetWindowPosition(window, coop_bounds.x + (coop_slot - 1) * (coop_bounds.w / 2) + 10,
                                  coop_bounds.y + 50);
            SDL_SetWindowTitle(window, is_host ? "BLACK Multiplayer — Host" : "BLACK Multiplayer — Guest");
        }
    }
    if (tdm_session_requested) {
        SDL_SetWindowTitle(window, "BLACK - TDM Dedicated Server");
    } else if (tdm_client_requested) {
        SDL_SetWindowTitle(window, "BLACK - TDM Client");
    } else if (tdm_probe) {
        SDL_SetWindowTitle(window, "BLACK - TDM bootstrap probe");
    }
    if (!null_renderer) SDL_RaiseWindow(window);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    app::fonts::Init(io);
    if (null_renderer) ImGui_ImplSDL3_InitForOther(window);
    else ImGui_ImplSDL3_InitForVulkan(window);

    input::Init();
    if (app::kGame.window) app::kGame.window(window);

    // Instances of a multiplayer session on one machine shared <ExeDir>/hdd
    // (E:/UDATA: the profile and autosaves) and wrote over each other's saves.
    // Each instance gets its own drive, made from the shared one the first time.
    std::string hdd = tdm_probe ? "hdd_tdm_probe" : "hdd";
    if (is_host || !connect_ip.empty()) {
        const char* custom_hdd = std::getenv("BLACK_HDD_NAME");
        if (custom_hdd && custom_hdd[0]) {
            hdd = custom_hdd;
        } else if (coop_slot > 1) {
            hdd = "hdd_guest_" + std::to_string(coop_slot);
        } else {
            hdd = is_host ? "hdd_host" : "hdd_guest";
        }
        std::error_code error;
        const auto own = app::ExeDir() / hdd;
        if (!std::filesystem::exists(own, error) && std::filesystem::exists(app::ExeDir() / "hdd", error))
            std::filesystem::copy(app::ExeDir() / "hdd", own, std::filesystem::copy_options::recursive, error);
        if (error) LOGI("coop: hdd copy failed dir=%s error=%s", hdd.c_str(), error.message().c_str());
    }
    if (!kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), (app::ExeDir() / hdd).string())) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Error", "The game failed to start, see log in logs folder.", window);
        return 1;
    }

    bool running = true;
    while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            {
                std::lock_guard lock(app::UiLock());
                if (ImGui::GetCurrentContext()) {
                    ImGui_ImplSDL3_ProcessEvent(&event);
                }
            }
            if (event.type == SDL_EVENT_QUIT) {
                LOGI("main: SDL_EVENT_QUIT received, exiting main loop");
                running = false;
            } else if (event.type == SDL_EVENT_KEY_DOWN) {
                if (event.key.key == SDLK_F3) {
                    app::DumpThreads();
                } else if (event.key.key == SDLK_F4 && !event.key.repeat && game::mp::match::SpawnRecorderActive()) {
                    game::mp::match::RequestRecordBoundaryPoint();
                } else if (event.key.key == SDLK_F5 && !event.key.repeat && game::mp::match::SpawnRecorderActive()) {
                    game::mp::match::RequestRecordSpawnPoint();
                } else if (event.key.key == SDLK_F6 && game::mp::match::SpawnRecorderActive()) {
                    game::mp::match::WarpToStreet();
                } else if (event.key.key == SDLK_F7 && game::mp::match::SpawnRecorderActive()) {
                    game::mp::match::ToggleSpawnRecorderTeam();
                } else if (event.key.key == SDLK_F9 && game::mp::match::SpawnRecorderActive()) {
                    game::mp::match::ResetSpawnRecorder();
                } else if (event.key.key == SDLK_F10) {
                    app::ToggleMenu();
                } else if (event.key.key == SDLK_ESCAPE && app::MenuOpen() && !app::Capturing()) {
                    if (game::MultiplayerManager::Get().IsChatOpen()) {
                        game::MultiplayerManager::Get().CloseChat();
                    } else if (game::tdm::client_runtime::UICapturing()) {
                        game::tdm::client_runtime::DismissUI();
                    } else {
                        app::ToggleMenu();
                    }
                }
            }
            input::OnSdlEvent(&event);
        }
        if(tdm_client_activation.exchange(false)) {
            if(!game::tdm::native_session::Enabled())game::tdm::native_session::Start(false);
            game::MultiplayerManager::Get().RequestDirectMapLaunch();
            if(app::MenuOpen())app::ToggleMenu();
        }
        game::tdm::native_session::Pump();
        game::tdm::runtime::Pump();
        game::tdm::client_runtime::Pump();
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }

    // The co-op prints its summary when the game is over, so a test can
    // read the round without reading the whole log.
    game::tdm::native_session::Summary();
    game::tdm::runtime::Summary();
    game::tdm::client_runtime::Summary();
    game::coop::Adapter::Get().LogSummary();
    // Tell the host (or the guests) we are gone, so the others drop this
    // player's body now instead of after the timeout.
    if (net::NetworkManager::Get().IsConnected()) net::NetworkManager::Get().Disconnect();
    logx::Flush();
    kernel::Shutdown(0);
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
