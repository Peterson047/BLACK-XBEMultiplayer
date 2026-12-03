#include "common/translations.h"
#include <cassert>
#include <string>
namespace game {
bool HasLanguages() { return true; }
const std::string& BootLanguage() { static const std::string language = "fra"; return language; }
}
int main() {
    // Browser UI defaults to English independently of the campaign language.
    assert(app::Ui("SESSION", false) == "SESSION");
    app::SetInterfaceLanguage(true);
    assert(app::Ui("SESSION", false) == "Sessão");
    assert(app::Ui("SESSION") == "SESSÃO");
    assert(app::Ui("Campaign Co-op", false) == "Campanha co-op");
    assert(app::Ui("HEALTH REGENERATION", false) == "Regeneração de vida");
    assert(app::Ui("MATCH IN PROGRESS", false) == "Partida em andamento");
    assert(app::Ui("ENABLED BY SERVER", false) == "Ativada pelo servidor");
    assert(app::Ui("DISABLED BY SERVER", false) == "Desativada pelo servidor");
    assert(app::Ui("CONTINUE PLAYING", false) == "Continuar jogando");
    assert(app::Ui("MENU OPEN · ONLINE SESSION CONTINUES", false) == "Menu aberto · a sessão online continua");
    assert(app::Ui("SPAWN PROTECTION", false) == "Proteção de nascimento");
    assert(app::Ui("EQUIPPED", false) == "Equipada");
    assert(app::Ui("CONFIRMING...", false) == "Confirmando...");
    assert(app::Ui("MATCH FINISHED", false) == "Partida encerrada");
    assert(app::Ui("REGEN ON", false) == "Regen ativa");
    assert(app::Ui("Unknown English text", false) == "Unknown English text");
    app::SetInterfaceLanguage(false);
    assert(app::Ui("SESSION", false) == "SESSION");
    assert(game::BootLanguage() == "fra");
}
