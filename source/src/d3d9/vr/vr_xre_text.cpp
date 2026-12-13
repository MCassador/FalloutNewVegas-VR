#include "vr_xre_text.h"

#include "vr_game_memory.h"
#include "vr_nvcoop_bridge.h"

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>

namespace dxvk {

  namespace {

    // 08/11 (user: "all of its settings in Portuguese"): the XRE's menus are its script's message boxes. Its plugin stays as it is
    // (its readme forbids changing it): the texts are changed on their way to the game's only queue of message boxes, as they are shown.
    // Only boxes of its own are touched: its menus' titles start with dashes, its messages are matched whole
    constexpr uintptr_t QueueMessageAddress = 0x007A8E60;
    // push ebp; mov ebp, esp; push -1: whole instructions, moved to the trampoline
    constexpr uint8_t Prologue[5] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };

    struct Pair {
      const char* from;
      const char* to;
    };

    // 09/11 (user: "remove the old messages"): those of its start, told apart by how their text or title starts: never shown, answered from vr_aircraft.cpp
    constexpr const char* SkippedMessages[] = {
      "XRE SMART ARMS LOADED", "Welcome to Ermeso's", "A set of SMART ARMS",
      "ATTENTION: NO WALL REMOVER", "XRE detected the Invisible Wall Remover",
      "STUTTER REMOVER NOT LOADED", "XRE did not detect the NV Stutter Remover",
      "IMPORTANT!!", "Instructions and service platform", "Anti-aliasing has a stong effect",
    };
    constexpr const char* SkippedNvseMessages[] = {
      "NVSE NOT LOADED", "XRocketEngine requires NVSE", "XRocketEngine detected an old NVSE",
    };

    // The main menu's title says who made what: the VR of it, and who made the rest
    constexpr const char* MenuCredit = "\n\nVR por MCassador\nVoo, armas e HUD: XRE, de Ermeso\nFundo da cabine: Chocbar98";

    bool g_skipped = false;
    bool g_skippedNvse = false;

    bool startsWithAny(const char* text, const char* const* list, size_t count) {
      for (size_t i = 0; i < count; i++) {
        if (text && std::strncmp(text, list[i], std::strlen(list[i])) == 0)
          return true;
      }

      return false;
    }

    // The whole of a box's text or title
    constexpr Pair WholeTexts[] = {
      { "Exit and re-enter the Vertibird for the change to take effect.", "Saia e entre de novo no Vertibird para a mudança valer." },
      { "XRE VERTIBIRD HUD BRIGHTNESS", "BRILHO DO HUD DO VERTIBIRD" },
      { "Press the new key", "Aperte a nova tecla" },
      { "Key is already assigned to a Vertibird command", "Esta tecla já está em uso em um comando do Vertibird" },
      { "Anti-aliasing has a stong effect on the Vertibird HUD's light emission, you should select whether you are running the game with AA on or off. You can do this again later from the vertibird menu. If your HUD/nightvision is too bright or too dim, you need to select the other option.",
        "O anti-aliasing muda muito o brilho do HUD do Vertibird. Escolha se o jogo está com AA ligado ou desligado. Dá para mudar depois no menu do Vertibird. Se o HUD ou a visão noturna ficar claro ou escuro demais, escolha a outra opção." },
      { "No information available.", "Sem informações." },
      { "WEAPON INFORMATION", "INFORMAÇÕES DA ARMA" },
      { "Instructions and service platform locations have been added to your notes.", "As instruções e os locais das plataformas de serviço foram adicionados às suas notas." },
    };

