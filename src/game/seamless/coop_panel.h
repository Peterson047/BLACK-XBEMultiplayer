#pragma once
// The F10 panel's CO-OP page; inside the ImGui frame, the UI lock held.
namespace coop::panel {
void Draw();
// The partners' names over their heads (and an arrow at the screen's edge when they are behind),
// every frame in the UI's frame, from the game thread's last markers.
void DrawMarkers();
}
