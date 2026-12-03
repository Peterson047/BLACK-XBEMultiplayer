#pragma once
// The "help keep the project running" lower third (assets/mark/support.png):
// at the start of a multiplayer match and of every single-player level, at the
// bottom centre of the game's frame for a few seconds.
namespace game::mp::support_banner {

// any thread: show it now (a match started)
void Show();
// render thread, inside the ImGui frame; also notices a new level coming up
void Draw();

}  // namespace game::mp::support_banner
