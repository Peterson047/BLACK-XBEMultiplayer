#include "multiplayer.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <mutex>

#include "common/aspect.h"
#include "gpu/state.h"
#include "gpu/texture.h"
#include "imgui.h"
#include "xdk/d3d8.h"

namespace game {
namespace {

struct CameraSnapshot {
    bool valid = false;
    std::array<float, 16> view{}, projection{};
    gpu::Viewport viewport{};
    uint32_t target_width = 0, target_height = 0;
    std::chrono::steady_clock::time_point captured{};
};

std::mutex camera_mutex;
CameraSnapshot camera;

std::array<float, 4> Transform(const std::array<float, 4>& point, const std::array<float, 16>& matrix) {
    std::array<float, 4> result{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) result[col] += point[row] * matrix[row * 4 + col];
    }
    return result;
}

} // namespace

// Called immediately after the title installs its camera matrices in sub_0002B830.
// The render thread subsequently changes these transforms for HUD and other passes.
void CaptureMultiplayerCamera() {
    CameraSnapshot next;
    {
        std::lock_guard lock(d3d::Lock());
        const auto& state = d3d::State();
        next.view = state.transforms[2];
        next.projection = state.transforms[3];
        // Ignore orthographic HUD cameras; retain the latest world perspective camera.
        if (std::abs(next.projection[11] - 1.0f) > 0.00001f ||
                std::abs(next.projection[15]) > 0.00001f) return;
        // The weapon in the hands is drawn with a perspective of its own,
        // narrow (measured: p0=3.73, thirty degrees across), after the world
        // (p0=1.19, about eighty). It is not the camera of the world.
        if (next.projection[0] > 2.5f) return;
        next.viewport = state.viewport;
        if (!state.rt.header) return;
        gpu::SurfaceSize(state.rt, next.target_width, next.target_height);
    }
    for (const auto value : next.view) if (!std::isfinite(value)) return;
    for (const auto value : next.projection) if (!std::isfinite(value)) return;
    if (!next.viewport.w || !next.viewport.h || !next.target_width || !next.target_height) return;
    next.valid = true;
    next.captured = std::chrono::steady_clock::now();
    std::lock_guard lock(camera_mutex);
    camera = next;
}

// A place of the world on the screen of the game.
//
// The camera of the game is the one that the title installs, and the render
// thread changes it for the HUD and the other passes, so the matrices are
// taken at the moment the title installs them and they are used only while
// they are fresh.
bool MultiplayerManager::WorldToScreen(const Vec3& world_pos, float& screen_x, float& screen_y,
                                       float& dist) const {
    CameraSnapshot snapshot;
    {
        std::lock_guard lock(camera_mutex);
        snapshot = camera;
    }
    if (!snapshot.valid || std::chrono::steady_clock::now() - snapshot.captured > std::chrono::seconds(1)) {
        return false;
    }
    // The view the title installed with the projection (D3D's row vectors:
    // a point times the matrix). It is the camera the world was drawn with,
    // bob and recoil included, so a place on the body stays on the body.
    // BLACK_COOP_TAG_EYE_VIEW=1 builds the view from the player's eye and
    // look instead (the old way: it lagged the drawn camera).
    static const bool eye_view = [] { const char* v = std::getenv("BLACK_COOP_TAG_EYE_VIEW"); return v && v[0] == '1'; }();
    std::array<float, 4> view{};
    if (!eye_view) {
        view = Transform({world_pos.x, world_pos.y, world_pos.z, 1.0f}, snapshot.view);
    } else {
    // The view out of the eye and the look of the local player (D3D's
    // left-handed convention: the look is +z, the world's up is +y).
    Vec3 eye, look;
    {
        std::lock_guard lock(view_mutex_);
        if (!have_view_) return false;
        eye = view_eye_;
        look = view_forward_;
    }
    const float length = std::sqrt(look.x * look.x + look.y * look.y + look.z * look.z);
    if (!(length > 0.5f)) return false;
    const float z[3] = {look.x / length, look.y / length, look.z / length};
    // x = up x z, y = z x x
    float x[3] = {z[2], 0.0f, -z[0]};
    const float xl = std::sqrt(x[0] * x[0] + x[2] * x[2]);
    if (xl < 1.0e-4f) return false;
    x[0] /= xl;
    x[2] /= xl;
    const float y[3] = {z[1] * x[2] - z[2] * x[1], z[2] * x[0] - z[0] * x[2], z[0] * x[1] - z[1] * x[0]};
    const float d[3] = {world_pos.x - eye.x, world_pos.y - eye.y, world_pos.z - eye.z};
    view = {d[0] * x[0] + d[1] * x[1] + d[2] * x[2], d[0] * y[0] + d[1] * y[1] + d[2] * y[2],
            d[0] * z[0] + d[1] * z[1] + d[2] * z[2], 1.0f};
    }
    const auto clip = Transform(view, snapshot.projection);
    if (!std::isfinite(clip[3]) || clip[3] <= 0.00001f) return false;
    const float ndc_x = clip[0] / clip[3];
    const float ndc_y = clip[1] / clip[3];
    const float ndc_z = clip[2] / clip[3];
    if (!std::isfinite(ndc_x) || !std::isfinite(ndc_y) || !std::isfinite(ndc_z) || ndc_z < 0.0f) return false;
    dist = std::sqrt(view[0] * view[0] + view[1] * view[1] + view[2] * view[2]);
    if (!std::isfinite(dist)) return false;

    const auto& viewport = snapshot.viewport;
    const float target_x = float(viewport.x) + (ndc_x + 1.0f) * 0.5f * float(viewport.w);
    const float target_y = float(viewport.y) + (1.0f - ndc_y) * 0.5f * float(viewport.h);
    const auto display = ImGui::GetIO().DisplaySize;
    if (display.x <= 0.0f || display.y <= 0.0f) return false;
    const float aspect = game::Aspect();
    const float frame_width = std::min(display.x, display.y * aspect);
    const float frame_height = frame_width / aspect;
    screen_x = (display.x - frame_width) * 0.5f + target_x / float(snapshot.target_width) * frame_width;
    screen_y = (display.y - frame_height) * 0.5f + target_y / float(snapshot.target_height) * frame_height;
    return screen_x >= -300.0f && screen_x <= display.x + 300.0f &&
           screen_y >= -300.0f && screen_y <= display.y + 300.0f;
}

} // namespace game
