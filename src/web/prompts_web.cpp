// Browser side of src/game/engine/prompts.cpp (compiled unchanged): the key bound to each
// pad button comes from the same native action table (generated input_actions.h); the
// browser has no options menu of its own and boots in English, as settings.cpp says.
#include <string>
#include <cstdint>
#include "input_actions.h"

namespace game { uint32_t OptionsText(uint32_t) { return 0; } }
namespace input {
std::string ButtonKey(int button) {
    if (button < 0 || button >= int(webinput::buttonKeys.size())) return {};
    return std::string(webinput::buttonKeys[size_t(button)]);
}
}