    // Inside the text of one of its menus, the longer first
    constexpr Pair MenuTexts[] = {
      { "XRE DEBUG MESSAGE", "MENSAGEM DE DEPURAÇÃO DO XRE" },
      { "Error detected! Code", "Erro detectado! Código" },
      { "Please include this code in your bug report.", "Inclua este código ao relatar o problema." },
      { "XRE VERTIBIRD MAIN MENU", "VERTIBIRD VR" },
      { "XRE VERTIBIRD KEY CONFIG", "TECLAS DO VERTIBIRD" },
      { "SYSTEM SETTINGS", "CONFIGURAÇÕES DO SISTEMA" },
      { "GAME SETTINGS", "CONFIGURAÇÕES DE JOGO" },
      { "CONTROL SENSITIVITY", "SENSIBILIDADE DO CONTROLE" },
      { "WEAPONS LOADOUT", "ARMAS INSTALADAS" },
      { "FLIGHT STATISTICS", "ESTATÍSTICAS DE VOO" },
      { "CONTROLS", "CONTROLES" },
      { "VERTIBIRD ARMORY", "ARSENAL DO VERTIBIRD" },
      { "INSTALLED WEAPON SYSTEMS", "SISTEMAS DE ARMAS INSTALADOS" },
      { "AVAILABLE WEAPON SYSTEMS", "SISTEMAS DE ARMAS DISPONÍVEIS" },
      { "XRE-V STORE", "LOJA DO VERTIBIRD" },
      { "INSTALLED UPGRADES", "MELHORIAS INSTALADAS" },
      { "ARMOR STRENGTH", "RESISTÊNCIA DA BLINDAGEM" },
      { "FUEL CAPACITY", "CAPACIDADE DE COMBUSTÍVEL" },
      { "AMMO CAPACITY", "CAPACIDADE DE MUNIÇÃO" },
      { "WEAPON SLOTS", "ESPAÇOS PARA ARMAS" },
      { "Flight Time", "Tempo de voo" },
      { "Distance Travelled", "Distância percorrida" },
      { " miles)", " milhas)" },
      { "Altitude Reached", "Altitude máxima" },
      { " meter (", " metros (" },
      { " feet)", " pés)" },
      { "No. Collisions", "Colisões" },
      { "Times Landed", "Pousos" },
      { "Fuel Tanked", "Combustível abastecido" },
      { " liter", " litros" },
      { "Casualties", "Mortes" },
      { " People", " pessoas" },
      { " Creatures", " criaturas" },
      { "Shots Fired", "Tiros disparados" },
      { "Enemy Shots Taken", "Tiros inimigos recebidos" },
      { "Enemy Damage Taken", "Dano inimigo recebido" },
      { "2000W Searchlight", "Holofote de 2000 W" },
      { "5000W Searchlight", "Holofote de 5000 W" },
      { "Advanced Radiation Shielding", "Blindagem avançada contra radiação" },
      { "High Performance Engine Parts", "Peças de motor de alto desempenho" },
      { "Integrated Hud Nightvision", "Visão noturna integrada ao HUD" },
      { "Mark1 Boosters", "Propulsores Mark1" },
      { "Mark2 Boosters", "Propulsores Mark2" },
      { "No upgrades installed.", "Nenhuma melhoria instalada." },
      { "Radiation Shielding", "Blindagem contra radiação" },
    };

    // A button's whole text
    constexpr Pair WholeButtons[] = {
      { "BACK", "VOLTAR" },
      { "CLOSE", "FECHAR" },
      { "NEXT PAGE", "PRÓXIMA PÁGINA" },
      { "CANCEL", "CANCELAR" },
      { "OK", "OK" },
      { "TURN OFF DEBUG MODE", "DESLIGAR MODO DE DEPURAÇÃO" },
      { "System Settings", "Configurações do sistema" },
      { "Game Settings", "Configurações de jogo" },
      { "Controls", "Controles" },
      { "View Weapons Loadout", "Ver armas instaladas" },
      { "View Flight Statistics", "Ver estatísticas de voo" },
      { "Key Bindings", "Teclas" },
      { "Ammunition", "Munição" },
      { "Weapon Systems", "Sistemas de armas" },
      { "Upgrades", "Melhorias" },
      { "View Upgrades", "Ver melhorias" },
    };

