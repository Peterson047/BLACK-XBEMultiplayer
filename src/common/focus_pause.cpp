#ifdef XBE_WIN32_HOST
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include "game/seamless/coop.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <SDL3/SDL.h>
#endif

#include <chrono>

#include "game/seamless/coop.h"
#include <thread>

#include "app/app.h"
#include "audio/output.h"
#include "common/options.h"
#include "core/log.h"
#include "net/network.h"

namespace game {

namespace {

constexpr uint32_t kPollMs = 20;

// a hidden window, behind the splash or for a handover, never pauses: it opens from the game thread
bool Unfocused() {
#ifdef XBE_WIN32_HOST
    HWND hwnd = static_cast<HWND>(app::Window());
    if (!hwnd || !IsWindowVisible(hwnd)) return false;
    return GetForegroundWindow() != hwnd || IsIconic(hwnd);
#else
    SDL_Window* window = static_cast<SDL_Window*>(app::Window());
    if (!window) return false;
    SDL_WindowFlags flags = SDL_GetWindowFlags(window);
    if (flags & SDL_WINDOW_HIDDEN) return false;
    return !(flags & SDL_WINDOW_INPUT_FOCUS) || (flags & SDL_WINDOW_MINIMIZED);
#endif
}

// A network session never pauses: the frame loop also pumps the transport,
// and a paused peer stops answering until the other side drops it as timed
// out (a second window on the same PC took the focus from the first).
bool PauseAllowed() {
    // a co-op session goes on in the background: the partners play in this world
    return Opt().pause_on_focus_loss && net::NetworkManager::Get().GetMode() == net::NetMode::Offline &&
           !::coop::Networked();
}

}  // namespace

void WaitWhileUnfocused() {
    if (!PauseAllowed() || !Unfocused()) return;
    LOGI("focus lost: paused");
    g_focus_paused = true;
    audio::SetPaused(true);
    while (PauseAllowed() && Unfocused())
        std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
    audio::SetPaused(false);
    g_focus_pauses++;
    g_focus_paused = false;
    LOGI("focus back: resumed");
}

}  // namespace game
