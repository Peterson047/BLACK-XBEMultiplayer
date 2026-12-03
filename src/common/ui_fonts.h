#pragma once

#include <imgui.h>

namespace app::fonts {

// Initialize crisp supersampled TTF fonts (Roboto-Medium) on the ImGui atlas
// with full Latin-1 (Portuguese diacritics + middle dot) and punctuation ranges.
// Safe to call once right after ImGui::CreateContext() and before atlas upload.
void Init(ImGuiIO& io);

ImFont* Body();
ImFont* Heading();
ImFont* Large();

}  // namespace app::fonts