    // What a button's name is, before its ": "
    constexpr Pair ButtonNames[] = {
      { "HUD Brightness", "Brilho do HUD" },
      { "HUD Units", "Unidades do HUD" },
      { "Collision Sensitivity", "Sensibilidade a colisões" },
      { "NPC Combat Response", "Reação de NPCs em combate" },
      { "Follower Distance", "Distância dos companheiros" },
      { "Nellis Artilleries", "Artilharia de Nellis" },
      { "Debug Mode", "Modo de depuração" },
      { "Take Companions", "Levar companheiros" },
      { "Damage", "Dano" },
      { "Fuel Consumption", "Consumo de combustível" },
      { "Store Prices", "Preços da loja" },
      { "Fuel and Repairs Cost", "Custo de combustível e reparos" },
      { "Kills XP Gain", "XP por abates" },
      { "Flight Physics Version", "Versão da física de voo" },
      { "Weapon Hotkey Row", "Atalhos de armas nos números" },
      { "Analog Control", "Controle analógico" },
      { "Device Type", "Tipo de dispositivo" },
      { "Frame Clamping", "Limite por quadro" },
      { "Sensitivity", "Sensibilidade" },
      { "Tilt Up", "Inclinar para cima" },
      { "Tilt Down", "Inclinar para baixo" },
      { "Turn Left", "Virar à esquerda" },
      { "Turn Right", "Virar à direita" },
      { "Left Thrust", "Empuxo à esquerda" },
      { "Right Thrust", "Empuxo à direita" },
      { "Climb", "Subir" },
      { "Drop", "Descer" },
      { "Throttle Up", "Acelerar" },
      { "Throttle Down", "Desacelerar" },
      { "Fire Weapon", "Atirar" },
      { "Cycle Weapons", "Trocar de arma" },
      { "Zoom View", "Zoom" },
      { "Toggle Freelook", "Olhar livre" },
      { "Toggle Hud Nightvision", "Visão noturna do HUD" },
      { "Toggle Searchlight", "Holofote" },
      { "Drop Passenger", "Desembarcar passageiro" },
      { "Boosters", "Propulsores" },
      { "Exit Vertibird", "Sair do Vertibird" },
      { "Open Menu", "Abrir o menu" },
    };

    // What it says after the ": "
    constexpr Pair ButtonValues[] = {
      { "HIGH", "ALTO" }, { "MEDIUM", "MÉDIO" }, { "LOW", "BAIXO" }, { "NORMAL", "NORMAL" },
      { "METRIC", "MÉTRICO" }, { "IMPERIAL", "IMPERIAL" }, { "REDUCED", "REDUZIDA" }, { "INCREASED", "AUMENTADA" },
      { "ENABLED", "LIGADO" }, { "DISABLED", "DESLIGADO" }, { "ON", "LIGADO" }, { "OFF", "DESLIGADO" },
      { "YES", "SIM" }, { "NO", "NÃO" }, { "FREE", "GRÁTIS" },
      { "MOUSE", "MOUSE" }, { "JOYSTICK (incomplete)", "JOYSTICK (incompleto)" },
    };

    using QueueFn = bool (__cdecl*)(const char*, const char*, const char*, const char*, int, int, int, const char*, const char***, int, int, int, float, float, float);

    QueueFn  g_original = nullptr;
    uint32_t g_translated = 0;
    uint32_t g_notTranslatedLogs = 0;

    // The game's fonts are in Windows-1252: only Latin letters are written above, two bytes in this file
    std::string toGameText(const char* utf8) {
      std::string out;

      for (const char* c = utf8; *c; c++) {
        auto byte = uint8_t(*c);

        if (byte == 0xC3 && c[1]) {
          out.push_back(char(0x40 + uint8_t(c[1])));
          c++;
        } else {
          out.push_back(*c);
        }
      }

      return out;
    }

    // The box may keep what it is given until it is shown
    const char* keep(const std::string& text) {
      static std::string kept[64];
      static uint32_t next = 0;
      std::string& slot = kept[next++ % 64];
      slot = text;
      return slot.c_str();
    }

    size_t trimmedEnd(const std::string& text) {
      size_t end = text.size();

      while (end > 0 && (text[end - 1] == '\n' || text[end - 1] == '\r' || text[end - 1] == ' '))
        end--;

      return end;
    }

    bool translateWhole(std::string& text) {
      size_t end = trimmedEnd(text);
      std::string body = text.substr(0, end);

      for (const Pair& pair : WholeTexts) {
        if (body == pair.from) {
          text = toGameText(pair.to) + text.substr(end);
          return true;
        }
      }

      return false;
    }

    bool translateMenuText(std::string& text) {
      bool changed = false;

      for (const Pair& pair : MenuTexts) {
        size_t length = std::strlen(pair.from);
        size_t at = 0;

        while ((at = text.find(pair.from, at)) != std::string::npos) {
          std::string to = toGameText(pair.to);
          text.replace(at, length, to);
          at += to.size();
          changed = true;
        }
      }

      return changed;
    }

