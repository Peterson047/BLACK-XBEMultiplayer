#pragma once

#include <imgui.h>
#include <utility>

namespace app::theme {

// BLACK Multiplayer 0.6 visual identity tokens (aligned with docs/v0.6/prototypes/menu-f10.html).
// Translucent tactical dark-olive overlay so the live game remains clearly visible behind F10.
constexpr ImVec4 kBgVeil{0.043f, 0.051f, 0.039f, 0.40f};       // subtle dim over live game
constexpr ImVec4 kPanel{0.082f, 0.098f, 0.075f, 0.91f};        // #151913 @ 91%
constexpr ImVec4 kSidebar{0.063f, 0.075f, 0.059f, 0.72f};      // subtle nav column tint
constexpr ImVec4 kRaised{0.133f, 0.161f, 0.118f, 0.96f};       // #22291e
constexpr ImVec4 kRaisedHover{0.180f, 0.216f, 0.161f, 1.00f};  // #2e3729
constexpr ImVec4 kField{0.055f, 0.067f, 0.051f, 0.96f};        // #0e110d
constexpr ImVec4 kText{0.945f, 0.937f, 0.894f, 1.00f};         // #f1efe4
constexpr ImVec4 kMuted{0.675f, 0.698f, 0.631f, 1.00f};        // #acb2a1
constexpr ImVec4 kGold{0.831f, 0.694f, 0.451f, 1.00f};         // #d4b173
constexpr ImVec4 kGoldHover{0.894f, 0.769f, 0.541f, 1.00f};    // #e4c48a
constexpr ImVec4 kGoldActive{0.745f, 0.608f, 0.369f, 1.00f};   // #be9b5e
constexpr ImVec4 kInk{0.086f, 0.090f, 0.055f, 1.00f};          // #16170e
constexpr ImVec4 kLine{0.235f, 0.282f, 0.196f, 0.90f};         // #3c4832
constexpr ImVec4 kAlly{0.580f, 0.816f, 0.875f, 1.00f};         // #94d0df (Black Ops / Co-op)
constexpr ImVec4 kDanger{0.910f, 0.569f, 0.467f, 1.00f};       // #e89177 (Seventh Wave / Danger)
constexpr ImVec4 kOnline{0.447f, 0.820f, 0.553f, 1.00f};       // #72d18d (Server online)

constexpr ImU32 kPanelU32 = IM_COL32(21, 25, 19, 232);
constexpr ImU32 kRaisedU32 = IM_COL32(34, 41, 30, 238);
constexpr ImU32 kGoldU32 = IM_COL32(212, 177, 115, 255);
constexpr ImU32 kLineU32 = IM_COL32(60, 72, 50, 230);
constexpr ImU32 kAllyU32 = IM_COL32(148, 208, 223, 255);
constexpr ImU32 kDangerU32 = IM_COL32(232, 145, 119, 255);
constexpr ImU32 kOnlineU32 = IM_COL32(114, 209, 141, 255);

inline bool PrimaryButton(const char* label, ImVec2 size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, kGold);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, kGoldHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, kGoldActive);
    ImGui::PushStyleColor(ImGuiCol_Text, kInk);
    ImGui::PushStyleColor(ImGuiCol_Border, kGold);
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    return clicked;
}

inline bool DangerButton(const char* label, ImVec2 size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.28f, 0.14f, 0.12f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.42f, 0.19f, 0.16f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.35f, 0.16f, 0.13f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, kText);
    ImGui::PushStyleColor(ImGuiCol_Border, kDanger);
    const bool clicked = ImGui::Button(label, size);
    ImGui::PopStyleColor(5);
    return clicked;
}

inline void SectionTitle(const char* label) {
    ImGui::Spacing();
    ImGui::TextColored(kGold, "%s", label);
    ImGui::Separator();
    ImGui::Spacing();
}

inline void DrawAccentCardFrame(ImDrawList* draw, ImVec2 min, ImVec2 max, ImU32 accent = kGoldU32) {
    draw->AddRectFilled(min, max, kRaisedU32, 4.0f);
    draw->AddRect(min, max, kLineU32, 4.0f, 0, 1.0f);
    draw->AddRectFilled(min, ImVec2(min.x + 3.0f, max.y), accent, 0.0f);
}

inline void DrawStatusDot(ImDrawList* draw, ImVec2 center, float radius, ImU32 color) {
    draw->AddCircleFilled(center, radius + 2.5f, (color & 0x00FFFFFFu) | 0x38000000u, 16);
    draw->AddCircleFilled(center, radius, color, 16);
}

inline void DrawOverlayShadow(ImDrawList* draw, ImVec2 min, ImVec2 max) {
    draw->AddRectFilled(ImVec2(min.x - 12.0f, min.y - 8.0f), ImVec2(max.x + 12.0f, max.y + 18.0f),
                        IM_COL32(0, 0, 0, 72), 8.0f);
    draw->AddRectFilled(ImVec2(min.x - 4.0f, min.y - 2.0f), ImVec2(max.x + 4.0f, max.y + 6.0f),
                        IM_COL32(0, 0, 0, 96), 6.0f);
}

}  // namespace app::theme
