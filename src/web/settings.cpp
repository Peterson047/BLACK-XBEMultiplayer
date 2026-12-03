// MVP boots the game's default English setting. The shared native language
// hook selects US/UK from the actual files on the mounted local disc.
#include <string>
namespace game {
const std::string& BootLanguage() { static const std::string language="int"; return language; }
}
