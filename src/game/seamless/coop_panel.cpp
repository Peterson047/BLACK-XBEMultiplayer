// The F10 panel's CO-OP page (upstream it lived in the port's menu.cpp).
// Native: LAN rooms, direct IP and relay rooms by code. Browser: relay rooms by code only.
#include "game/seamless/coop_panel.h"

#include <algorithm>
#include <cstdio>
#include <string>

#include <imgui.h>

#include "app/app.h"
#include "common/mouse_keyboard.h"
#include "common/options.h"
#include "common/translations.h"
#include "common/ui_fonts.h"
#include "common/ui_theme.h"
#include "game/seamless/coop.h"
#include "game/seamless/coop_life.h"
#include "common/aspect.h"
#include "kernel/kernel.h"
#include "xdk/hle.h"

#include <cmath>

namespace coop::panel {

namespace {

void Section(const char* title) {
    app::theme::SectionTitle(app::Ui(title).c_str());
}

}  // namespace

void Draw() {
    Session session = GetSession();
    static char address[128]{};
    static int port = 0;
    if (!port) {
        std::snprintf(address, sizeof address, "%s", app::Get().join_ip.c_str());
        port = int(session.port);
    }
    ImGui::PushFont(app::fonts::Heading());
    ImGui::TextColored(app::theme::kText, "%s", app::Ui("CAMPAIGN CO-OP", false).c_str());
    ImGui::PopFont();
    if (!session.error.empty()) {
        ImGui::TextColored(app::theme::kDanger, "%s", session.error.c_str());
    }
    ImGui::Dummy(ImVec2(0, 4.0f));

    static char nickname[kNicknameBytes]{};
    static bool nickname_initialized = false;
    static double copied_until = 0.0;
    if (!nickname_initialized) {
        std::snprintf(nickname, sizeof nickname, "%s", session.nickname.c_str());
        nickname_initialized = true;
    }

    static char room_code[24]{};
    if (session.pending) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->ChannelsSplit(2);
        draw->ChannelsSetCurrent(1);
        const ImVec2 card_min = ImGui::GetCursorScreenPos();
        const float card_w = ImGui::GetContentRegionAvail().x;
        ImGui::BeginGroup();
        ImGui::Indent(16.0f);
        ImGui::Dummy(ImVec2(0, 8.0f));
        const ImVec2 dot = ImGui::GetCursorScreenPos();
        app::theme::DrawStatusDot(draw, ImVec2(dot.x + 5.0f, dot.y + ImGui::GetFontSize() * 0.55f), 4.5f, app::theme::kGoldU32);
        ImGui::Dummy(ImVec2(14.0f, 0.0f));
        ImGui::SameLine();
        ImGui::TextColored(app::theme::kGold, "%s",
                           app::Ui(session.role == Role::Host ? "OPENING ROOM..." : "CONNECTING TO ROOM...", false).c_str());
        ImGui::Dummy(ImVec2(0, 8.0f));
        ImGui::Unindent(16.0f);
        ImGui::EndGroup();
        const ImVec2 card_max(card_min.x + card_w, ImGui::GetItemRectMax().y + 2.0f);
        draw->ChannelsSetCurrent(0);
        app::theme::DrawAccentCardFrame(draw, card_min, card_max, app::theme::kGoldU32);
        draw->ChannelsMerge();
    } else if (session.running) {
        const bool is_host = (session.role == Role::Host);
        const bool waiting_for_room_code = is_host && session.online && session.room_code.empty();
        const bool has_partner = (session.players >= 2);
        const bool host_ready = session.host_heard;
        const bool syncing = session.syncing_mission;
        const bool in_mission = session.in_mission;

        ImU32 accent = app::theme::kAllyU32;
        const char* headline = "PARTNERS CONNECTED";
        const char* guidance = "Close the menu (F10) to play together. Press F8 to regroup with a partner.";
        if (is_host) {
            if (waiting_for_room_code) {
                accent = app::theme::kGoldU32;
                headline = "OPENING ROOM...";
                guidance = "Generating your room code. You can start the mission as soon as the code appears.";
            } else if (!has_partner) {
                accent = app::theme::kGoldU32;
                headline = "WAITING FOR FRIENDS TO JOIN";
                guidance = "You can already start or continue a campaign mission — they will join you.";
            } else {
                accent = app::theme::kOnlineU32;
                headline = "PARTNERS CONNECTED";
            }
        } else {
            if (!host_ready) {
                accent = app::theme::kGoldU32;
                headline = "CONNECTING TO HOST...";
                guidance = "Waiting for the host's room to respond.";
            } else if (syncing) {
                accent = app::theme::kAllyU32;
                headline = "SYNCING HOST MISSION...";
                guidance = "Loading the host's mission and difficulty automatically.";
            } else if (in_mission) {
                accent = app::theme::kOnlineU32;
                headline = "CONNECTED TO HOST MISSION";
            } else {
                accent = app::theme::kAllyU32;
                headline = "CONNECTED · WAITING FOR HOST TO START A MISSION";
                guidance = "You are in the room! As soon as the host starts a mission, you will load in automatically.";
            }
        }

        // Status + guidance card
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->ChannelsSplit(2);
        draw->ChannelsSetCurrent(1);
        const ImVec2 card_min = ImGui::GetCursorScreenPos();
        const float card_w = ImGui::GetContentRegionAvail().x;
        ImGui::BeginGroup();
        ImGui::Indent(16.0f);
        ImGui::Dummy(ImVec2(0, 8.0f));

        const ImVec2 dot = ImGui::GetCursorScreenPos();
        app::theme::DrawStatusDot(draw, ImVec2(dot.x + 5.0f, dot.y + ImGui::GetFontSize() * 0.55f), 4.5f, accent);
        ImGui::Dummy(ImVec2(14.0f, 0.0f));
        ImGui::SameLine();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(accent), "%s", app::Ui(headline).c_str());