    bool translateButton(std::string& text) {
      size_t end = trimmedEnd(text);
      std::string tail = text.substr(end);
      std::string body = text.substr(0, end);

      for (const Pair& pair : WholeButtons) {
        if (body == pair.from) {
          text = toGameText(pair.to) + tail;
          return true;
        }
      }

      size_t colon = body.find(':');

      if (colon == std::string::npos)
        return false;

      std::string name = body.substr(0, colon);
      std::string rest = body.substr(colon);
      bool changed = false;

      for (const Pair& pair : ButtonNames) {
        if (name == pair.from) {
          name = toGameText(pair.to);
          changed = true;
          break;
        }
      }

      // Its keys' names stay, its values are the words it set
      size_t value = rest.find_first_not_of(": ");

      if (value != std::string::npos) {
        std::string word = rest.substr(value);

        for (const Pair& pair : ButtonValues) {
          if (word == pair.from) {
            rest = rest.substr(0, value) + toGameText(pair.to);
            changed = true;
            break;
          }
        }
      }

      if (changed)
        text = name + rest + tail;

      return changed;
    }

    bool startsAsMenu(const char* text) {
      return text && std::strncmp(text, "---", 3) == 0;
    }

    bool isText(const char* text) {
      return text && VrGameMemory::readable(reinterpret_cast<uintptr_t>(text), 1) && *text;
    }

    void noteNotTranslated(const std::string& text) {
      if (g_notTranslatedLogs >= 40)
        return;

      // Its numbers and its weapons' names are as they should be
      if (text.find_first_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") == std::string::npos || text[0] == '[')
        return;

      g_notTranslatedLogs++;
      Logger::info(str::format("VR: Aircraft: the XRE's menu: a text not in the table: ", text));
    }

    // 16/11 (user, online PvP: "no messages at all": the reputation's "Hated", the co-op teleporter's box): while a PvP
    // session runs (vr_net) no message box is shown; taken as shown (the script asking just never gets a button)
    std::atomic<bool>     g_dropBoxes { false };
    std::atomic<uint32_t> g_droppedBoxes { 0 };

    bool __cdecl __attribute__((noinline)) queueMessageHook(const char* a, const char* b, const char* c, const char* d, int count, int hasButtons, int type,
                                                            const char* first, const char*** arguments, int pause, int tile, int callback, float time, float alpha, float flags) {
      bool aText = isText(a), bText = isText(b);

      if (g_dropBoxes.load()) {
        // 17/11 (logs-1611 hordas L1852-1891: after FECHAR SALA, at the main menu, its "Loading downloadable content" box was
        // dropped 40+ times: the main menu waited for it, no option could be chosen): only while NVCoop says a PvP session
        // runs (loading the character .. leaving); otherwise the drop is ended here, and the box shown
        VrNvcoopPvpStatus pvp;
        bool live = vrNvcoopGetPvpStatus(pvp) && pvp.phase >= VrNvcoopPvpLoadingCharacter && pvp.phase <= VrNvcoopPvpLeaving;
        bool menuText = (aText && std::strstr(a, "downloadable content")) || (bText && std::strstr(b, "downloadable content"));
        if (!live || menuText) {
          if (!live && g_dropBoxes.exchange(false))
            Logger::info(str::format("VR: PvP: message boxes shown again: no PvP session now (", g_droppedBoxes.exchange(0), " dropped); this one shown: ",
              aText ? a : "", bText ? " | " : "", bText ? b : ""));
        } else {
          if (g_droppedBoxes++ < 40)
            Logger::info(str::format("VR: PvP: message box dropped: ", aText ? a : "", aText && bText ? " | " : "", bText ? b : ""));
          return true;
        }
      }
      bool menu = (aText && startsAsMenu(a)) || (bText && startsAsMenu(b));
      bool whole = false;

      // Its own report of a script that stopped halfway: the code tells where; for the log, not to be answered in the air
      for (const char* text : { aText ? a : nullptr, bText ? b : nullptr }) {
        if (text && std::strstr(text, "Error detected")) {
          Logger::warn(str::format("VR: Aircraft: the XRE says: ", text));
          return true;
        }
      }

      for (const char* text : { aText ? a : nullptr, bText ? b : nullptr }) {
        bool nvse = startsWithAny(text, SkippedNvseMessages, std::size(SkippedNvseMessages));

        if (nvse || startsWithAny(text, SkippedMessages, std::size(SkippedMessages))) {
          g_skipped = true;
          g_skippedNvse = g_skippedNvse || nvse;
          Logger::info(str::format("VR: Aircraft: a message of its start not shown: ", text));
          return true;
        }
      }

      const char* newA = a;
      const char* newB = b;

      for (uint32_t i = 0; i < 2; i++) {
        if (!(i ? bText : aText))
          continue;

        std::string text = i ? b : a;
        bool changed = translateWhole(text);
        whole = whole || changed;

        if (!changed && menu) {
          bool mainMenu = text.find("XRE VERTIBIRD MAIN MENU") != std::string::npos;
          changed = translateMenuText(text);

          if (mainMenu)
            text += MenuCredit;
        }

        if (changed)
          (i ? newB : newA) = keep(text);
      }

      if (menu && isText(first)) {
        std::string text = first;

        if (translateButton(text))
          first = keep(text);
        else
          noteNotTranslated(text);
      }

      // The other buttons are on the caller's stack, the box reads them from there
      if (menu && arguments && VrGameMemory::readable(reinterpret_cast<uintptr_t>(arguments), sizeof(void*))) {
        const char** list = *arguments;

        for (uint32_t i = 0; list && i < 16 && VrGameMemory::readable(reinterpret_cast<uintptr_t>(list + i), sizeof(void*)) && list[i]; i++) {
          if (!isText(list[i]))
            continue;

          std::string text = list[i];

          if (translateButton(text))
            list[i] = keep(text);
          else
            noteNotTranslated(text);
        }
      }

      if ((menu || whole) && g_translated++ == 0)
        Logger::info("VR: Aircraft: the XRE's menus are shown in Portuguese");

      return g_original(newA, newB, c, d, count, hasButtons, type, first, arguments, pause, tile, callback, time, alpha, flags);
    }

  }


