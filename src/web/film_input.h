#pragma once
namespace webinput {
// Called under the host pad mutex. Latches short presses until the film tick.
void UpdateFilmButtons(bool down);
}
