// Text the recomp adds in French, German, Italian and Spanish: Double Agent recomp's wording where the English is the
// same, in sentence case with German's nouns capitalized; the panel's rows and the game's menu show it in capitals.
#include <algorithm>
#include <atomic>
#include <cctype>
#include <iterator>
#include <map>
#include <mutex>

#include "common/options.h"
#include "common/translations.h"

namespace {
#ifdef BLACK_WEB_MULTIPLAYER
std::atomic<int> interface_language{0}; // English until browser preferences arrive
#else
std::atomic<int> interface_language{-1}; // preserve native game-language behavior
#endif
struct ModEntry { std::string_view english; std::u16string_view portuguese; };
constexpr ModEntry kModPortuguese[] = {

    {"SESSION", u"Sessão"},
    {"MULTIPLAYER", u"Multiplayer"},
    {"CAMPAIGN CO-OP", u"Campanha co-op"},
    {"VIDEO", u"Vídeo"},
    {"AUDIO", u"Áudio"},
    {"CONTROLS", u"Controles"},
    {"PLAYER", u"Jogador"},
    {"CONTINUE", u"Continuar"},
    {"BACK", u"Voltar"},
    {"SETTINGS", u"Configurações"},
    {"APPLY", u"Aplicar"},
    {"DEFAULTS", u"Padrões"},
    {"DISPLAY", u"Tela"},
    {"GRAPHICS", u"Gráficos"},
    {"GENERAL", u"Geral"},
    {"MOUSE", u"Mouse"},
    {"KEYBOARD", u"Teclado"},
    {"LANGUAGE", u"Idioma"},
    {"ENGLISH", u"Inglês"},
    {"PORTUGUESE", u"Português"},
    {"AUTOMATIC", u"Automático"},
    {"ON", u"Ligado"},
    {"OFF", u"Desligado"},
    {"FULLSCREEN", u"Tela cheia"},
    {"RESOLUTION", u"Resolução"},
    {"RENDER RESOLUTION", u"Resolução de renderização"},
    {"FIELD OF VIEW", u"Campo de visão"},
    {"VIEWMODEL FIELD OF VIEW", u"Campo de visão da arma"},
    {"VERTICAL SYNC", u"Sincronização vertical"},
    {"MAX FRAME RATE", u"Limite de quadros"},
    {"FPS COUNTER", u"Contador de FPS"},
    {"RELOAD BLUR", u"Desfoque ao recarregar"},
    {"MOUSE SENSITIVITY", u"Sensibilidade do mouse"},
    {"INVERT LOOK", u"Inverter visão"},
    {"HOLD TO AIM", u"Segurar para mirar"},
    {"WALK SPEED", u"Velocidade ao andar"},
    {"UNLIMITED", u"Sem limite"},
    {"REFRESH RATE", u"Taxa de atualização"},
    {"NOT SUPPORTED", u"Não disponível"},
    {"GAME DEFAULT", u"Padrão do jogo"},
    {"SERVERS", u"Servidores"},
    {"JOIN", u"Entrar"},
    {"DISCONNECT", u"Desconectar"},
    {"NICKNAME", u"Apelido"},
    {"CREATE ROOM", u"Criar sala"},
    {"JOIN BY CODE", u"Entrar por código"},
    {"ROOM CODE", u"Código da sala"},
    {"COPY CODE", u"Copiar código"},
    {"HOSTING", u"Hospedando"},
    {"PARTNER", u"Parceiro"},
    {"HEALTH REGENERATION", u"Regeneração de vida"},
    {"SCOREBOARD", u"Placar"},
    {"ARMORY", u"Arsenal"},
    {"RESULTS", u"Resultados"},
    {"NEXT MAP", u"Próximo mapa"},
    {"WAITING FOR PLAYERS", u"Aguardando jogadores"},
    {"RECONNECT", u"Reconectar"},
    {"LEAVE MATCH", u"Sair da partida"},
    {"LEAVE / STOP ROOM", u"Sair / encerrar sala"},
    {"CLOSE", u"Fechar"},
    {"SOLO / CAMPAIGN", u"Campanha / solo"},
    {"TEAM DEATHMATCH", u"Team Deathmatch"},
    {"OFFLINE", u"Offline"},
    {"MATCH IN PROGRESS", u"Partida em andamento"},
    {"CAMPAIGN WITH FRIENDS", u"Campanha com amigos"},
    {"NO ONLINE SESSION", u"Sem sessão online"},
    {"ENABLED BY SERVER", u"Ativada pelo servidor"},
    {"DISABLED BY SERVER", u"Desativada pelo servidor"},
    {"TDM ONLY RULE", u"Regra exclusiva do TDM"},
    {"CONTINUE PLAYING", u"Continuar jogando"},
    {"OPEN MULTIPLAYER", u"Abrir multiplayer"},
    {"OPEN CAMPAIGN CO-OP", u"Abrir campanha co-op"},
    {"MENU OPEN · ONLINE SESSION CONTINUES", u"Menu aberto · a sessão online continua"},
    {"Press F10 or Continue to return to the game.", u"Pressione F10 ou Continuar para voltar ao jogo."},
    {"Match rules are controlled by the server. Opening F10 does not pause online matches.", u"As regras da partida são definidas pelo servidor. Abrir F10 não pausa partidas online."},
    {"Revive and checkpoints follow campaign rules. Opening F10 does not pause your partners.", u"Revive e checkpoints seguem as regras da campanha. Abrir F10 não pausa seus parceiros."},
    {"Choose Team Deathmatch or Campaign Co-op, or continue playing solo.", u"Escolha Team Deathmatch ou Campanha co-op, ou continue jogando solo."},
    {"Multiplayer: server browser, LAN rooms and direct connection", u"Multiplayer: lista de servidores, salas LAN e conexão direta"},
    {"Campaign co-op: create a room or join one by its code", u"Campanha co-op: crie uma sala ou entre por código"},
    {"ROOM BY CODE", u"Sala por código"},
    {"Up to 20 characters. You can change it during the match.", u"Até 20 caracteres. Você pode alterar durante a partida."},
    {"Send it to your friends: they join with it. Keep this tab open while you host.", u"Envie para seus amigos: eles entram com este código. Mantenha esta aba aberta enquanto hospeda."},
    {"Rooms by code need this page's co-op relay.", u"Salas por código precisam do relé co-op desta página."},
    {"Up to 8 players. The host plays the mission; joining loads the host's mission and difficulty. F8 or L3 + R3 brings you to your partner. Co-op by black-seamless-coop (Murilo D'agustin, MIT).", u"Até 8 jogadores. O host joga a missão; quem entra carrega a missão e dificuldade do host. F8 ou L3 + R3 leva você até o parceiro. Co-op por black-seamless-coop (Murilo D'agustin, MIT)."},
    {"a partner beside you picks you up", u"um parceiro ao lado pode te levantar"},
    {"PRESS A KEY", u"Pressione uma tecla"},
    {"UNBOUND", u"Sem tecla"},
    // UI-03: Gameplay HUD, Arsenal, Scoreboard, Killfeed & Results
    {"ARSENAL / TEAM DEATHMATCH", u"Arsenal / Team Deathmatch"},
    {"FREE LOADOUT", u"Equipamento livre"},
    {"PISTOLS", u"Pistolas"},
    {"SMGs", u"Submetralhadoras"},
    {"RIFLES", u"Rifles"},
    {"EQUIPPED", u"Equipada"},
    {"CONFIRMING...", u"Confirmando..."},
    {"PREPARING...", u"Preparando..."},
    {"SELECT", u"Selecionar"},
    {"FREE", u"Livre"},
    {"Unable to equip. Choose another weapon.", u"Não foi possível equipar. Escolha outra arma."},
    {"Preparing weapon...", u"Preparando arma..."},
    {"Waiting for host confirmation...", u"Aguardando confirmação do servidor..."},
    {"The same arsenal is available to both teams.", u"O mesmo arsenal está disponível para os dois times."},
    {"The opening window has expired. You may finish this selection.", u"A janela inicial expirou. Você ainda pode concluir esta escolha."},
    {"LIMIT", u"Limite"},
    {"ELIMINATED", u"Eliminado"},
    {"RESPAWNING IN", u"Retornando em"},
    {"SPAWN PROTECTION", u"Proteção de nascimento"},
    {"REGEN ON", u"Regen ativa"},
    {"REGEN OFF", u"Regen desligada"},
    {"Health regen ON · 5 s without damage · 10 HP/s", u"Regeneração ativa · 5 s sem dano · 10 HP/s"},
    {"WAITING FOR OTHER PLAYERS TO START", u"Aguardando outros jogadores para começar"},
    {"WAITING FOR AN OPPONENT", u"Aguardando um oponente"},
    {"the match starts with a player on each team", u"a partida começa com um jogador em cada time"},
    {"MATCH INTERRUPTED", u"Partida interrompida"},
    {"MATCH DRAW", u"Empate"},
    {"MATCH FINISHED", u"Partida encerrada"},
    {"STARTING IN", u"Começando em"},
    {"TIME", u"Tempo"},
    {"KILLS", u"Eliminações"},
    {"DEATHS", u"Mortes"},
    {"STATUS", u"Estado"},
    {"PING", u"Ping"},
    {"DEAD", u"Morto"},
    {"ALIVE", u"Vivo"},
    {"READY", u"Pronto"},
    {"WAITING", u"Aguardando"},
    {"YOU", u"Você"},
    {"HOST", u"Host"},
    {"Waiting for players to connect...", u"Aguardando jogadores entrarem..."},
    {"Waiting for match start...", u"Aguardando início da partida..."},
    {"connection failure", u"falha de conexão"},
    {"frag limit reached", u"limite de eliminações atingido"},
    {"time expired", u"tempo esgotado"},
    {"Ready for Rematch", u"Pronto para revanche"},
    {"YOU READY", u"Você pronto"},
    {"Buy a weapon at spawn · closes when you move", u"Escolha uma arma no spawn · fecha ao se mover"},
    {"Chat", u"Chat"},
    {"Team chat", u"Chat do time"},
    {"Rematch", u"Revanche"},
    {"Sprint", u"Correr"},
    // F10 overlay polish, live server status & balanced team switch
    {"MATCH", u"Partida"},
    {"ONLINE", u"Online"},
    {"CHECKING...", u"Verificando..."},
    {"CONNECTING...", u"Conectando..."},
    {"CONNECTED", u"Conectado"},
    {"IN MATCH", u"Em partida"},
    {"MAP", u"Mapa"},
    {"PLAYERS", u"Jogadores"},
    {"REFRESH", u"Atualizar"},
    {"JOIN MATCH", u"Entrar na partida"},
    {"BACK TO GAME", u"Voltar ao jogo"},
    {"SERVER", u"Servidor"},
    {"PASSWORD REQUIRED", u"Requer senha"},
    {"SERVER ADDRESS", u"Endereço do servidor"},
    {"PASSWORD (OPTIONAL)", u"Senha (opcional)"},
    {"ADVANCED CONNECTION", u"Outro servidor / senha"},
    {"TEAMS", u"Times"},
    {"SWITCH TO BLACK OPS", u"Mudar para Black Ops"},
    {"SWITCH TO SEVENTH WAVE", u"Mudar para Seventh Wave"},
    {"Switch blocked to keep teams balanced.", u"Troca bloqueada para manter os times equilibrados."},
    {"Match chat", u"Chat da partida"},
    {"Send", u"Enviar"},
    {"F10 or Esc to return to the game", u"F10 ou Esc para voltar ao jogo"},
    {"Online match continues in real time", u"A partida online continua em tempo real"},
    {"Server offline or unreachable", u"Servidor offline ou inacessível"},
    {"No players yet", u"Nenhum jogador ainda"},
    {"Empty", u"Vazio"},
    {"Create a room or enter a friend's code.", u"Crie uma sala ou digite o código de um amigo."},
    {"F8 brings you to your partner · black-seamless-coop (MIT)", u"F8 leva você até seu parceiro · black-seamless-coop (MIT)"},
    // Co-op host & guest guided UX
    {"HOST A ROOM", u"Criar uma sala"},
    {"JOIN A ROOM", u"Entrar em uma sala"},
    {"Generate a code for your friends. You pick the campaign mission.", u"Gere um código para seus amigos. Você escolhe a missão da campanha."},
    {"Enter the host's code. Your game loads their mission automatically.", u"Digite o código do host. Seu jogo carrega a missão dele automaticamente."},
    {"COPIED!", u"Copiado!"},
    {"OPENING ROOM...", u"Abrindo sala..."},
    {"Generating your room code. You can start the mission as soon as the code appears.", u"Gerando o código da sala. Você poderá iniciar a missão assim que o código aparecer."},
    {"CONNECTING TO ROOM...", u"Conectando à sala..."},
    {"WAITING FOR FRIENDS TO JOIN", u"Aguardando amigos entrarem"},
    {"PARTNERS CONNECTED", u"Parceiros conectados"},
    {"Share this code with your friends (Campaign Co-op → Join a room).", u"Envie este código aos seus amigos (Campanha co-op → Entrar em uma sala)."},
    {"You can already start or continue a campaign mission — they will join you.", u"Você já pode iniciar ou continuar uma missão — eles entram direto com você."},
    {"Close the menu (F10) to play together. Press F8 to regroup with a partner.", u"Feche o menu (F10) para jogar juntos. Pressione F8 para ir até seu parceiro."},
    {"CONNECTING TO HOST...", u"Conectando ao host..."},
    {"Waiting for the host's room to respond.", u"Aguardando resposta da sala do host."},
    {"SYNCING HOST MISSION...", u"Sincronizando missão do host..."},
    {"Loading the host's mission and difficulty automatically.", u"Carregando a missão e a dificuldade do host automaticamente."},
    {"CONNECTED TO HOST MISSION", u"Conectado à missão do host"},
    {"CONNECTED · WAITING FOR HOST TO START A MISSION", u"Conectado · aguardando o host iniciar a missão"},
    {"You are in the room! As soon as the host starts a mission, you will load in automatically.", u"Você já está na sala! Assim que o host iniciar uma missão, seu jogo entra automaticamente."},
    {"CLOSE ROOM", u"Encerrar sala"},
    {"LEAVE ROOM", u"Sair da sala"},
    {"JOIN ROOM", u"Entrar na sala"},
    // Co-op mission launcher & revive HUD
    {"LAUNCH MISSION", u"Iniciar missão"},
    {"MISSION", u"Missão"},
    {"DIFFICULTY", u"Dificuldade"},
    {"START MISSION", u"Iniciar missão"},
    {"Or start any mission from the game's normal campaign menu.", u"Ou inicie qualquer missão pelo menu normal da campanha."},
    {"REVIVE", u"Reviver"},
    {"HOLD [%s] TO REVIVE %s", u"Segure [%s] para reviver %s"},
    {"REVIVING %s", u"Revivendo %s"},
    {"BEING REVIVED", u"Sendo revivido"},
    {"A partner can hold [%s] beside your body to revive you.", u"Um parceiro pode segurar [%s] perto do seu corpo para te reviver."},
    {"EASY", u"Fácil"},
    {"NORMAL", u"Normal"},
    {"HARD", u"Difícil"},
    {"BLACK OPS", u"Black Ops"},
    // Multiplayer audio & music controls (F10 Settings & Match tab)
    {"MULTIPLAYER AUDIO", u"Áudio do multiplayer"},
    {"MULTIPLAYER MUSIC", u"Música do multiplayer"},
    {"MUSIC VOLUME", u"Volume da música"},
    {"COMBAT MUSIC", u"Música em combate"},
    {"MULTIPLAYER SOUNDS", u"Sons do multiplayer"},
    {"MUSIC: ON", u"Música: ligada"},
    {"MUSIC: OFF", u"Música: desligada"},
    {"NEXT TRACK", u"Próxima faixa"},
    {"MP SOUNDS: ON", u"Sons MP: ligados"},
    {"MP SOUNDS: OFF", u"Sons MP: desligados"},
};

// in game::kLanguages order after int
struct Entry {
    std::string_view english;
    std::u16string_view text[4];
};
constexpr Entry kEntries[] = {
    // options menu pages and the RECOMP SETTINGS sections
    {"RECOMP SETTINGS", {u"Paramètres Recomp", u"Recomp-Einstellungen", u"Impostazioni Recomp", u"Configuración de Recomp"}},
    {"MOUSE AND KEYBOARD", {u"Souris et clavier", u"Maus und Tastatur", u"Mouse e tastiera", u"Ratón y teclado"}},
    {"GENERAL", {u"Général", u"Allgemein", u"Generale", u"General"}},
    {"DISPLAY", {u"Affichage", u"Anzeige", u"Video", u"Pantalla"}},
    {"GRAPHICS", {u"Graphismes", u"Grafik", u"Grafica", u"Gráficos"}},
    {"PAGE", {u"Page", u"Seite", u"Pagina", u"Página"}},
    {"RESTORE DEFAULTS", {u"Rétablir les valeurs par défaut", u"Standard wiederherstellen", u"Ripristina predefiniti", u"Restaurar predeterminados"}},
    {"PRESS A KEY", {u"Appuyez sur une touche", u"Taste drücken", u"Premi un tasto", u"Pulsa una tecla"}},
    {"UNBOUND", {u"Non assigné", u"Nicht belegt", u"Non assegnato", u"Sin asignar"}},

    // RECOMP SETTINGS rows
    {"MONITOR", {u"Écran", u"Monitor", u"Monitor", u"Monitor"}},
    {"DISPLAY MODE", {u"Mode d'affichage", u"Anzeigemodus", u"Modalità schermo", u"Modo de pantalla"}},
    {"RESOLUTION", {u"Résolution", u"Auflösung", u"Risoluzione", u"Resolución"}},
    {"RENDER RESOLUTION", {u"Résolution de rendu", u"Render-Auflösung", u"Risoluzione di rendering", u"Resolución de renderizado"}},
    {"FIELD OF VIEW", {u"Champ de vision", u"Sichtfeld", u"Campo visivo", u"Campo de visión"}},
    {"VIEWMODEL FIELD OF VIEW", {u"Champ de vision de l'arme", u"Waffen-Sichtfeld", u"Campo visivo dell'arma", u"Campo de visión del arma"}},
    {"VERTICAL SYNC", {u"Synchro verticale", u"V-Sync", u"Sincronia verticale", u"Sincronismo vertical"}},
    {"FMV SCALE", {u"Échelle des cinématiques", u"Videoskalierung", u"Scala dei filmati", u"Escala de vídeos"}},
    {"FILL", {u"Remplir", u"Füllen", u"Riempi", u"Rellenar"}},
    {"HDR OUTPUT", {u"Sortie HDR", u"HDR-Ausgabe", u"Uscita HDR", u"Salida HDR"}},
    {"MAX FRAME RATE", {u"Images par seconde max.", u"Max. Bildrate", u"Frame rate massimo", u"Fotogramas por segundo máx."}},
    {"FPS COUNTER", {u"Compteur d'images par seconde", u"FPS-Anzeige", u"Contatore FPS", u"Contador de FPS"}},
    {"ANISOTROPIC FILTERING", {u"Filtrage anisotropique", u"Anisotropische Filterung", u"Filtro anisotropico", u"Filtro anisotrópico"}},
    {"DRAW DISTANCE", {u"Distance d'affichage", u"Sichtweite", u"Distanza visiva", u"Distancia de dibujado"}},
    {"AMBIENT OCCLUSION", {u"Occlusion ambiante", u"Ambient Occlusion", u"Occlusione ambientale", u"Oclusión ambiental"}},
    {"RELOAD BLUR", {u"Flou au rechargement", u"Nachlade-Unschärfe", u"Sfocatura in ricarica", u"Desenfoque al recargar"}},
    {"SKIP INTROS", {u"Passer les intros", u"Intros überspringen", u"Salta introduzione", u"Saltar introducción"}},
    {"PAUSE ON FOCUS LOSS", {u"Pause en arrière-plan", u"Pause im Hintergrund", u"Pausa in background", u"Pausa en segundo plano"}},
    {"LANGUAGE", {u"Langue", u"Sprache", u"Lingua", u"Idioma"}},
    {"AUDIO OUTPUT", {u"Sortie audio", u"Audioausgabe", u"Uscita audio", u"Salida de audio"}},

    // their values
    {"FULLSCREEN", {u"Plein écran", u"Vollbild", u"Schermo intero", u"Pantalla completa"}},
    {"WINDOWED", {u"Fenêtré", u"Fenster", u"Finestra", u"Ventana"}},
    {"BORDERLESS", {u"Fenêtré sans bordure", u"Randloses Fenster", u"Finestra senza bordi", u"Ventana sin bordes"}},
    {"ON", {u"Oui", u"Ein", u"Sì", u"Sí"}},
    {"OFF", {u"Non", u"Aus", u"No", u"No"}},
    {"UNLIMITED", {u"Illimité", u"Unbegrenzt", u"Illimitato", u"Ilimitado"}},
    {"REFRESH RATE", {u"Fréquence de rafraîchissement", u"Bildwiederholfrequenz", u"Frequenza di aggiornamento", u"Frecuencia de actualización"}},
    {"AUTOMATIC", {u"Automatique", u"Automatisch", u"Automatico", u"Automático"}},
    {"GAME DEFAULT", {u"Par défaut du jeu", u"Spielstandard", u"Predefinito del gioco", u"Predeterminado del juego"}},
    {"NOT SUPPORTED", {u"Non pris en charge", u"Nicht unterstützt", u"Non supportato", u"No compatible"}},
    {"MONO", {u"Mono", u"Mono", u"Mono", u"Mono"}},
    {"2.0 STEREO", {u"2.0 Stéréo", u"2.0 Stereo", u"2.0 Stereo", u"2.0 Estéreo"}},
    {"5.1 SURROUND", {u"5.1 Surround", u"5.1 Surround", u"5.1 Surround", u"5.1 Envolvente"}},
    {"(DEFAULT)", {u"(par défaut)", u"(Standard)", u"(predefinito)", u"(por defecto)"}},
    {"(RESTART)", {u"(redémarrage)", u"(Neustart)", u"(riavvio)", u"(reinicio)"}},
    {"PRIMARY", {u"Principal", u"Primär", u"Principale", u"Principal"}},
    {"(PRIMARY)", {u"(principal)", u"(primär)", u"(principale)", u"(principal)"}},
    {"ENGLISH", {u"Anglais", u"Englisch", u"Inglese", u"Inglés"}},
    {"FRENCH", {u"Français", u"Französisch", u"Francese", u"Francés"}},
    {"GERMAN", {u"Allemand", u"Deutsch", u"Tedesco", u"Alemán"}},
    {"ITALIAN", {u"Italien", u"Italienisch", u"Italiano", u"Italiano"}},
    {"SPANISH", {u"Espagnol", u"Spanisch", u"Spagnolo", u"Español"}},

    // MOUSE AND KEYBOARD rows
    {"MOUSE SENSITIVITY", {u"Sensibilité de la souris", u"Mausempfindlichkeit", u"Sensibilità del mouse", u"Sensibilidad del ratón"}},
    {"INVERT LOOK", {u"Inverser la visée", u"Blick umkehren", u"Inverti visuale", u"Invertir vista"}},
    {"HOLD TO AIM", {u"Maintenir pour viser", u"Zum Zielen halten", u"Tieni premuto per mirare", u"Mantener para apuntar"}},
    {"WALK SPEED", {u"Vitesse de marche", u"Gehgeschwindigkeit", u"Velocità di camminata", u"Velocidad al caminar"}},
    {"MOVE FORWARD", {u"Avancer", u"Vorwärts bewegen", u"Avanti", u"Avanzar"}},
    {"MOVE BACK", {u"Reculer", u"Rückwärts bewegen", u"Indietro", u"Retroceder"}},
    {"STRAFE LEFT", {u"Pas latéral à gauche", u"Seitwärts nach links", u"Spostamento laterale a sinistra", u"Desplazamiento lateral a la izquierda"}},
    {"STRAFE RIGHT", {u"Pas latéral à droite", u"Seitwärts nach rechts", u"Spostamento laterale a destra", u"Desplazamiento lateral a la derecha"}},
    {"WALK", {u"Marcher", u"Gehen", u"Cammina", u"Caminar"}},
    {"CROUCH", {u"S'accroupir", u"Ducken", u"Chinati", u"Agacharse"}},
    {"FIRE", {u"Tirer", u"Feuern", u"Fuoco", u"Disparar"}},
    {"AIM", {u"Viser", u"Zielen", u"Mira", u"Apuntar"}},
    {"MELEE", {u"Corps à corps", u"Nahkampf", u"Corpo a corpo", u"Cuerpo a cuerpo"}},
    {"RELOAD", {u"Recharger", u"Nachladen", u"Ricarica", u"Recargar"}},
    {"INTERACT", {u"Action", u"Aktion", u"Azione", u"Acción"}},
    {"THROW GRENADE", {u"Lancer une grenade", u"Granate werfen", u"Lancia granata", u"Lanzar granada"}},
    {"CHANGE WEAPON UP", {u"Arme suivante", u"Nächste Waffe", u"Arma successiva", u"Arma siguiente"}},
    {"CHANGE WEAPON DOWN", {u"Arme précédente", u"Vorige Waffe", u"Arma precedente", u"Arma anterior"}},
    {"TOGGLE SUPPRESSOR", {u"Mettre / retirer le silencieux", u"Schalldämpfer an / ab", u"Monta / smonta silenziatore", u"Poner / quitar silenciador"}},
    {"FIRING MODE / SCOPE ZOOM", {u"Mode de tir / zoom de la lunette", u"Feuermodus / Zielfernrohr-Zoom", u"Modalità di fuoco / Zoom mirino", u"Modo de disparo / Zoom de la mira"}},
    {"HEALTH PACK", {u"Trousse de soins", u"Medipack", u"Kit medico", u"Botiquín"}},
    {"NEXT MUSIC TRACK", {u"Morceau suivant", u"Nächster Musiktitel", u"Brano successivo", u"Siguiente pista de música"}},
    {"OBJECTIVES", {u"Objectifs", u"Ziele", u"Obiettivi", u"Objetivos"}},
    {"PAUSE MENU", {u"Menu pause", u"Pausenmenü", u"Menu di pausa", u"Menú de pausa"}},
    {"TOGGLE HUD", {u"Afficher / masquer l'interface", u"HUD ein / aus", u"Mostra / nascondi HUD", u"Mostrar / ocultar HUD"}},
    {"SETTINGS PANEL", {u"Panneau des paramètres", u"Einstellungsmenü", u"Pannello impostazioni", u"Panel de configuración"}},
    {"LOOK UP", {u"Regarder en haut", u"Nach oben sehen", u"Guarda in alto", u"Mirar arriba"}},
    {"LOOK DOWN", {u"Regarder en bas", u"Nach unten sehen", u"Guarda in basso", u"Mirar abajo"}},
    {"LOOK LEFT", {u"Regarder à gauche", u"Nach links sehen", u"Guarda a sinistra", u"Mirar a la izquierda"}},
    {"LOOK RIGHT", {u"Regarder à droite", u"Nach rechts sehen", u"Guarda a destra", u"Mirar a la derecha"}},

    // a hint's "PRESS (A) :" with the key in place of the button
    {"PRESS", {u"Appuyez sur", u"Drücke", u"Premi", u"Pulsa"}},

    // the F10 panel's own
    {"SETTINGS", {u"Paramètres", u"Einstellungen", u"Impostazioni", u"Configuración"}},
    {"BACK", {u"Retour", u"Zurück", u"Indietro", u"Atrás"}},
    {"DEFAULTS", {u"Par défaut", u"Standard", u"Predefiniti", u"Por defecto"}},
    {"APPLY", {u"Appliquer", u"Übernehmen", u"Applica", u"Aplicar"}},
    {"MOUSE", {u"Souris", u"Maus", u"Mouse", u"Ratón"}},
    {"KEYBOARD", {u"Clavier", u"Tastatur", u"Tastiera", u"Teclado"}},
    {"Press a key or mouse button to bind, Escape cancels", {u"Appuyez sur une touche ou un bouton de souris, Échap pour annuler", u"Taste oder Maustaste drücken, Escape bricht ab", u"Premi un tasto o un pulsante del mouse, Esc per annullare", u"Pulsa una tecla o un botón del ratón, Escape para cancelar"}},
    {"Right click or Delete clears the key", {u"Clic droit ou Suppr pour effacer la touche", u"Rechtsklick oder Entf löscht die Taste", u"Clic destro o Canc per cancellare il tasto", u"Clic derecho o Supr para borrar la tecla"}},
};

bool Same(std::string_view a, std::string_view b) {
    auto upper = [](char c) { return char(std::toupper(uint8_t(c))); };
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [&](char x, char y) {
               return upper(x) == upper(y);
           });
}