  void vrSetDropMessageBoxes(bool drop) {
    vrInstallXreMenuText();
    if (g_dropBoxes.exchange(drop) != drop)
      Logger::info(drop ? "VR: PvP: the game's message boxes are dropped while in PvP"
                        : str::format("VR: PvP: message boxes shown again (", g_droppedBoxes.exchange(0), " dropped)"));
  }


  bool vrXreTakeSkippedMessage(bool& nvse) {
    bool skipped = g_skipped;
    nvse = g_skippedNvse;
    g_skipped = false;
    g_skippedNvse = false;
    return skipped;
  }


  void vrInstallXreMenuText() {
    static bool tried = false;

    if (tried)
      return;

    tried = true;

    if (!VrGameMemory::matchesExact(QueueMessageAddress, Prologue, sizeof(Prologue))) {
      Logger::warn("VR: Aircraft: the game's message boxes start in another way, the XRE's menus stay in English");
      return;
    }

    auto* trampoline = static_cast<uint8_t*>(VirtualAlloc(nullptr, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    DWORD protection = 0;

    if (!trampoline || !VirtualProtect(reinterpret_cast<void*>(QueueMessageAddress), sizeof(Prologue), PAGE_EXECUTE_READWRITE, &protection)) {
      Logger::warn("VR: Aircraft: the game's message boxes could not be reached, the XRE's menus stay in English");
      return;
    }

    std::memcpy(trampoline, Prologue, sizeof(Prologue));
    trampoline[5] = 0xE9;
    int32_t back = int32_t(QueueMessageAddress + sizeof(Prologue) - (reinterpret_cast<uintptr_t>(trampoline) + 10));
    std::memcpy(trampoline + 6, &back, 4);
    FlushInstructionCache(GetCurrentProcess(), trampoline, 16);
    g_original = reinterpret_cast<QueueFn>(trampoline);

    uint8_t jump[5] = { 0xE9 };
    int32_t to = int32_t(reinterpret_cast<uintptr_t>(&queueMessageHook) - (QueueMessageAddress + 5));
    std::memcpy(jump + 1, &to, 4);
    std::memcpy(reinterpret_cast<void*>(QueueMessageAddress), jump, sizeof(jump));
    VirtualProtect(reinterpret_cast<void*>(QueueMessageAddress), sizeof(Prologue), protection, &protection);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(QueueMessageAddress), sizeof(Prologue));
    Logger::info("VR: Aircraft: the game's message boxes are read for the XRE's menus");
  }

}
