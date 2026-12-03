// The renderer of the dedicated server: nothing is drawn, nothing is read back.
//
// The game is a recompiled console title, so its whole simulation (physics,
// animation, the hit rig, the match) runs inside its own frame loop; the
// server cannot drop the frames, only make them cost nothing. With this
// backend a frame is the game's update plus the UI callback - the network,
// the server console and the match ticks - and app::PaceFrame after the
// present holds it to the frame rate cap: a fixed tick, whatever the machine
// renders at. On a 2 vCPU VPS the software Vulkan (lavapipe) behind Xvfb held
// the server at 7-13 frames a second and decided the rate of every shot,
// death and respawn.
//
// What the title reads back from the GPU (render target locks, visibility
// reports) stays as the CPU left it: a server has no picture to look at, and
// the Vulkan backend leaves visibility reports pending the same way.

#include "d3d/gpu_frame.h"
#include "gpu/backend.h"

#include "app/app.h"
#include "core/log.h"

#include <imgui.h>
#include <backends/imgui_impl_sdl3.h>

#include <algorithm>
#include <chrono>
#include <mutex>

namespace gpu {
namespace {

class NullBackend final : public Backend {
public:
    bool Init(uint32_t width, uint32_t height) override {
        // ImGui still builds the frame (the UI callback draws the HUD of a
        // process nobody watches), so the font atlas has to exist.
        if (ImGui::GetCurrentContext()) ImGui::GetIO().Fonts->Build();
        LOGI("gpu: null renderer (%ux%u guest): the dedicated server draws nothing", width, height);
        return true;
    }
    void Clear(const State&, uint32_t, const uint8_t*, uint32_t, uint32_t, float, uint32_t) override {}
    void Draw(const State&, uint32_t, uint32_t, uint32_t, const uint8_t*) override {}
    void Copy(const Surface&, const Surface&, uint32_t, uint32_t, uint32_t) override {}
    void Sync(uint32_t, uint32_t) override {}
    void SyncLate(uint32_t) override {}
    void Flush() override {}
    void SetGamma(const uint8_t*) override {}

    void Present(const Surface&) override {
        // the frames of the last second, as the Vulkan backend reports them to the UI
        const auto now = std::chrono::steady_clock::now();
        // the UI turns this into its dt: the real time of this frame (clamped to
        // 0.1 s), not a second's average that a long level load made huge
        const double frame_s = std::clamp(std::chrono::duration<double>(now - last_).count(), 0.001, 0.1);
        last_ = now;
        ++frames_;
        const double elapsed = std::chrono::duration<double>(now - since_).count();
        if (elapsed >= 1.0) {
            fps_ = double(frames_) / elapsed;
            frames_ = 0;
            since_ = now;
        }
        if (!ImGui::GetCurrentContext()) return;
        std::lock_guard lock(app::UiLock());
        if (!ImGui::GetIO().Fonts->IsBuilt()) ImGui::GetIO().Fonts->Build(); // a font added after Init
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();
        if (app::kGame.ui) app::kGame.ui(1.0 / frame_s);
        ImGui::EndFrame(); // built and dropped: there is no swapchain to draw it on
    }

private:
    double fps_ = 0;
    uint64_t frames_ = 0;
    std::chrono::steady_clock::time_point since_ = std::chrono::steady_clock::now(), last_ = since_;
};

}  // namespace

std::unique_ptr<Backend> CreateNullBackend() { return std::make_unique<NullBackend>(); }

}  // namespace gpu