bool WordChar(char c) { return std::isalnum(uint8_t(c)) != 0; }

// the language the game booted in, -1 for English
int Language() {
    static const int language = [] {
        if (!game::HasLanguages()) return -1;
        auto at = std::find(std::begin(game::kLanguages), std::end(game::kLanguages), game::BootLanguage());
        return at == std::end(game::kLanguages) ? -1 : int(at - std::begin(game::kLanguages)) - 1;
    }();
    return language;
}

const char16_t* Translation(std::string_view english) {
    for (const Entry& e : kEntries)
        if (Same(e.english, english)) return e.text[Language()].data();
    return nullptr;
}

// the longest phrase with a translation from text[at], at a word start; end set past it
const char16_t* PhraseAt(std::string_view text, size_t at, size_t& end) {
    if (at && WordChar(text[at - 1])) return nullptr;
    for (end = text.size(); end > at; end--) {
        if (end < text.size() && WordChar(text[end])) continue;
        if (const char16_t* found = Translation(text.substr(at, end - at))) return found;
    }
    return nullptr;
}

// latin 1 lower case to upper; 0xF7 is the division sign
char16_t Upper(char16_t c) {
    bool lower = (c >= u'a' && c <= u'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7);
    return lower ? char16_t(c - 0x20) : c;
}

void AppendUtf8(std::string& out, char16_t c) {
    if (c < 0x80) {
        out += char(c);
    } else if (c < 0x800) {
        out += char(0xC0 | c >> 6);
        out += char(0x80 | (c & 0x3F));
    } else {
        out += char(0xE0 | c >> 12);
        out += char(0x80 | ((c >> 6) & 0x3F));
        out += char(0x80 | (c & 0x3F));
    }
}

}  // namespace

void app::SetInterfaceLanguage(bool portuguese) {
    interface_language.store(portuguese ? 1 : 0, std::memory_order_relaxed);
}

std::string app::Ui(std::string_view text, bool caps) {
    const int selected = interface_language.load(std::memory_order_relaxed);
    if (selected == 0) return std::string(text);
    if (selected == 1) {
        for (const auto& entry : kModPortuguese) if (Same(entry.english, text)) {
            std::string out;
            for (char16_t c : entry.portuguese) AppendUtf8(out, caps ? Upper(c) : c);
            return out;
        }
        return std::string(text); // untranslated mod copy falls back to English
    }
    if (Language() < 0) return std::string(text);
    // the panel's thread and the game's
    static std::mutex lock;
    static std::map<std::string, std::string> cache;
    std::lock_guard guard(lock);
    std::string key = std::string(text) + (caps ? "\1" : "\2");
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    std::string out;
    size_t i = 0;
    while (i < text.size()) {
        size_t end = 0;
        const char16_t* found = PhraseAt(text, i, end);
        if (!found) {
            out += text[i++];
            continue;
        }
        for (; *found; found++) AppendUtf8(out, caps ? Upper(*found) : *found);
        i = end;
    }
    return cache[key] = out;
}