        if (session.online && !session.room_code.empty()) {
            ImGui::Dummy(ImVec2(0, 4.0f));
            ImGui::PushFont(app::fonts::Large());
            ImGui::TextColored(app::theme::kGold, "%s", session.room_code.c_str());
            ImGui::PopFont();
            ImGui::SameLine();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + ImGui::GetFontSize() * 0.35f);
            const bool recently_copied = ImGui::GetTime() < copied_until;
            if (app::theme::PrimaryButton(app::Ui(recently_copied ? "COPIED!" : "COPY CODE", false).c_str())) {
                ImGui::SetClipboardText(session.room_code.c_str());
                copied_until = ImGui::GetTime() + 2.0;
            }
            if (is_host && !has_partner) {
                ImGui::PushTextWrapPos(card_min.x + card_w - 16.0f);
                ImGui::TextColored(app::theme::kText, "%s",
                    app::Ui("Share this code with your friends (Campaign Co-op → Join a room).", false).c_str());
                ImGui::PopTextWrapPos();
            }
        }

        ImGui::Dummy(ImVec2(0, 2.0f));
        ImGui::PushTextWrapPos(card_min.x + card_w - 16.0f);
        ImGui::TextColored(app::theme::kMuted, "%s", app::Ui(guidance, false).c_str());
        ImGui::PopTextWrapPos();

        ImGui::Dummy(ImVec2(0, 8.0f));
        ImGui::Unindent(16.0f);
        ImGui::EndGroup();
        const ImVec2 card_max(card_min.x + card_w, ImGui::GetItemRectMax().y + 2.0f);
        draw->ChannelsSetCurrent(0);
        app::theme::DrawAccentCardFrame(draw, card_min, card_max, accent);
        draw->ChannelsMerge();

        ImGui::Dummy(ImVec2(0, 10.0f));
        if (is_host) {
            struct MissionEntry { int level; const char* label; };
            static constexpr MissionEntry kMissions[] = {
                {0, "1. Veblensk City Street"},
                {1, "2. Treneska Border Crossing"},
                {5, "3. Naszran Town"},
                {3, "4. Naszran Foundry"},
                {4, "5. Tivliz Asylum"},
                {6, "6. Graznei Bridge"},
                {7, "7. Spetriniv Gulag"},
                {8, "8. Spetriniv Gulag (Final)"},
            };
            static constexpr const char* kDifficulties[] = {"EASY", "NORMAL", "HARD", "BLACK OPS"};
            static int selected_mission = 0;
            static int selected_difficulty = 1;

            ImDrawList* mdraw = ImGui::GetWindowDrawList();
            mdraw->ChannelsSplit(2);
            mdraw->ChannelsSetCurrent(1);
            const ImVec2 mmin = ImGui::GetCursorScreenPos();
            const float mw = ImGui::GetContentRegionAvail().x;
            ImGui::BeginGroup();
            ImGui::Indent(16.0f);
            ImGui::Dummy(ImVec2(0, 8.0f));
            ImGui::TextColored(app::theme::kGold, "%s", app::Ui("LAUNCH MISSION").c_str());
            ImGui::Dummy(ImVec2(0, 4.0f));

            const float inner_w = std::max(220.0f, mw - 32.0f);
            const float diff_w = std::min(155.0f, inner_w * 0.34f);
            const float mission_w = std::max(140.0f, inner_w - diff_w - ImGui::GetStyle().ItemSpacing.x);

            ImGui::BeginGroup();
            ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("MISSION", false).c_str());
            ImGui::SetNextItemWidth(mission_w);
            if (ImGui::BeginCombo("##coop_mission", kMissions[selected_mission].label)) {
                for (int i = 0; i < int(std::size(kMissions)); ++i) {
                    const bool is_sel = (selected_mission == i);
                    if (ImGui::Selectable(kMissions[i].label, is_sel)) selected_mission = i;
                    if (is_sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::EndGroup();

            ImGui::SameLine();
            ImGui::BeginGroup();
            ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("DIFFICULTY", false).c_str());
            ImGui::SetNextItemWidth(diff_w);
            const std::string cur_diff = app::Ui(kDifficulties[selected_difficulty], false);
            if (ImGui::BeginCombo("##coop_diff", cur_diff.c_str())) {
                for (int i = 0; i < int(std::size(kDifficulties)); ++i) {
                    const bool is_sel = (selected_difficulty == i);
                    if (ImGui::Selectable(app::Ui(kDifficulties[i], false).c_str(), is_sel)) selected_difficulty = i;
                    if (is_sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            ImGui::EndGroup();

            ImGui::Dummy(ImVec2(0, 6.0f));
            ImGui::BeginDisabled(waiting_for_room_code);
            if (app::theme::PrimaryButton(app::Ui("START MISSION", false).c_str(),
                                          ImVec2(inner_w, std::max(38.0f, ImGui::GetFrameHeight() * 1.2f)))) {
                RequestLaunchMission(kMissions[selected_mission].level, selected_difficulty);
            }
            ImGui::EndDisabled();
            ImGui::TextColored(app::theme::kMuted, "%s",
                               app::Ui("Or start any mission from the game's normal campaign menu.", false).c_str());
            ImGui::Dummy(ImVec2(0, 8.0f));
            ImGui::Unindent(16.0f);
            ImGui::EndGroup();
            const ImVec2 mmax(mmin.x + mw, ImGui::GetItemRectMax().y + 2.0f);
            mdraw->ChannelsSetCurrent(0);
            app::theme::DrawAccentCardFrame(mdraw, mmin, mmax, app::theme::kGoldU32);
            mdraw->ChannelsMerge();
            ImGui::Dummy(ImVec2(0, 10.0f));
        }

        ImGui::TextColored(app::theme::kGold, "%s (%d / %d)", app::Ui("PLAYERS").c_str(), session.players, session.capacity);
        ImGui::Separator();
        for (const auto& member : session.members) {
            ImGui::TextColored(member.local ? app::theme::kGold : app::theme::kText, "%s%s%s",
                member.nickname.c_str(), member.local ? " (you)" : "", member.host ? " (host)" : "");
        }

        ImGui::Dummy(ImVec2(0, 10.0f));
        ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("NICKNAME", false).c_str());
        ImGui::SetNextItemWidth(std::min(280.0f, ImGui::GetContentRegionAvail().x));
        bool enter_nickname = ImGui::InputText("##coop_nick", nickname, sizeof nickname, ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsItemDeactivatedAfterEdit() || enter_nickname) {
            RequestNickname(nickname);
            std::snprintf(nickname, sizeof nickname, "%s", CleanNickname(nickname).c_str());
        }

        ImGui::Dummy(ImVec2(0, 10.0f));
        if (app::theme::DangerButton(app::Ui(is_host ? "CLOSE ROOM" : "LEAVE ROOM", false).c_str(),
                                     ImVec2(0, ImGui::GetFrameHeight() * 1.15f))) {
            game::Opt().coop = 0;
            app::Save();
            RequestStop();
        }
    } else {
        // Offline / idle: aligned Nickname + equal-height side-by-side cards (Host | Join)
        ImGui::TextColored(app::theme::kMuted, "%s", app::Ui("NICKNAME", false).c_str());
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
        bool enter_nickname = ImGui::InputText("##coop_nick", nickname, sizeof nickname, ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsItemDeactivatedAfterEdit() || enter_nickname) {
            RequestNickname(nickname);
            std::snprintf(nickname, sizeof nickname, "%s", CleanNickname(nickname).c_str());
        }
        ImGui::Dummy(ImVec2(0, 10.0f));

        if (!session.online_available) {
            ImGui::TextWrapped("%s", app::Ui("Rooms by code need this page's co-op relay.", false).c_str());
        }

        ImGui::BeginDisabled(!session.online_available);
        const bool two_cols = ImGui::GetContentRegionAvail().x >= 430.0f;
        const float btn_h = std::max(40.0f, ImGui::GetFrameHeight() * 1.25f);
        const float card_min_h = two_cols ? std::max(185.0f, ImGui::GetFontSize() * 10.2f) : 0.0f;
        auto draw_host_card = [&]() {
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->ChannelsSplit(2);
            draw->ChannelsSetCurrent(1);
            const ImVec2 cmin = ImGui::GetCursorScreenPos();
            const float cw = ImGui::GetContentRegionAvail().x;
            ImGui::BeginGroup();
            ImGui::Indent(14.0f);
            ImGui::Dummy(ImVec2(0, 10.0f));
            ImGui::TextColored(app::theme::kGold, "%s", app::Ui("HOST A ROOM").c_str());
            ImGui::Dummy(ImVec2(0, 2.0f));
            ImGui::PushTextWrapPos(cmin.x + cw - 14.0f);
            ImGui::TextColored(app::theme::kMuted, "%s",
                app::Ui("Generate a code for your friends. You pick the campaign mission.", false).c_str());
            ImGui::PopTextWrapPos();
            if (card_min_h > 0.0f) {
                const float used = ImGui::GetCursorScreenPos().y - cmin.y;
                const float push = card_min_h - used - btn_h - 16.0f;
                if (push > 6.0f) ImGui::Dummy(ImVec2(0, push));
                else ImGui::Dummy(ImVec2(0, 8.0f));
            } else {
                ImGui::Dummy(ImVec2(0, 8.0f));
            }
            if (app::theme::PrimaryButton(app::Ui("CREATE ROOM", false).c_str(), ImVec2(cw - 28.0f, btn_h))) {
                RequestOnline(Role::Host);
            }
            ImGui::Dummy(ImVec2(0, 10.0f));
            ImGui::Unindent(14.0f);
            ImGui::EndGroup();
            const float end_y = std::max(ImGui::GetItemRectMax().y + 2.0f, cmin.y + card_min_h);
            const ImVec2 cmax(cmin.x + cw, end_y);
            draw->ChannelsSetCurrent(0);
            app::theme::DrawAccentCardFrame(draw, cmin, cmax, app::theme::kGoldU32);
            draw->ChannelsMerge();
        };
        auto draw_join_card = [&]() {
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->ChannelsSplit(2);
            draw->ChannelsSetCurrent(1);
            const ImVec2 cmin = ImGui::GetCursorScreenPos();
            const float cw = ImGui::GetContentRegionAvail().x;
            ImGui::BeginGroup();
            ImGui::Indent(14.0f);
            ImGui::Dummy(ImVec2(0, 10.0f));
            ImGui::TextColored(app::theme::kAlly, "%s", app::Ui("JOIN A ROOM").c_str());
            ImGui::Dummy(ImVec2(0, 2.0f));
            ImGui::PushTextWrapPos(cmin.x + cw - 14.0f);
            ImGui::TextColored(app::theme::kMuted, "%s",
                app::Ui("Enter the host's code. Your game loads their mission automatically.", false).c_str());
            ImGui::PopTextWrapPos();
            ImGui::Dummy(ImVec2(0, 8.0f));
            ImGui::SetNextItemWidth(cw - 28.0f);
            bool submitted = ImGui::InputTextWithHint("##coop_code", "EX6ABC", room_code, sizeof room_code,
                                                      ImGuiInputTextFlags_CharsUppercase | ImGuiInputTextFlags_EnterReturnsTrue);
            if (card_min_h > 0.0f) {
                const float used = ImGui::GetCursorScreenPos().y - cmin.y;
                const float push = card_min_h - used - btn_h - 16.0f;
                if (push > 4.0f) ImGui::Dummy(ImVec2(0, push));
                else ImGui::Dummy(ImVec2(0, 4.0f));
            } else {
                ImGui::Dummy(ImVec2(0, 4.0f));
            }
            ImGui::BeginDisabled(!room_code[0]);
            if (ImGui::Button(app::Ui("JOIN ROOM", false).c_str(), ImVec2(cw - 28.0f, btn_h)) || (submitted && room_code[0])) {
                RequestOnline(Role::Join, room_code);
            }
            ImGui::EndDisabled();
            ImGui::Dummy(ImVec2(0, 10.0f));
            ImGui::Unindent(14.0f);
            ImGui::EndGroup();
            const float end_y = std::max(ImGui::GetItemRectMax().y + 2.0f, cmin.y + card_min_h);
            const ImVec2 cmax(cmin.x + cw, end_y);
            draw->ChannelsSetCurrent(0);
            app::theme::DrawAccentCardFrame(draw, cmin, cmax, app::theme::kAllyU32);
            draw->ChannelsMerge();
        };

        if (two_cols) {
            if (ImGui::BeginTable("##coop_cards", 2, ImGuiTableFlags_SizingStretchSame)) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                draw_host_card();
                ImGui::TableNextColumn();
                draw_join_card();
                ImGui::EndTable();
            }
        } else {
            draw_host_card();
            ImGui::Dummy(ImVec2(0, 8.0f));
            draw_join_card();
        }
        ImGui::EndDisabled();
    }

#if !defined(BLACK_WEB_MULTIPLAYER)
    Section("LAN / DIRECT IP");
    ImGui::BeginDisabled(session.running || session.pending);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8);
    ImGui::InputInt("UDP port", &port, 0);
    const bool valid_port = port > 0 && port <= 65535;
    auto save = [&](Role role, const std::string& host) {
        game::Opt().coop = uint32_t(role);
        game::Opt().coop_port = uint32_t(port);
        app::Get().join_ip = host;
        app::Save();
    };
    ImGui::BeginDisabled(!valid_port);
    if (ImGui::Button("Host server")) {
        save(Role::Host, address);
        RequestStart(Role::Host, {}, uint16_t(port));
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(session.searching);
    if (ImGui::Button("Find LAN servers")) RequestSearch(uint16_t(port));
    ImGui::EndDisabled();
    ImGui::Spacing();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 20);
    ImGui::InputText("Host IP / name", address, sizeof address);
    ImGui::BeginDisabled(!address[0]);
    if (ImGui::Button("Join by address")) {
        save(Role::Join, address);
        RequestStart(Role::Join, address, uint16_t(port));
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    Section("LAN SERVERS");
    if (session.searching) ImGui::TextUnformatted("Searching...");
    else if (session.servers.empty()) ImGui::TextWrapped("Find servers on this network using the UDP port above.");
    for (const auto& server : session.servers) {
        std::string endpoint = server.address + ":" + std::to_string(server.port);
        ImGui::PushID(endpoint.c_str());
        ImGui::Text("%s  %s", server.name.c_str(), endpoint.c_str());
        ImGui::SameLine();
        ImGui::BeginDisabled(server.busy);
        if (ImGui::Button(server.busy ? "Full" : "Join")) {
            port = server.port;
            std::snprintf(address, sizeof address, "%s", server.address.c_str());
            save(Role::Join, server.address);
            RequestStart(Role::Join, server.address, server.port);
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ImGui::EndDisabled();
    if (!valid_port) ImGui::TextUnformatted("Enter a port from 1 to 65535.");
#endif
    ImGui::Dummy(ImVec2(0, 8.0f));
    ImGui::TextColored(app::theme::kMuted, "%s", app::Ui(
        "F8 brings you to your partner · black-seamless-coop (MIT)", false).c_str());
}

void DrawMarkers() {
    if (!Networked()) return;
    // F8: "get me out of here", to a partner (upstream it was the Win32 window's key)
    if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F8, false)) AskRescue();
    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    if (size.x <= 0.0f || size.y <= 0.0f) return;

    const float aspect = game::Aspect();
    const float frame_w = std::min(size.x, size.y * aspect);
    const float frame_h = frame_w / aspect;
    const float frame_x = (size.x - frame_w) * 0.5f;
    const float frame_y = (size.y - frame_h) * 0.5f;

    std::string use_key = input::ActionKeys("use");
    if (use_key.empty()) use_key = "F";

    // Down player's own status banner + live revive progress bar
    if (life::Held()) {
        const float prog = life::ReviveProgress();
        const std::string status = life::HeldStatus();
        char sub[192];
        if (prog > 0.01f) {
            std::snprintf(sub, sizeof sub, "%s  ·  %d%%", app::Ui("BEING REVIVED", false).c_str(), int(prog * 100.0f + 0.5f));
        } else {
            const std::string fmt = app::Ui("A partner can hold [%s] beside your body to revive you.", false);
            std::snprintf(sub, sizeof sub, fmt.c_str(), use_key.c_str());
        }
        const ImVec2 t1 = ImGui::CalcTextSize(status.c_str());
        const ImVec2 t2 = ImGui::CalcTextSize(sub);
        const float card_w = std::max(320.0f, std::max(t1.x, t2.x) + 34.0f);
        const float bar_extra = prog > 0.01f ? 14.0f : 0.0f;
        const float card_h = t1.y + t2.y + 24.0f + bar_extra;
        const ImVec2 rmin((size.x - card_w) * 0.5f, frame_y + frame_h * 0.78f);
        const ImVec2 rmax(rmin.x + card_w, rmin.y + card_h);
        const ImU32 accent = prog > 0.01f ? app::theme::kAllyU32 : app::theme::kDangerU32;
        draw->AddRectFilled(rmin, rmax, app::theme::kPanelU32, 4.0f);
        draw->AddRect(rmin, rmax, app::theme::kLineU32, 4.0f, 0, 1.0f);
        draw->AddRectFilled(rmin, ImVec2(rmin.x + 3.0f, rmax.y), accent, 0.0f);
        draw->AddText(ImVec2(rmin.x + (card_w - t1.x) * 0.5f, rmin.y + 9.0f), accent, status.c_str());
        draw->AddText(ImVec2(rmin.x + (card_w - t2.x) * 0.5f, rmin.y + 12.0f + t1.y), ImGui::ColorConvertFloat4ToU32(app::theme::kMuted), sub);
        if (prog > 0.01f) {
            const float bx0 = rmin.x + 18.0f, bx1 = rmax.x - 18.0f, by = rmax.y - 11.0f;
            draw->AddRectFilled(ImVec2(bx0, by), ImVec2(bx1, by + 5.0f), IM_COL32(42, 52, 38, 255), 2.0f);
            draw->AddRectFilled(ImVec2(bx0, by), ImVec2(bx0 + (bx1 - bx0) * prog, by + 5.0f), app::theme::kAllyU32, 2.0f);
        }
    }

    const std::vector<Marker> markers = Markers();
    if (markers.empty()) return;

    const float sx = frame_w / (aspect * 480.0f);
    const float sy = frame_h / 480.0f;
    const float pulse = 0.55f + 0.45f * std::sin(float(ImGui::GetTime()) * 5.0f);

    const Marker* revive_prompt = nullptr;
    for (const Marker& m : markers) {
        if (m.in_revive_range && (!revive_prompt || m.reviving || m.distance < revive_prompt->distance)) {
            revive_prompt = &m;
        }
        const float px = std::clamp(frame_x + m.x * sx, frame_x + 28.0f, frame_x + frame_w - 28.0f);
        const float py = std::clamp(frame_y + m.y * sy, frame_y + 28.0f, frame_y + frame_h - 28.0f);

        if (m.down) {
            // Emergency revive beacon over the downed ally's body (or clamped on screen edge)
            char label[128];
            const std::string rev_lbl = app::Ui("REVIVE");
            if (m.on_screen) {
                std::snprintf(label, sizeof label, "%s · %s · %.0fm", rev_lbl.c_str(), m.name[0] ? m.name : "Partner", double(m.distance));
            } else if (m.x < aspect * 240.0f) {
                std::snprintf(label, sizeof label, "< %s · %s · %.0fm", rev_lbl.c_str(), m.name[0] ? m.name : "Partner", double(m.distance));
            } else {
                std::snprintf(label, sizeof label, "%s · %s · %.0fm >", rev_lbl.c_str(), m.name[0] ? m.name : "Partner", double(m.distance));
            }
            const ImVec2 tsz = ImGui::CalcTextSize(label);
            const float cross_box = 18.0f;
            const float box_w = cross_box + 8.0f + tsz.x + 16.0f;
            const float box_h = std::max(26.0f, tsz.y + 10.0f);
            ImVec2 bmin(px - box_w * 0.5f, py - box_h - 8.0f);
            bmin.x = std::clamp(bmin.x, frame_x + 8.0f, frame_x + frame_w - box_w - 8.0f);
            bmin.y = std::clamp(bmin.y, frame_y + 8.0f, frame_y + frame_h - box_h - 8.0f);
            const ImVec2 bmax(bmin.x + box_w, bmin.y + box_h);

            const ImU32 danger_pulse = IM_COL32(238, 118, 92, static_cast<uint8_t>(185 + 70 * pulse));
            draw->AddRectFilled(bmin, bmax, IM_COL32(34, 18, 16, 232), 4.0f);
            draw->AddRect(bmin, bmax, danger_pulse, 4.0f, 0, 1.5f);
            // Medical cross icon (+)
            const ImVec2 cc(bmin.x + 14.0f, bmin.y + box_h * 0.5f);
            draw->AddRectFilled(ImVec2(cc.x - 2.0f, cc.y - 6.0f), ImVec2(cc.x + 2.0f, cc.y + 6.0f), danger_pulse);
            draw->AddRectFilled(ImVec2(cc.x - 6.0f, cc.y - 2.0f), ImVec2(cc.x + 6.0f, cc.y + 2.0f), danger_pulse);
            draw->AddText(ImVec2(bmin.x + cross_box + 8.0f, bmin.y + (box_h - tsz.y) * 0.5f), IM_COL32(250, 232, 224, 255), label);
            if (m.on_screen) {
                draw->AddTriangleFilled(ImVec2(px - 5.0f, bmax.y + 1.0f), ImVec2(px + 5.0f, bmax.y + 1.0f),
                                        ImVec2(px, bmax.y + 7.0f), danger_pulse);
            }
            continue;
        }

        // Living partner overhead nametag with downward chevron pointing directly above their head
        const ImVec2 text = ImGui::CalcTextSize(m.text);
        const float box_w = text.x + 16.0f;
        const float box_h = text.y + 8.0f;
        ImVec2 rmin(px - box_w * 0.5f, py - box_h - (m.on_screen ? 8.0f : 0.0f));
        rmin.x = std::clamp(rmin.x, frame_x + 8.0f, frame_x + frame_w - box_w - 8.0f);
        rmin.y = std::clamp(rmin.y, frame_y + 8.0f, frame_y + frame_h - box_h - 8.0f);
        const ImVec2 rmax(rmin.x + box_w, rmin.y + box_h);
        const ImU32 color = m.on_screen ? app::theme::kAllyU32 : app::theme::kGoldU32;
        draw->AddRectFilled(rmin, rmax, app::theme::kPanelU32, 3.0f);
        draw->AddRectFilled(rmin, ImVec2(rmin.x + 2.5f, rmax.y), color, 0.0f);
        draw->AddText(ImVec2(rmin.x + 9.0f, rmin.y + 4.0f), color, m.text);
        if (m.on_screen) {
            draw->AddTriangleFilled(ImVec2(px - 4.5f, rmax.y + 1.0f), ImVec2(px + 4.5f, rmax.y + 1.0f),
                                    ImVec2(px, rmax.y + 6.5f), color);
        }
    }

    // Prominent center-bottom revive prompt + real-time progress bar when standing next to a downed partner
    if (revive_prompt) {
        const char* who = revive_prompt->name[0] ? revive_prompt->name : "Partner";
        char prompt[160];
        if (revive_prompt->reviving) {
            const std::string fmt = app::Ui("REVIVING %s", false);
            char head[128];
            std::snprintf(head, sizeof head, fmt.c_str(), who);
            std::snprintf(prompt, sizeof prompt, "%s  ·  %d%%", head, int(revive_prompt->revive_progress * 100.0f + 0.5f));
        } else {
            const std::string fmt = app::Ui("HOLD [%s] TO REVIVE %s", false);
            std::snprintf(prompt, sizeof prompt, fmt.c_str(), use_key.c_str(), who);
        }
        const ImVec2 tsz = ImGui::CalcTextSize(prompt);
        const float card_w = std::max(280.0f, tsz.x + 36.0f);
        const float card_h = tsz.y + (revive_prompt->reviving ? 32.0f : 20.0f);
        const ImVec2 pmin((size.x - card_w) * 0.5f, frame_y + frame_h * 0.64f);
        const ImVec2 pmax(pmin.x + card_w, pmin.y + card_h);
        const ImU32 accent = revive_prompt->reviving ? app::theme::kAllyU32 : app::theme::kGoldU32;
        draw->AddRectFilled(pmin, pmax, app::theme::kPanelU32, 4.0f);
        draw->AddRect(pmin, pmax, accent, 4.0f, 0, 1.5f);
        draw->AddText(ImVec2(pmin.x + (card_w - tsz.x) * 0.5f, pmin.y + 9.0f), accent, prompt);
        if (revive_prompt->reviving) {
            const float bx0 = pmin.x + 18.0f, bx1 = pmax.x - 18.0f, by = pmax.y - 12.0f;
            draw->AddRectFilled(ImVec2(bx0, by), ImVec2(bx1, by + 6.0f), IM_COL32(42, 52, 38, 255), 3.0f);
            draw->AddRectFilled(ImVec2(bx0, by), ImVec2(bx0 + (bx1 - bx0) * revive_prompt->revive_progress, by + 6.0f),
                                app::theme::kAllyU32, 3.0f);
        }
    }
}

}  // namespace coop::panel
