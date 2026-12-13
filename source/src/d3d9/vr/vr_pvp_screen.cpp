#include <algorithm>
#include <cmath>
#include <cstring>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_pvp_screen.h"
#include "vr_pvp_profile.h"
#include "vr_pvp_feedback.h"
#include "vr_math.h"
#include "vr_module_path.h"
#include "vr_voice.h"
#include "vr_game_memory.h"
#include "vr_game_addresses.h"
#include "vr_options_menu.h"

namespace dxvk {

  namespace {

    // A terminal screen, 16:9, in front of the head (as the co-op rooms' screen)
    constexpr uint32_t Width  = 1600;
    constexpr uint32_t Height = 900;
    constexpr float    PanelWidth = 1.75f;
    constexpr float    Ahead      = 1.25f;
    constexpr float    Below      = 0.05f;
    constexpr float    MaxPitch   = 1.05f;

    // The scoreboard: smaller, a little nearer
    constexpr uint32_t BoardWidth  = 1400;
    constexpr uint32_t BoardHeight = 800;
    constexpr float    BoardPanelWidth = 1.3f;
    constexpr float    BoardAhead = 1.1f;

    // The layout's bands (pixels); every button below comes from layout(), drawn and hit from the same table
    constexpr float Left = 120.0f, Right = 1480.0f;
    constexpr float ContentTop = 150.0f;
    constexpr float ActionTop = 752.0f, ActionBottom = 826.0f;
    constexpr float StatusY = 862.0f;

    constexpr int32_t CloseTarget = 1;
    constexpr int32_t RefreshTarget = 10, CreateTarget = 11, JoinTarget = 12;
    constexpr int32_t BackTarget = 20, CreateGoTarget = 21, ModeTarget = 22, ArenaTarget = 23,
                      BotsMinus = 24, BotsPlus = 25, TimeMinus = 26, TimePlus = 27, ScoreMinus = 28, ScorePlus = 29,
                      MaxMinus = 30, MaxPlus = 31, DifficultyTarget = 32;
    constexpr int32_t ClassTarget0 = 40, TeamTarget = 43, ReadyTarget = 44, StartTarget = 45, RetryTarget = 46,
                      CancelTarget = 47, RematchTarget = 48, LeaveTarget = 49, BackToLobbyTarget = 50;
    constexpr int32_t ModTargets = 450;    // 17/11 ACESSÓRIOS: +0..2 the equipped weapon's mod slots
    constexpr int32_t VoteTargets = 440;   // 16/11 map vote: +0 The Tops, +1 Ultra-Luxe, +2 The Strip
    // 17/11 (user: the vote buttons sat on the title line over ENCERRADA and the LEGIAO header): the end screen in bands under
    // the scoreboard (it ends at 550): the result 562, the MVP 590, the medals 604-646, the vote 656-712, the next step 732
    constexpr float VoteTop = 656.0f, VoteBottom = 712.0f, VoteLeft = 440.0f, VoteGap = 20.0f;
    constexpr float VoteWidth = (1480.0f - VoteLeft - 2.0f * VoteGap) / 3.0f;
    constexpr int32_t NameTarget = 13;
    constexpr int32_t JoinNcrTarget = 70, JoinLegionTarget = 71, LateSpawnTarget = 72;
    // 16/11 (MODWVR's scoreboard): MIC, and per human MUTE (anyone) and KICK (the host, twice)
    constexpr int32_t MicTarget = 51, ArsenalTarget = 52, ArsenalBackTarget = 53, ArsenalWeaponTarget0 = 54,
                      MuteTargets = 300, KickTargets = 320;
    constexpr float   RosterTop = 230.0f, RosterRow = 40.0f, RosterActions = 150.0f;
    constexpr uint32_t RosterRows = 8;
    // The HUD: a strip above the view
    constexpr uint32_t HudWidth = 1000, HudHeight = 230;
    constexpr float    HudPanelWidth = 0.55f;
    constexpr int32_t ShiftTarget = 60, SpaceTarget = 61, EraseTarget = 62, PasteTarget = 63, NameOkTarget = 64, NameCancelTarget = 65;
    constexpr int32_t KeyTargets = 200;
    constexpr int32_t RowTargets = 100;
    // 16/11 (arsenal test): the rooms are 100..199 only; ">= 100" took the keys (200), VOZ/KICK (300/320) and the
    // arsenal's cards/tabs (400..421) for room rows: pressed as a missing room, drawn without their outline
    constexpr bool isRoomRow(int32_t target) { return target >= RowTargets && target < RowTargets + 100; }
    // 16/11: the arsenal's loadout screen: up to 6 cards a class (3 x 2), its tabs
    constexpr int32_t  CardTargets = 400, PistolCardTargets = 410, ArsenalTabPrimary = 420, ArsenalTabPistol = 421;
    // 16/11 (ESPECIAIS): the third tab, its BT / Vertibird cards (target = SpecialCardTargets + kind - 1)
    constexpr int32_t  ArsenalTabSpecial = 422, SpecialCardTargets = 430;
    constexpr uint32_t ArsenalCards = 10;   // 17/11: 10 primaries a class (5 to a row), the pistols 6 (3 to a row)
    // 17/11: cards 205 tall (were 240) to leave the ACESSÓRIOS row under them (680-735)
    constexpr float    CardsLeft = 560.0f, CardsTop = 230.0f, CardWidth = 290.0f, CardHeight = 205.0f, CardGap = 25.0f;
    constexpr float    ModRowTop = 680.0f, ModRowBottom = 735.0f, ModRowLeft = CardsLeft + 270.0f, ModWidth = 210.0f, ModGap = 10.0f;
    // The name's keyboard: the co-op chat's keys (4 rows of 10, then SHIFT, SPACE, ERASE, PASTE, OK)
    constexpr float KeyLeft = 105.0f, KeyWidth = 130.0f, KeyGap = 10.0f;
    constexpr float KeyTop = 240.0f, KeyHeight = 90.0f, KeyRowGap = 10.0f;
    constexpr float BottomTop = 642.0f, BottomBottom = 722.0f;
    const char* const KeyRows[4] = { "1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm_.!" };
    constexpr uint32_t NameMostLetters = 20;
    constexpr float RoomsTop = 245.0f, RoomHeaderY = 222.0f;
    constexpr uint32_t MostRooms = 8;

    const VrColour Amber = { 1.0f, 0.714f, 0.259f, 1.0f };
    const VrColour Dim   = { 1.0f, 0.714f, 0.259f, 0.55f };
    const VrColour Faint = { 1.0f, 0.714f, 0.259f, 0.30f };
    const VrColour Black = { 0.0f, 0.0f, 0.0f, 1.0f };
    const VrColour Lit   = { 0.20f, 0.143f, 0.052f, 1.0f };
    const VrColour Red   = { 1.0f, 0.35f, 0.25f, 1.0f };

    const uint16_t TimeChoices[] = { 300, 600, 900, 1200, 1800 };
    const uint16_t TdmScores[] = { 25, 50, 75, 100, 150, 200 };
    const uint16_t FfaScores[] = { 10, 20, 30, 40, 50 };
    const uint16_t KothScores[] = { 60, 90, 120, 180, 240, 300 };   // 16/11: seconds of sole control of the zone

    bool english() {
      return vrOptionsMenuEnglish();
    }

    // UTF-8 in the panel font's code page (Windows-1252, the game's font); what it lacks as '?'
    std::string codePage(const std::string& text) {
      std::string out;
      const unsigned char* p = reinterpret_cast<const unsigned char*>(text.c_str());

      while (*p) {
        if (p[0] < 0x80) {
          out += char(*p++);
        } else if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
          uint32_t cp = ((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu);
          out += cp < 0x100 ? char(cp) : '?';
          p += 2;
        } else {
          p++;

          while ((*p & 0xC0) == 0x80)
            p++;

          out += '?';
        }
      }

      return out;
    }

    // Upper case in Windows-1252 too (the accented letters 0xE0..0xFE but 0xF7)
    std::string upper(std::string text) {
      for (char& c : text) {
        unsigned char u = static_cast<unsigned char>(c);
        if (u >= 'a' && u <= 'z')
          c = char(u - 'a' + 'A');
        else if (u >= 0xE0 && u <= 0xFE && u != 0xF7)
          c = char(u - 0x20);
      }
      return text;
    }

    std::string tr(const char* portuguese, const char* englishText) {
      return codePage(english() ? englishText : portuguese);
    }

    std::string modeName(VrMatchMode mode) {
      return mode == VrMatchMode::FreeForAll ? tr("TODOS CONTRA TODOS", "FREE FOR ALL")
           : mode == VrMatchMode::KingOfTheHill ? tr("REI DA COLINA (EQUIPES)", "KING OF THE HILL (TEAMS)")
           : mode == VrMatchMode::CaptureTheFlag ? tr("CAPTURAR A BANDEIRA", "CAPTURE THE FLAG")
           : mode == VrMatchMode::Elimination ? tr("ELIMINAÇÃO (SEM RENASCER)", "ELIMINATION (NO RESPAWN)")
           : mode == VrMatchMode::Horde ? tr("HORDAS (CO-OP)", "HORDE (CO-OP)")
           : mode == VrMatchMode::Juggernaut ? tr("JUGGERNAUT (BT CONTRA TODOS)", "JUGGERNAUT (BT VS ALL)") : tr("MATA-MATA EM EQUIPE", "TEAM DEATHMATCH");
    }

    // 17/11 (PVP-DESIGN.md 11): CRIAR PARTIDA's mode cycle, each mode only with the NVCoop API it needs
    VrMatchMode nextMode(VrMatchMode mode) {
      const VrMatchMode order[7] = { VrMatchMode::TeamDeathmatch, VrMatchMode::FreeForAll, VrMatchMode::KingOfTheHill, VrMatchMode::CaptureTheFlag,
                                     VrMatchMode::Elimination, VrMatchMode::Horde, VrMatchMode::Juggernaut };
      auto usable = [] (VrMatchMode m) {
        return m == VrMatchMode::KingOfTheHill ? vrNvcoopHasPvp21() : m == VrMatchMode::CaptureTheFlag ? vrNvcoopHasPvp24()
             : m == VrMatchMode::Elimination ? vrNvcoopHasPvp26() : m == VrMatchMode::Horde ? vrNvcoopHasPvp27()
             : m == VrMatchMode::Juggernaut ? vrNvcoopHasPvp28() : true;
      };
      uint32_t at = 0;
      for (uint32_t i = 0; i < 7; i++)
        if (order[i] == mode)
          at = i;
      for (uint32_t step = 1; step <= 7; step++)
        if (usable(order[(at + step) % 7]))
          return order[(at + step) % 7];
      return VrMatchMode::TeamDeathmatch;
    }

    std::string modeShort(uint32_t mode) {
      return mode == 2 ? std::string("FFA") : std::string("TDM");
    }

    std::string arenaName(VrMatchArena arena) {
      return arena == VrMatchArena::UltraLuxe ? "ULTRA-LUXE" : arena == VrMatchArena::Strip ? tr("THE STRIP (RUA)", "THE STRIP (STREET)") : "THE TOPS";
    }

    std::string className(VrMatchClass value) {
      switch (value) {
        case VrMatchClass::Shotgun: return tr("ESCOPETA", "SHOTGUN");
        case VrMatchClass::Sniper:  return tr("FRANCO-ATIRADOR", "SNIPER");
        default:                    return tr("ASSALTO", "ASSAULT");
      }
    }

    // 16/11: the PVP-DESIGN.md 8b catalog's names (same order as vrMatchWeaponOption / vrMatchPistolOption)
    std::string weaponName(VrMatchClass playerClass, uint8_t choice) {
      static const char* const Names[3][VrMatchWeaponOptions][2] = {
        {{"CARABINA DE ASSALTO", "ASSAULT CARBINE"}, {"FUZIL DE SERVIÇO", "SERVICE RIFLE"}, {"CARABINA DE ATIRADOR", "MARKSMAN CARBINE"},
         {"METRALHADORA LEVE", "LIGHT MACHINE GUN"}, {"RIFLE LASER", "LASER RIFLE"}, {"RIFLE DE PLASMA", "PLASMA RIFLE"},
         {"CARABINA TRAIL", "TRAIL CARBINE"}, {"LA PATRIOTA (ALL-AMERICAN)", "ALL-AMERICAN"}, {"RIFLE DO SOBREVIVENTE", "SURVIVALIST'S RIFLE"},
         {"BOZAR", "BOZAR"}},
        {{"ESPINGARDA DE CAÇA", "HUNTING SHOTGUN"}, {"ESCOPETA ANTIMOTIM", "RIOT SHOTGUN"}, {"ESPINGARDA DE UM CANO", "SINGLE SHOTGUN"},
         {"ESPINGARDA CARAVAN", "CARAVAN SHOTGUN"}, {"ESCOPETA DE CANO SERRADO", "SAWED-OFF SHOTGUN"}, {"ESPINGARDA DE ALAVANCA", "LEVER-ACTION SHOTGUN"},
         {"", ""}, {"", ""}, {"", ""}, {"", ""}},
        {{"RIFLE DE PRECISÃO", "SNIPER RIFLE"}, {"RIFLE VARMINT", "VARMINT RIFLE"}, {"RIFLE DE CAÇA", "HUNTING RIFLE"},
         {"RIFLE COWBOY REPEATER", "COWBOY REPEATER"}, {"BRUSH GUN", "BRUSH GUN"}, {"RIFLE ANTIMATERIAL", "ANTI-MATERIEL RIFLE"},
         {"RATSLAYER", "RATSLAYER"}, {"PACIENCIA", "PACIENCIA"}, {"RIFLE DE BATEDOR DA CAMPANHA GOBI", "GOBI CAMPAIGN SCOUT RIFLE"},
         {"RIFLE SILENCIADO COS DA CHRISTINE", "CHRISTINE'S COS SILENCER RIFLE"}},
      };
      if (playerClass > VrMatchClass::Sniper || choice >= VrMatchWeaponOptions)
        return "?";
      return tr(Names[uint8_t(playerClass)][choice][0], Names[uint8_t(playerClass)][choice][1]);
    }

    // 16/11 (ESPECIAIS): a special card's state for us: price, BLOQUEADA (kills x/n), EM USO por <name>, RECARGA n s, COMPRAR
    struct SpecialCard { bool buyable = false; bool mine = false; std::string state; };

    std::string specialUser(const VrMatchSnapshot& snapshot, const VrMatchPlayer& user) {
      VrNvcoopPanelInfo info = { };
      VrNvcoopPanelPlayer names[16] = { };
      uint32_t count = std::min(vrNvcoopGetPanel(info, names, 16), 16u);
      for (uint32_t n = 0; n < count; n++)
        if (names[n].id == user.id)
          return upper(codePage(names[n].name));
      return str::format(tr("JOGADOR ", "PLAYER "), uint32_t(user.id));
    }

    SpecialCard specialCard(const VrMatchSnapshot& snapshot, const VrMatchPlayer& me, uint8_t kind) {
      SpecialCard card;
      const VrMatchSpecialRule& rule = vrMatchSpecialRule(kind);
      const VrMatchPlayer* user = nullptr;
      for (uint32_t i = 0; i < snapshot.playerCount; ++i) {
        const VrMatchPlayer& other = snapshot.players[i];
        if (other.special == kind && &other != &me && other.id != me.id
            && (kind == VrMatchSpecialVertibird || (vrMatchTeamMode(snapshot.mode) && other.team == me.team)))
          user = &other;
      }
      uint32_t cooldown = kind == VrMatchSpecialBt ? (vrNetPvpSpecialCooldownMs() + 999) / 1000 : 0u;
      if (me.special == kind) {
        card.mine = true;
        card.state = tr("EM USO (VOCÊ)", "IN USE (YOU)");
      } else if (kind == VrMatchSpecialVertibird && snapshot.arena != VrMatchArena::Strip) {
        card.state = tr("SÓ NA RUA", "STREET ONLY");
      } else if (me.kills < rule.kills) {
        card.state = str::format(tr("BLOQUEADA (ABATES ", "LOCKED (KILLS "), me.kills, "/", rule.kills, ")");
      } else if (user) {
        card.state = str::format(tr("EM USO POR ", "IN USE BY "), specialUser(snapshot, *user));
      } else if (cooldown) {
        card.state = str::format(tr("RECARGA ", "COOLDOWN "), cooldown, " S");
      } else if (me.special) {
        card.state = tr("OUTRO ESPECIAL EM USO", "ANOTHER SPECIAL IN USE");
      } else if (me.credits < rule.price) {
        card.state = str::format(rule.price, tr(" CRÉDITOS (FALTAM ", " CREDITS (NEED "), rule.price - me.credits, ")");
      } else {
        card.buyable = snapshot.phase == VrMatchPhase::Active && !me.joining;
        card.state = str::format(tr("COMPRAR - ", "BUY - "), rule.price, tr(" CRÉDITOS", " CREDITS"));
      }
      return card;
    }

    std::string pistolName(uint8_t choice) {
      static const char* const Names[VrMatchPistolOptions][2] = {
        {"PISTOLA 9MM", "9MM PISTOL"}, {"PISTOLA 10MM", "10MM PISTOL"}, {"REVÓLVER .357 MAGNUM", ".357 MAGNUM REVOLVER"},
        {"PISTOLA LASER", "LASER PISTOL"}, {"REVÓLVER .44 MAGNUM", ".44 MAGNUM REVOLVER"}, {"REVÓLVER DE CAÇA", "HUNTING REVOLVER"},
      };
      return choice < VrMatchPistolOptions ? tr(Names[choice][0], Names[choice][1]) : std::string("?");
    }

    // The kit NVCoop gives each class (PVP-DESIGN-NVCOOP.md; stage 2 confirms it in game)
    std::string classKit(VrMatchClass value) {
      switch (value) {
        case VrMatchClass::Shotgun: return tr("KIT: ESPINGARDA DE CAÇA + PISTOLA; CURTA DISTÂNCIA", "KIT: HUNTING SHOTGUN + PISTOL; SHORT RANGE");
        case VrMatchClass::Sniper:  return tr("KIT: RIFLE DE PRECISÃO + PISTOLA; LONGA DISTÂNCIA", "KIT: SNIPER RIFLE + PISTOL; LONG RANGE");
        default:                    return tr("KIT: CARABINA DE ASSALTO + PISTOLA; MÉDIA DISTÂNCIA", "KIT: ASSAULT CARBINE + PISTOL; MID RANGE");
      }
    }

    std::string teamName(VrMatchTeam team) {
      // 16/11 (user: "LEGIO" on the HUD, "LEGION" on the room panel): one spelling the font draws, LEGIAO
      return team == VrMatchTeam::Legion ? tr("LEGIAO", "LEGION") : std::string("NCR");
    }

    std::string clock(uint32_t seconds) {
      return str::format(seconds / 60, ":", seconds % 60 < 10 ? "0" : "", seconds % 60);
    }

    std::string errorText(VrMatchError error) {
      switch (error) {
        case VrMatchError::ApiUnsupported: return tr("O NEW VEGAS CO-OP RECUSOU OS BOTS (VEJA NVCOOP.LOG).", "NEW VEGAS CO-OP REFUSED THE BOTS (SEE NVCOOP.LOG).");
        case VrMatchError::TravelTimeout:  return tr("TEMPO ESGOTADO: NEM TODOS CHEGARAM AO PONTO. TENTE DE NOVO OU CANCELE.", "TIMED OUT: NOT EVERYONE REACHED THEIR SPAWN. RETRY OR CANCEL.");
        case VrMatchError::SpawnFailed:    return tr("UM BOT FALHOU AO NASCER. TENTE DE NOVO OU CANCELE.", "A BOT FAILED TO SPAWN. RETRY OR CANCEL.");
        case VrMatchError::NotReady:       return tr("NEM TODOS ESTÃO PRONTOS.", "NOT EVERYONE IS READY.");
        default:                           return std::string();
      }
    }

    void outline(VrPaintList& list, float l, float t, float r, float b, float radius, float thick, const VrColour& line, const VrColour& inside) {
      list.fillRoundedRect(l, t, r, b, radius, line);
      list.fillRoundedRect(l + thick, t + thick, r - thick, b - thick, std::max(radius - thick, 0.0f), inside);
    }

    // One line of text from x (align 0), centred on x (1) or ending at x (2), its middle at cy, shrunk to fit maxWidth
    // 16/11 (user: the HUD showed "LEGIO"): a Windows-1252 accented letter the font has no glyph for, as its plain letter
    std::string foldMissing(const VrPaintFont& font, const std::string& text) {
      static const char Plain[64 + 1] =
        "AAAAAAACEEEEIIII" "DNOOOOOxOUUUUYTs"   // 0xC0-0xDF
        "aaaaaaaceeeeiiii" "dnooooo/ouuuuyty";  // 0xE0-0xFF
      std::string out = text;
      for (char& c : out) {
        unsigned char u = static_cast<unsigned char>(c);
        if (u >= 0xC0) {
          const VrGlyph& glyph = font.metrics.glyph(c);
          // 17/11 ("SUA PRECISO"): a glyph with an advance but no ink (width or height nought) is as missing
          if (glyph.width <= 0.0f || glyph.height <= 0.0f)
            c = Plain[u - 0xC0];
        }
      }
      return out;
    }

    void textAt(VrPaintList& list, const VrPaintFont& font, const std::string& shown, float x, float cy, float scale, float maxWidth,
                uint32_t align, const VrColour& colour) {
      std::string text = foldMissing(font, shown);
      float width = VrPaintList::measureText(font, text, 1.0f);

      if (width <= 0.0f)
        return;

      scale = std::min(scale, maxWidth / width);
      float capitals = font.metrics.glyph('A').ascent * scale;
      float left = align == 0 ? x : align == 1 ? x - 0.5f * width * scale : x - width * scale;
      list.drawText(font, text, left, cy + 0.5f * capitals, scale, colour);
    }

    template <size_t N>
    uint16_t step(const uint16_t (&choices)[N], uint16_t value, int direction) {
      size_t at = 0;
      for (size_t i = 0; i < N; i++)
        if (choices[i] <= value)
          at = i;
      if (direction > 0 && at + 1 < N)
        at++;
      else if (direction < 0 && at > 0)
        at--;
      return choices[at];
    }

    // The Windows clipboard's text as UTF-8 (the co-op chat's COLAR), line breaks and tabs as spaces
    std::string clipboardText() {
      std::string out;

      if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(nullptr))
        return out;

      HANDLE data = GetClipboardData(CF_UNICODETEXT);
      const wchar_t* text = data ? static_cast<const wchar_t*>(GlobalLock(data)) : nullptr;

      if (text) {
        size_t length = wcsnlen(text, 512);
        int bytes = WideCharToMultiByte(CP_UTF8, 0, text, int(length), nullptr, 0, nullptr, nullptr);

        if (bytes > 0) {
          out.resize(size_t(bytes));
          WideCharToMultiByte(CP_UTF8, 0, text, int(length), &out[0], bytes, nullptr, nullptr);
        }

        GlobalUnlock(data);
      }

      CloseClipboard();
      return out;
    }

    // A PvP name: printable letters (UTF-8 kept), no quotes or backslashes, single spaces, at most NameMostLetters
    std::string cleanName(const std::string& text) {
      std::string out;
      uint32_t letters = 0;

      for (size_t i = 0; i < text.size() && letters < NameMostLetters; ) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        size_t length = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;

        if (i + length > text.size())
          break;

        if (c < 0x80) {
          char a = char(c);
          bool space = a == ' ' || a == '\t' || a == '\r' || a == '\n';

          if (space) {
            if (!out.empty() && out.back() != ' ') {
              out += ' ';
              letters++;
            }
          } else if (c >= 32 && c < 127 && a != '"' && a != '\\' && a != '|' && out.size() < 31) {
            out += a;
            letters++;
          }
        } else if (length > 1 && out.size() + length <= 31) {   // NVCoop v14 takes 1-31 bytes
          out.append(text, i, length);
          letters++;
        }

        i += length;
      }

      while (!out.empty() && out.back() == ' ')
        out.pop_back();

      return out;
    }

    void eraseLast(std::string& text) {
      while (!text.empty() && (uint8_t(text.back()) & 0xC0) == 0x80)
        text.pop_back();

      if (!text.empty())
        text.pop_back();
    }

    std::wstring wide(const std::string& utf8) {
      int count = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), int(utf8.size()), nullptr, 0);
      std::wstring out(size_t(std::max(count, 0)), L'\0');
      if (count > 0)
        MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), int(utf8.size()), &out[0], count);
      return out;
    }

    std::string narrow(const std::wstring& text) {
      int count = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), int(text.size()), nullptr, 0, nullptr, nullptr);
      std::string out(size_t(std::max(count, 0)), '\0');
      if (count > 0)
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), int(text.size()), &out[0], count, nullptr, nullptr);
      return out;
    }

    std::wstring namePath() {
      std::wstring directory = vrModuleDirectory();
      return directory.empty() ? directory : directory + L"fnvvr\\pvp.ini";
    }

    // Where each roster entry sits: TDM, NCR left and Legion right; FFA by kills, left column then right
    struct RosterSlot { uint8_t index; float x, y, colWidth; };

    std::vector<RosterSlot> rosterSlots(const VrMatchSnapshot& snapshot, float width, float top, float rowHeight, uint32_t rowsPerColumn) {
      // 16/11 (user's screenshot: the right column's K/D over the panel's edge): both columns well inside the panel
      float half = 0.5f * width;
      float colLeft[2] = { 70.0f, half + 20.0f };
      float colWidth = half - 110.0f;
      bool tdm = vrMatchTeamMode(snapshot.mode);

      std::vector<uint8_t> order;
      for (uint8_t i = 0; i < snapshot.playerCount; i++)
        order.push_back(i);
      std::stable_sort(order.begin(), order.end(), [&](uint8_t a, uint8_t b) {
        const VrMatchPlayer& pa = snapshot.players[a];
        const VrMatchPlayer& pb = snapshot.players[b];
        if (pa.kills != pb.kills)
          return pa.kills > pb.kills;
        if (pa.deaths != pb.deaths)
          return pa.deaths < pb.deaths;
        return pa.bot < pb.bot;
      });

      std::vector<RosterSlot> slots;
      uint32_t used[2] = { 0, 0 };
      for (uint8_t index : order) {
        const VrMatchPlayer& player = snapshot.players[index];
        uint32_t column = tdm ? (player.team == VrMatchTeam::Legion ? 1u : 0u) : (used[0] < rowsPerColumn ? 0u : 1u);
        if (used[column] >= rowsPerColumn)
          continue;
        float y = top + rowHeight * float(used[column]++) + 0.5f * rowHeight;
        slots.push_back({ index, colLeft[column], y, colWidth });
      }
      return slots;
    }

    bool sameId(const uint8_t a[8], const uint8_t b[8]) {
      return std::memcmp(a, b, 8) == 0;
    }

  }


  VrPvpScreen::VrPvpScreen(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
  : m_panel(painter, backend, VrPanelId::PvpScreen),
    m_boardPanel(painter, backend, VrPanelId::PvpScoreboard),
    m_list(Width, Height),
    m_boardList(BoardWidth, BoardHeight),
    m_hudPanel(painter, backend, VrPanelId::PvpHud),
    m_hudList(HudWidth, HudHeight),
    m_bannerPanel(painter, backend, VrPanelId::PvpBanner),
    m_bannerList(1000, 300),
    m_backend(backend),
    m_images(images) {
    m_settings.scoreLimit = VrMatchTeamKillLimit;
  }


  bool VrPvpScreen::usable() {
    return !m_failed && m_images.font() != nullptr;
  }


  void VrPvpScreen::open(const VrPose& head, const std::string& from) {
    if (m_open)
      return;

    VrVector3 forward = vrRotate(head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
    forward.y = 0.0f;
    float length = vrLength(forward);
    forward = length > 1e-3f ? forward * (1.0f / length) : VrVector3 { 0.0f, 0.0f, -1.0f };
    VrVector3 centre = head.position + forward * Ahead - VrVector3 { 0.0f, Below, 0.0f };
    m_pose = vrComputePanelPoseTowards(head, centre, vrLength(centre - head.position), MaxPitch);
    m_pose.position = centre;
    m_open = true;
    m_resume = false;
    m_triggerWas[0] = m_triggerWas[1] = true;
    m_backWas = true;
    m_hover = -1;
    m_leaveConfirmUntil = 0;
    m_drawn.clear();
    if (m_page == Page::Create || m_page == Page::Name)
      m_page = Page::Browser;

    if (!m_nameLoaded)
      loadName();

    if (m_board) {
      m_board = false;
      m_boardPanel.hide();
    }

    refresh(true);
    Logger::info(str::format("VR: PvP: screen opened (from ", from, "); NVCoop API 13 ", m_hasApi ? "present" : "absent",
      ", PvP phase ", m_pvp.phase, ", ", m_rooms.size(), " PvP room(s)"));
  }


  void VrPvpScreen::close(const char* why) {
    if (!m_open)
      return;

    m_open = false;
    m_openedByDeath = false;
    m_openedByY = false;
    m_panel.hide();

    // Closed while the PvP character loads or the room opens: shown again by itself in the lobby (or with the error)
    if (m_pvp.phase == VrNvcoopPvpLoadingCharacter || m_pvp.phase == VrNvcoopPvpStartingRoom)
      m_resume = true;

    for (uint32_t i = 0; i < VrHandCount; i++) {
      if (m_laser[i])
        m_backend.hidePointer(VrHand(i));

      m_laser[i] = false;
    }

    Logger::info(str::format("VR: PvP: screen closed (", why, ")"));
  }


  // 15/11 (user: each player types his PvP name): fnvvr\pvp.ini [PvP] Name (UTF-8); the Steam name until one is typed
  void VrPvpScreen::loadName() {
    m_nameLoaded = true;
    std::wstring path = namePath();
    wchar_t value[128] = { };

    if (!path.empty())
      GetPrivateProfileStringW(L"PvP", L"Name", L"", value, 128, path.c_str());

    m_name = cleanName(narrow(value));
    bool fromSteam = false;

    if (m_name.empty()) {
      m_name = cleanName(vrNetSteamName());
      fromSteam = !m_name.empty();
    }

    Logger::info(str::format("VR: PvP: player name '", m_name, "' (", fromSteam ? "the Steam name, none typed yet"
      : m_name.empty() ? "none: to be typed" : "fnvvr\\pvp.ini", ")"));
  }


  void VrPvpScreen::saveName() {
    std::wstring path = namePath();

    if (path.empty() || !WritePrivateProfileStringW(L"PvP", L"Name", wide(m_name).c_str(), path.c_str()))
      Logger::warn("VR: PvP: the player name could not be written to fnvvr\\pvp.ini");
    else
      Logger::info(str::format("VR: PvP: player name '", m_name, "' kept in fnvvr\\pvp.ini"));
  }


  void VrPvpScreen::openScoreboard(const VrPose& head) {
    m_page = Page::Session;
    open(head, "Y in the match (scoreboard)");
    m_openedByY = m_open;
  }


  // 16/11: a weapon form's Pip-Boy picture (the game's own lookup of an inventory entry's icon, on a stack entry of it)
  const VrImage* VrPvpScreen::weaponIcon(uint32_t formId) {
    auto found = m_weaponIcons.find(formId);
    if (found != m_weaponIcons.end())
      return found->second.empty() ? nullptr : m_images.picture(found->second);

    std::string path;
    using FormByIdFn = void* (__cdecl*)(uint32_t id);
    using EntryIconFn = const char* (__fastcall*)(uint8_t* entry, void* unused, void* reference);
    static const bool lookup = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
    void* form = lookup ? reinterpret_cast<FormByIdFn>(VrGame::FormById)(formId) : nullptr;
    if (form) {
      // An inventory stack record: no extra data, one, the form
      struct { void* extra; int32_t count; void* form; } entry = { nullptr, 1, form };
      const char* icon = reinterpret_cast<EntryIconFn>(VrGame::InventoryEntryIcon)(reinterpret_cast<uint8_t*>(&entry), nullptr, nullptr);
      if (icon && icon[0] && strnlen(icon, 260) < 260)
        path = icon;
    }
    m_weaponIcons[formId] = path;
    Logger::info(str::format("VR: PvP: arsenal: weapon ", std::hex, formId, std::dec, "'s picture ", path.empty() ? std::string("not found") : "'" + path + "'"));
    return path.empty() ? nullptr : m_images.picture(path);
  }


  bool VrPvpScreen::wantsDeathScreen() {
    VrMatchSnapshot snapshot;
    bool active = vrNetMatchSnapshot(snapshot) && snapshot.phase == VrMatchPhase::Active;
    bool down = active && vrNvcoopOwnDowned() == 1;

    if (!down) {
      m_deathShown = false;
      return false;
    }
    if (m_deathShown)
      return false;

    m_deathShown = true;
    m_deathAt = GetTickCount();
    if (m_open)
      return false;
    m_openedByDeath = true;
    m_page = Page::Session;
    Logger::info("VR: PvP: morte na partida: placar com classe/visual/mic aberto até renascer");
    return true;
  }


  // 17/11 (user: the countdown only in the top bar; the round's end not told): a big banner in front, anchored to the head:
  // the start's "PARTIDA COMEÇA EM 3", Elimination's "NCR VENCEU A RODADA 1" / "SUA EQUIPE VENCEU" (the round's 3 s), then
  // "INICIANDO RODADA 2" with the buying's seconds, the last 3 big
  void VrPvpScreen::updateBanner(const VrMatchSnapshot* snapshot) {
    const VrPaintFont* font = m_images.font();
    std::string title, big, small;
    bool red = false;
    if (font && snapshot) {
      uint32_t count = vrNetPvpCountdown();
      VrNetModeExtra extra;
      bool has = snapshot->phase == VrMatchPhase::Active && vrNetPvpModeExtra(extra) && extra.mode == uint8_t(VrMatchMode::Elimination);
      if (snapshot->phase == VrMatchPhase::Traveling && count) {
        title = tr("PARTIDA COMEÇA EM", "MATCH STARTS IN");
        big = str::format(count);
      } else if (has && extra.stage == 1) {
        uint8_t self = vrNetMatchLocalId();
        VrMatchTeam mine = VrMatchTeam::None;
        for (uint32_t i = 0; i < snapshot->playerCount; i++)
          if (!snapshot->players[i].bot && snapshot->players[i].id == self)
            mine = snapshot->players[i].team;
        int winner = extra.alive[0] && !extra.alive[1] ? 0 : extra.alive[1] && !extra.alive[0] ? 1 : -1;
        title = winner < 0 ? str::format(tr("RODADA ", "ROUND "), uint32_t(extra.number), tr(" EMPATADA", " DRAWN"))
              : str::format(winner ? teamName(VrMatchTeam::Legion) : std::string("NCR"), tr(" VENCEU A RODADA ", " WINS ROUND "), uint32_t(extra.number));
        big = winner < 0 ? std::string() : mine == VrMatchTeam(winner) ? tr("SUA EQUIPE VENCEU", "YOUR TEAM WON") : tr("SUA EQUIPE PERDEU", "YOUR TEAM LOST");
        red = winner >= 0 && mine != VrMatchTeam(winner);
        small = str::format("NCR ", snapshot->ncrScore, "  x  ", snapshot->legionScore, " ", teamName(VrMatchTeam::Legion));
      } else if (has && extra.stage == 2) {
        bool zones = snapshot->arena == VrMatchArena::Strip && vrNvcoopHasPvp30();
        title = str::format(tr("INICIANDO RODADA ", "STARTING ROUND "), uint32_t(extra.number),
          zones ? (extra.number % 2 == 0 ? std::string(" - RUA 2") : std::string(" - RUA 1")) : std::string());
        big = extra.secondsLeft <= 3 ? str::format(uint32_t(std::max<uint16_t>(extra.secondsLeft, 1))) : std::string();
        small = extra.secondsLeft > 3 ? str::format(tr("COMPRAS (ARMAS / CRÉDITOS): ", "BUY TIME (ARSENAL): "), extra.secondsLeft, " S") : std::string();
      }
    }
    if (title.empty()) {
      if (m_bannerShown) {
        m_bannerPanel.hide();
        m_bannerShown = false;
        Logger::info("VR: PvP: faixa grande escondida");
      }
      return;
    }
    std::string key = str::format(title, "|", big, "|", small, "|", red ? 1 : 0);
    if (key != m_bannerDrawn) {
      if (!m_bannerShown || title != m_bannerDrawn.substr(0, m_bannerDrawn.find('|')))
        Logger::info(str::format("VR: PvP: faixa grande: ", title, big.empty() ? std::string() : " / " + big));
      m_bannerDrawn = key;
      const float w = 1000.0f, h = 300.0f;
      m_bannerList.clear();
      m_bannerList.fillRoundedRect(0.0f, 0.0f, w, h, 28.0f, VrColour { 0.0f, 0.0f, 0.0f, 0.6f });
      textAt(m_bannerList, *font, title, 0.5f * w, big.empty() ? 110.0f : 60.0f, 1.0f, w - 60.0f, 1, Amber);
      if (!big.empty())
        textAt(m_bannerList, *font, big, 0.5f * w, 165.0f, big.size() <= 2 ? 3.2f : 1.5f, w - 60.0f, 1, red ? Red : Amber);
      if (!small.empty())
        textAt(m_bannerList, *font, small, 0.5f * w, big.empty() ? 200.0f : 262.0f, 0.62f, w - 60.0f, 1, Dim);
      if (!m_bannerPanel.paint(m_bannerList)) {
        m_bannerDrawn.clear();
        return;
      }
    }
    VrPose pose = { };
    pose.position = VrVector3 { 0.0f, 0.03f, -1.2f };
    m_bannerShown = m_bannerPanel.showAnchored(pose, 0.75f, VrPanelAnchor::Head);
  }


  void VrPvpScreen::updateHud(const VrPose* head, bool inMatch) {
    {
      VrMatchSnapshot banner;
      bool any = head && inMatch && vrNetMatchSnapshot(banner);
      updateBanner(any ? &banner : nullptr);
    }
    VrMatchSnapshot snapshot;
    bool show = head && inMatch && !m_open && vrNetMatchSnapshot(snapshot) && m_images.font()
      && (snapshot.phase == VrMatchPhase::Active || (snapshot.phase == VrMatchPhase::Traveling && vrNetPvpCountdown()));

    if (!show) {
      if (m_hudShown) {
        m_hudPanel.hide();
        m_hudShown = false;
      }
      return;
    }

    uint32_t now = GetTickCount();
    if (!m_hudAt || now - m_hudAt >= 250) {
      m_hudAt = now;
      paintHud(snapshot);
    }

    // 16/11 (user: "fixed at the top of the view, no lag when I turn"): anchored to the head by the runtime itself
    VrPose pose = { };
    pose.position = VrVector3 { 0.0f, 0.24f, -0.9f };
    m_hudShown = m_hudPanel.showAnchored(pose, HudPanelWidth, VrPanelAnchor::Head);
  }


  void VrPvpScreen::paintHud(const VrMatchSnapshot& snapshot) {
    const VrPaintFont* font = m_images.font();
    if (!font)
      return;

    uint32_t streak = 0, reward = 0, rewardMs = 0;
    vrNetPvpStreak(streak, reward, rewardMs);
    VrMatchKillFeedModel feed;
    vrNetMatchKillFeed(feed);
    uint64_t now64 = GetTickCount64();

    std::string top;
    VrNetKoth koth;
    VrNetCtf ctf;
    if (snapshot.mode == VrMatchMode::CaptureTheFlag && vrNetPvpCtf(ctf)) {
      // 17/11 Capture the Flag: the captures, who carries which flag
      auto flagState = [&] (int t) {
        return ctf.state[t] == 1 ? str::format(tr("COM ", "WITH "), ctf.carrier[t] >= VrMatchBotIdFirst ? str::format("BOT ", uint32_t(ctf.carrier[t] - VrMatchBotIdFirst + 1))
                                                                                                          : str::format(tr("JOGADOR ", "PLAYER "), uint32_t(ctf.carrier[t])))
             : ctf.state[t] == 2 ? tr("NO CHAO", "DROPPED") : tr("NA BASE", "AT BASE");
      };
      top = str::format(tr("BANDEIRAS  NCR ", "FLAGS  NCR "), uint32_t(ctf.captures[0]), "  x  ", uint32_t(ctf.captures[1]), " ", teamName(VrMatchTeam::Legion),
        "   -   NCR: ", flagState(0), "   ", teamName(VrMatchTeam::Legion), ": ", flagState(1), "   -   ", clock(snapshot.secondsLeft));
    } else if (snapshot.mode == VrMatchMode::KingOfTheHill && vrNetPvpKoth(koth)) {
      // 16/11 King of the Hill: the zone's seconds, who holds it, when it moves
      const char* holder = koth.holder == 1 ? "NCR" : koth.holder == 2 ? "LEGIAO" : koth.holder == 3 ? (english() ? "CONTESTED" : "DISPUTADA") : (english() ? "FREE" : "LIVRE");
      top = str::format("NCR ", snapshot.ncrScore, "  x  ", snapshot.legionScore, " ", teamName(VrMatchTeam::Legion), "   -   ",
        tr("ZONA ", "ZONE "), holder, " (", uint32_t(koth.presence[0]), "x", uint32_t(koth.presence[1]), ")   -   ",
        tr("MUDA EM ", "MOVES IN "), koth.secondsLeft, "S   -   ", clock(snapshot.secondsLeft));
    } else if (snapshot.mode == VrMatchMode::Juggernaut) {
      // 17/11 Juggernaut: who it is, my points (kills + 1 per 10 s as him), the leader's
      VrNetModeExtra extra;
      bool has = vrNetPvpModeExtra(extra);
      uint8_t self = vrNetMatchLocalId();
      uint32_t mine = 0;
      for (uint32_t i = 0; i < snapshot.playerCount && i < 16; i++)
        if (!snapshot.players[i].bot && snapshot.players[i].id == self)
          mine = snapshot.players[i].kills + (has ? uint32_t(extra.jugTime5[i]) * 5u / 10u : 0u);
      std::string who = !has || extra.jugId == 0xFF ? tr("ESCOLHENDO...", "PICKING...")
                      : extra.jugId == self ? tr("VOCÊ!", "YOU!") : str::format(tr("JOGADOR ", "PLAYER "), uint32_t(extra.jugId));
      top = str::format("JUGGERNAUT: ", who, tr("   -   SEUS PONTOS ", "   -   YOUR POINTS "), mine, " / ", snapshot.scoreLimit,
        tr("   -   LÍDER ", "   -   LEAD "), snapshot.ncrScore, "   -   ", clock(snapshot.secondsLeft));
    } else if (snapshot.mode == VrMatchMode::Horde) {
      // 17/11 Horde: the wave, the enemies left, the buying between waves
      VrNetModeExtra extra;
      bool has = vrNetPvpModeExtra(extra);
      top = has && extra.stage == 2
        ? str::format(tr("ONDA ", "WAVE "), uint32_t(extra.number) + 1, tr(" EM ", " IN "), extra.secondsLeft, tr("S   -   COMPRAS (+200 A CADA ONDA)", "S   -   BUY TIME (+200 EACH WAVE)"))
        : str::format(tr("ONDA ", "WAVE "), has ? uint32_t(extra.number) : uint32_t(snapshot.ncrScore), tr("   -   INIMIGOS RESTANTES ", "   -   ENEMIES LEFT "),
            has ? uint32_t(extra.enemiesLeft) : 0u, has ? str::format(" / ", uint32_t(extra.enemiesTotal)) : std::string(),
            tr("   -   DE PÉ ", "   -   STANDING "), has ? uint32_t(extra.alive[0]) : 0u);
    } else if (snapshot.mode == VrMatchMode::Elimination) {
      // 17/11 Elimination: the round, the rounds won, who is alive, the buying
      VrNetModeExtra extra;
      bool has = vrNetPvpModeExtra(extra);
      uint32_t round = has ? uint32_t(extra.number) : 1u;
      // 17/11: The Strip's rounds alternate RUA 1 / RUA 2 (NVCoop v30)
      std::string zone = snapshot.arena == VrMatchArena::Strip && vrNvcoopHasPvp30() ? (round % 2 == 0 ? std::string(" - RUA 2") : std::string(" - RUA 1")) : std::string();
      top = str::format(tr("RODADA ", "ROUND "), round, zone, "   -   NCR ", snapshot.ncrScore, "  x  ", snapshot.legionScore, " ",
        teamName(VrMatchTeam::Legion), tr(" (VENCE COM ", " (WINS AT "), snapshot.scoreLimit, ")");
      if (has)
        top += extra.stage == 2 ? str::format(tr("   -   COMPRAS ", "   -   BUY TIME "), extra.secondsLeft, "S")
             : extra.stage == 1 ? tr("   -   FIM DA RODADA", "   -   ROUND OVER")
             : str::format(tr("   -   VIVOS ", "   -   ALIVE "), uint32_t(extra.alive[0]), " x ", uint32_t(extra.alive[1]));
      top += str::format("   -   ", clock(snapshot.secondsLeft));
    } else if (vrMatchTeamMode(snapshot.mode)) {
      // 16/11 (user): the teams' kills with the goal: "NCR 10 x 15 LEGIAO  -  META 150  -  9:21"
      top = str::format("NCR ", snapshot.ncrScore, "  x  ", snapshot.legionScore, " ", teamName(VrMatchTeam::Legion), "   -   ",
        tr("META ", "GOAL "), snapshot.scoreLimit, "   -   ", clock(snapshot.secondsLeft));
    } else {
      const VrMatchPlayer* lead = nullptr;
      for (uint32_t i = 0; i < snapshot.playerCount; i++)
        if (!lead || snapshot.players[i].kills > lead->kills)
          lead = &snapshot.players[i];
      top = str::format(tr("LÍDER ", "LEAD "), lead ? lead->kills : 0, tr("  -  PRIMEIRO A ", "  -  FIRST TO "), snapshot.scoreLimit, "     ", clock(snapshot.secondsLeft));
    }

    std::string second = streak ? str::format(tr("SEQUÊNCIA ", "STREAK "), streak) : std::string();

    // 16/11 (items 6/8): announcements (3 s): the start, a lead change, the last minute, a BT / Vertibird on its way
    {
      uint32_t t = GetTickCount();
      auto announce = [&] (const std::string& text, bool red) {
        m_annText = text;
        m_annRed = red;
        m_annUntil = t + 3000;
        Logger::info(str::format("VR: PvP: aviso no HUD: ", text));
      };
      uint8_t self = vrNetMatchLocalId();
      const VrMatchPlayer* me = nullptr;
      for (uint32_t i = 0; i < snapshot.playerCount; i++)
        if (!snapshot.players[i].bot && snapshot.players[i].id == self)
          me = &snapshot.players[i];
      if (snapshot.phase == VrMatchPhase::Active) {
        if (m_annRound != snapshot.roundId) {
          m_annRound = snapshot.roundId;
          m_annLead = 0;
          m_annSpecials.clear();
          announce(tr("VALENDO! BOA PARTIDA", "GO! GOOD LUCK"), false);
        }
        int lead = 0;
        if (vrMatchOneSide(snapshot.mode)) {
          // 17/11 (logs-1611 hordas L1374: "NCR ASSUMIU A LIDERANÇA" in the Horde): no sides racing in the Horde / Juggernaut
        } else if (vrMatchTeamMode(snapshot.mode)) {
          lead = snapshot.ncrScore > snapshot.legionScore ? 1 : snapshot.legionScore > snapshot.ncrScore ? 2 : 0;
          if (lead && lead != m_annLead)
            announce(lead == 1 ? tr("NCR ASSUMIU A LIDERANÇA", "NCR TAKES THE LEAD") : str::format(teamName(VrMatchTeam::Legion), tr(" ASSUMIU A LIDERANÇA", " TAKES THE LEAD")),
              me && ((lead == 1) != (me->team == VrMatchTeam::NCR)));
        } else {
          const VrMatchPlayer* best = nullptr;
          bool tie = false;
          for (uint32_t i = 0; i < snapshot.playerCount; i++) {
            const VrMatchPlayer& p = snapshot.players[i];
            if (!best || p.kills > best->kills) { best = &p; tie = false; }
            else if (p.kills == best->kills) tie = true;
          }
          lead = best && best->kills && !tie ? 100 + best->id : 0;
          if (lead && lead != m_annLead)
            announce(me && best == me ? tr("VOCÊ ESTÁ NA LIDERANÇA", "YOU TAKE THE LEAD") : tr("NOVO LÍDER DA PARTIDA", "A NEW MATCH LEADER"), !(me && best == me));
        }
        if (lead)
          m_annLead = lead;
        if (snapshot.secondsLeft && snapshot.secondsLeft <= 60 && m_annLastMinuteRound != snapshot.roundId) {
          m_annLastMinuteRound = snapshot.roundId;
          announce(tr("ÚLTIMO MINUTO!", "LAST MINUTE!"), true);
        }
        for (uint32_t i = 0; i < snapshot.playerCount; i++) {
          const VrMatchPlayer& p = snapshot.players[i];
          uint8_t& was = m_annSpecials[p.id];
          if (p.special && p.special != was) {
            bool mine = me && &p == me;
            bool ally = me && vrMatchTeamMode(snapshot.mode) && p.team == me->team;
            std::string what = p.special == VrMatchSpecialBt ? "BT" : "VERTIBIRD";
            if (!mine)
              announce(str::format(what, ally ? tr(" ALIADO A CAMINHO", " (ALLY) INCOMING") : tr(" INIMIGO A CAMINHO!", " (ENEMY) INCOMING!")), !ally);
          }
          was = p.special;
        }
      }
      if (uint32_t count = vrNetPvpCountdown())
        second = str::format(tr("A PARTIDA COMEÇA EM ", "THE MATCH STARTS IN "), count);
      if (uint32_t protect = vrNetPvpProtectionMs())
        second = str::format(tr("PROTEGIDO AO RENASCER ", "SPAWN PROTECTION "), (protect + 999) / 1000, tr(" S (ATIRAR ENCERRA)", " S (FIRING ENDS IT)"));
      if (m_annUntil && int32_t(m_annUntil - t) > 0)
        second = m_annText;
      else
        m_annUntil = 0;
    }
    // 18/11: the power armour special: its call window (get in), then on until death
    if (reward == VrMatchSpecialPowerArmor) {
      second += str::format(second.empty() ? "" : "     ", rewardMs ? str::format(tr("ARMADURA ATÔMICA: ENTRE EM ", "POWER ARMOR: GET IN WITHIN "), clock(rewardMs / 1000))
                                                                  : tr("ARMADURA ATÔMICA", "POWER ARMOR"));
    } else if (reward && rewardMs) {
      second += str::format(second.empty() ? "" : "     ", reward == 1 ? tr("BT (COLDRE 5) ", "BT (HOLSTER 5) ")
                                                                   : tr("VERTIBIRD (COLDRE 5) ", "VERTIBIRD (HOLSTER 5) "), clock(rewardMs / 1000));
      int32_t health = -1;
      if (reward == 1 && vrNetPvpSpecialBtHealth(health))
        second += str::format(tr("   VIDA DO BT ", "   BT HEALTH "), health, "%");
    }

    std::vector<std::string> lines;
    for (uint32_t i = 0; i < feed.size() && lines.size() < 3; i++) {
      const VrMatchKillEvent* event = feed.newest(i);
      if (event && now64 - event->tickMs <= 6000)
        lines.push_back(str::format(upper(codePage(event->attacker)), tr(" MATOU ", " KILLED "), upper(codePage(event->victim)),
          event->weapon.empty() ? std::string() : str::format(" (", upper(event->weapon), ")")));
    }

    std::string state = top + "|" + second;
    for (const std::string& line : lines)
      state += "|" + line;
    if (state == m_hudDrawn)
      return;
    m_hudDrawn = state;

    float w = float(HudWidth);
    m_hudList.clear();
    m_hudList.fillRoundedRect(0.0f, 0.0f, w, 100.0f, 18.0f, VrColour { 0.0f, 0.0f, 0.0f, 0.55f });
    textAt(m_hudList, *font, top, 0.5f * w, 34.0f, 0.85f, w - 40.0f, 1, Amber);
    if (!second.empty())
      textAt(m_hudList, *font, second, 0.5f * w, 78.0f, m_annUntil ? 0.75f : 0.62f, w - 40.0f, 1, reward || (m_annUntil && m_annRed) ? Red : Amber);
    for (uint32_t i = 0; i < lines.size(); i++) {
      float y = 128.0f + 34.0f * float(i);
      m_hudList.fillRoundedRect(40.0f, y - 15.0f, w - 40.0f, y + 15.0f, 8.0f, VrColour { 0.0f, 0.0f, 0.0f, 0.45f });
      textAt(m_hudList, *font, lines[i], 0.5f * w, y, 0.55f, w - 100.0f, 1, i == 0 ? Amber : Dim);
    }

    if (!m_hudPanel.paint(m_hudList)) {
      Logger::err("VR: PvP: failed to draw the match HUD");
      m_hudPanel.hide();
      m_hudShown = false;
    }
  }


  bool VrPvpScreen::wantsResults() {
    if (m_open)
      return false;

    VrMatchSnapshot snapshot;
    if (!vrNetMatchSnapshot(snapshot) || snapshot.phase != VrMatchPhase::Finished || snapshot.roundId == m_resultsRound)
      return false;

    m_resultsRound = snapshot.roundId;
    m_page = Page::Session;
    Logger::info(str::format("VR: PvP: fim da partida (rodada ", snapshot.roundId, "): resultados abertos"));
    return true;
  }


  bool VrPvpScreen::wantsReopen() {
    if (!m_resume || m_open)
      return false;

    VrNvcoopPvpStatus status;
    vrNvcoopGetPvpStatus(status);

    if (status.phase == VrNvcoopPvpLobby || status.phase == VrNvcoopPvpMatch
        || status.phase == VrNvcoopPvpNone || status.phase == VrNvcoopPvpError) {
      m_resume = false;
      Logger::info(str::format("VR: PvP: the screen opens again (PvP phase ", status.phase,
        status.errorText[0] ? std::string(", error: ") + status.errorText : std::string(), ")"));
      return true;
    }

    return false;
  }


  void VrPvpScreen::say(const std::string& message, uint32_t ms, bool error) {
    m_message = message;
    m_messageUntil = GetTickCount() + ms;
    m_messageError = error;
    if (error)
      Logger::warn(str::format("VR: PvP: shown: ", message));
  }


  void VrPvpScreen::refresh(bool force) {
    m_hasApi = vrNetMatchEnabled() && vrNvcoopHasPvp();
    uint32_t before = m_pvp.phase;
    vrNvcoopGetPvpStatus(m_pvp);

    if (m_pvp.phase != before)
      Logger::info(str::format("VR: PvP: NVCoop PvP phase ", before, " -> ", m_pvp.phase,
        m_pvp.errorText[0] ? std::string(" (") + m_pvp.errorText + ")" : std::string()));

    bool session = m_pvp.phase >= VrNvcoopPvpLoadingCharacter && m_pvp.phase <= VrNvcoopPvpLeaving;

    if (session && m_page != Page::Arsenal)
      m_page = Page::Session;
    else if (!session && (m_page == Page::Session || m_page == Page::Arsenal))
      m_page = Page::Browser;

    uint32_t now = GetTickCount();

    if (m_page == Page::Browser && m_hasApi && (force || int32_t(now - m_refreshAt) >= 0)) {
      m_refreshAt = now + 2000;
      VrNvcoopPvpRoomInfo rooms[MostRooms] = { };
      uint32_t count = vrNvcoopListPvpRooms(rooms, MostRooms);
      m_rooms.assign(rooms, rooms + std::min(count, MostRooms));

      if (m_hasPicked) {
        bool still = false;
        for (const VrNvcoopPvpRoomInfo& room : m_rooms)
          still |= sameId(room.id, m_picked);
        m_hasPicked = still;
      }
    }
  }


  // The table of everything that can be pressed on the page shown: drawn by paint, hit by hitAt
  void VrPvpScreen::layout() {
    m_buttons.clear();
    m_buttons.push_back({ CloseTarget, 1500.0f, 24.0f, 1572.0f, 92.0f, "X", true, false });

    bool atMenu = m_atMainMenu;

    if (m_page == Page::Name) {
      for (uint32_t row = 0; row < 4; row++) {
        float top = KeyTop + float(row) * (KeyHeight + KeyRowGap);

        for (uint32_t k = 0; k < 10; k++) {
          float left = KeyLeft + float(k) * (KeyWidth + KeyGap);
          char c = KeyRows[row][k];

          if (m_shift && c >= 'a' && c <= 'z')
            c = char(c - 'a' + 'A');

          m_buttons.push_back({ KeyTargets + int32_t(row * 10 + k), left, top, left + KeyWidth, top + KeyHeight, std::string(1, c), true, false });
        }
      }

      m_buttons.push_back({ ShiftTarget, 105.0f, BottomTop, 305.0f, BottomBottom, "SHIFT", true, m_shift });
      m_buttons.push_back({ SpaceTarget, 315.0f, BottomTop, 815.0f, BottomBottom, tr("ESPAÇO", "SPACE"), true, false });
      m_buttons.push_back({ EraseTarget, 825.0f, BottomTop, 1035.0f, BottomBottom, tr("APAGAR", "ERASE"), true, false });
      m_buttons.push_back({ PasteTarget, 1045.0f, BottomTop, 1255.0f, BottomBottom, tr("COLAR DO PC", "PASTE FROM PC"), true, false });
      m_buttons.push_back({ NameOkTarget, 1265.0f, BottomTop, 1495.0f, BottomBottom, "OK", !cleanName(m_draft).empty(), false });
      m_buttons.push_back({ NameCancelTarget, 120.0f, ActionTop, 520.0f, ActionBottom, tr("CANCELAR", "CANCEL"), true, false });
      return;
    }

    if (m_page == Page::Browser) {
      bool named = !m_name.empty();
      m_buttons.push_back({ NameTarget, Left, 142.0f, Right, 198.0f,
        named ? str::format(tr("SEU NOME: ", "YOUR NAME: "), upper(codePage(m_name)), tr("   (EDITAR)", "   (EDIT)"))
              : tr("SEU NOME: (TOQUE PARA DIGITAR)", "YOUR NAME: (PRESS TO TYPE)"), true, !named });

      for (uint32_t i = 0; i < m_rooms.size(); i++) {
        float top = RoomsTop + 62.0f * float(i);
        m_buttons.push_back({ RowTargets + int32_t(i), Left, top, Right, top + 54.0f, std::string(), true,
          m_hasPicked && sameId(m_rooms[i].id, m_picked) });
      }

      m_buttons.push_back({ RefreshTarget, 120.0f, ActionTop, 520.0f, ActionBottom, tr("ATUALIZAR", "REFRESH"), m_hasApi, false });
      m_buttons.push_back({ CreateTarget, 560.0f, ActionTop, 1040.0f, ActionBottom, tr("CRIAR PARTIDA", "CREATE MATCH"), m_hasApi && atMenu && named, false });
      m_buttons.push_back({ JoinTarget, 1080.0f, ActionTop, 1480.0f, ActionBottom, tr("ENTRAR", "JOIN"), m_hasApi && atMenu && m_hasPicked && named, false });
      return;
    }

    if (m_page == Page::Create) {
      bool tdm = vrMatchTeamMode(m_settings.mode);
      // Rows: mode, arena (cycle), bots, time, score, most players (- value +)
      const float rows[6] = { 200.0f, 280.0f, 360.0f, 440.0f, 520.0f, 600.0f };
      m_buttons.push_back({ ModeTarget, 700.0f, rows[0] - 30.0f, 1400.0f, rows[0] + 30.0f, modeName(m_settings.mode), true, false });
      m_buttons.push_back({ ArenaTarget, 700.0f, rows[1] - 30.0f, 1400.0f, rows[1] + 30.0f, arenaName(m_settings.arena), true, false });
      const int32_t minus[4] = { BotsMinus, TimeMinus, ScoreMinus, MaxMinus };
      const int32_t plus[4] = { BotsPlus, TimePlus, ScorePlus, MaxPlus };
      for (uint32_t i = 0; i < 4; i++) {
        m_buttons.push_back({ minus[i], 700.0f, rows[2 + i] - 30.0f, 800.0f, rows[2 + i] + 30.0f, "-", true, false });
        m_buttons.push_back({ plus[i], 1300.0f, rows[2 + i] - 30.0f, 1400.0f, rows[2 + i] + 30.0f, "+", true, false });
      }
      (void) tdm;
      // 16/11 (API v20): the bots' difficulty (NVCoop plays it)
      const char* const levels[3][2] = { { "FÁCIL", "EASY" }, { "NORMAL", "NORMAL" }, { "DIFÍCIL", "HARD" } };
      uint8_t level = std::min<uint8_t>(m_settings.botDifficulty, 2);
      m_buttons.push_back({ DifficultyTarget, 700.0f, 650.0f, 1400.0f, 710.0f, tr(levels[level][0], levels[level][1]), true, false });
      m_buttons.push_back({ BackTarget, 120.0f, ActionTop, 520.0f, ActionBottom, tr("VOLTAR", "BACK"), true, false });
      m_buttons.push_back({ CreateGoTarget, 1080.0f, ActionTop, 1480.0f, ActionBottom, tr("CRIAR", "CREATE"), m_hasApi && atMenu, false });
      return;
    }

    // The session: the lobby and the match's controls; leaving always there
    VrMatchSnapshot snapshot;
    bool hasMatch = vrNetMatchSnapshot(snapshot);
    if (m_page == Page::Arsenal) {
      // 16/11 (user: "a modern loadout like CS2's"): category tabs, a grid of weapon cards (picture, name, price or
      // EQUIPADA / BLOQUEADA), the player's team card on the left; every card a button of the table
      uint8_t self = vrNetMatchLocalId();
      const VrMatchPlayer* player = nullptr;
      for (uint32_t i = 0; i < snapshot.playerCount; ++i)
        if (!snapshot.players[i].bot && snapshot.players[i].id == self) { player = &snapshot.players[i]; break; }

      m_buttons.push_back({ ArsenalTabPrimary, CardsLeft, 168.0f, CardsLeft + CardWidth, 212.0f, tr("ARMA PRINCIPAL", "PRIMARY"), true, m_arsenalTab == 0 });
      m_buttons.push_back({ ArsenalTabPistol, CardsLeft + CardWidth + CardGap, 168.0f, CardsLeft + 2.0f * CardWidth + CardGap, 212.0f,
        tr("PISTOLA", "PISTOL"), true, m_arsenalTab == 1 });
      m_buttons.push_back({ ArsenalTabSpecial, CardsLeft + 2.0f * (CardWidth + CardGap), 168.0f, CardsLeft + 3.0f * CardWidth + 2.0f * CardGap, 212.0f,
        tr("ESPECIAIS", "SPECIALS"), true, m_arsenalTab == 2 });

      if (player && m_arsenalTab == 2) {
        for (uint8_t kind = VrMatchSpecialBt; kind <= VrMatchSpecialPowerArmor; ++kind) {
          SpecialCard card = specialCard(snapshot, *player, kind);
          float l = CardsLeft + float(kind - 1) * (CardWidth + CardGap), t = CardsTop;
          m_buttons.push_back({ SpecialCardTargets + int32_t(kind - 1), l, t, l + CardWidth, t + CardHeight + 60.0f,
            std::string(), card.buyable, card.mine });
        }
      } else if (player) {
        const bool pistols = m_arsenalTab == 1;
        for (uint32_t choice = 0; choice < ArsenalCards; ++choice) {
          const VrMatchWeaponOption* option = pistols ? vrMatchPistolOption(uint8_t(choice))
                                                      : vrMatchWeaponOption(player->playerClass, uint8_t(choice));
          if (!option)
            break;
          bool owned = pistols ? vrMatchPistolOwned(*player, uint8_t(choice))
                               : vrMatchPrimaryOwned(*player, player->playerClass, uint8_t(choice));
          bool affordable = player->credits >= option->price;
          bool equipped = (pistols ? player->pistolChoice : player->weaponChoice) == choice;
          const uint32_t columns = pistols ? 3u : 5u;
          const float width = pistols ? CardWidth : (3.0f * CardWidth + 2.0f * CardGap - 4.0f * 15.0f) / 5.0f;
          const float gap = pistols ? CardGap : 15.0f;
          float l = CardsLeft + float(choice % columns) * (width + gap);
          float t = CardsTop + float(choice / columns) * (CardHeight + CardGap);
          const uint32_t form = vrNetCatalogForm(option);
          vrNetLogWeaponMods(form, option->name);
          // 17/11 (ACESSÓRIOS): the equipped weapon's real mod slots as a row under the cards (NVCoop v29)
          // (shown in the lobby too, bought only in the running match)
          if (equipped) {
            for (uint8_t mod = 0; mod < 3; mod++) {
              uint32_t imod = 0, effect = 0;
              if (!vrNetWeaponMod(form, mod, imod, effect))
                continue;
              bool have = vrMatchModOwned(*player, pistols ? 1 : 0, mod);
              float cl = ModRowLeft + float(mod) * (ModWidth + ModGap);
              m_buttons.push_back({ ModTargets + int32_t(mod), cl, ModRowTop, cl + ModWidth, ModRowBottom, std::string(),
                snapshot.phase == VrMatchPhase::Active && vrNvcoopHasPvp29() && !have && player->credits >= vrNetWeaponModPrice(effect), have });
            }
          }
          m_buttons.push_back({ (pistols ? PistolCardTargets : CardTargets) + int32_t(choice), l, t, l + width, t + CardHeight,
            std::string(), snapshot.phase == VrMatchPhase::Active && form && !equipped && (owned || affordable), equipped });
        }
      }
      m_buttons.push_back({ ArsenalBackTarget, 120.0f, ActionTop, 700.0f, ActionBottom, tr("VOLTAR AO PLACAR", "BACK TO SCOREBOARD"), true, false });
      m_buttons.push_back({ LeaveTarget, 1080.0f, ActionTop, 1480.0f, ActionBottom,
        tr("SAIR DO PVP", "LEAVE PVP"), true, false });
      return;
    }
    bool host = vrNvcoopRole() == 1;
    uint32_t now = GetTickCount();
    bool confirming = m_leaveConfirmUntil && int32_t(m_leaveConfirmUntil - now) > 0;
    std::string leave = confirming ? tr("CONFIRMAR SAÍDA", "CONFIRM LEAVE") : tr("SAIR DO PVP", "LEAVE PVP");

    uint32_t lateMs = 0;
    VrMatchLateJoin late = vrNetMatchLateJoin(lateMs);

    if (hasMatch && late == VrMatchLateJoin::Choosing) {
      // 15/11 (join in progress): his side (TDM; either, even against the host), his class, then in
      uint8_t self = vrNetMatchLocalId();
      VrMatchClass selfClass = VrMatchClass::Assault;
      VrMatchTeam selfTeam = VrMatchTeam::NCR;
      uint32_t humans[2] = { 0, 0 };
      for (uint32_t i = 0; i < snapshot.playerCount; i++) {
        const VrMatchPlayer& player = snapshot.players[i];
        if (!player.bot && player.id == self) {
          selfClass = player.playerClass;
          selfTeam = player.team;
        } else if (!player.bot && player.connected && !player.joining) {
          humans[player.team == VrMatchTeam::Legion ? 1 : 0]++;
        }
      }

      if (vrMatchTeamMode(snapshot.mode)) {
        m_buttons.push_back({ JoinNcrTarget, 120.0f, 560.0f, 790.0f, 612.0f,
          str::format(tr("NCR (", "NCR ("), humans[0], humans[0] == 1 ? tr(" JOGADOR)", " PLAYER)") : tr(" JOGADORES)", " PLAYERS)")),
          true, selfTeam == VrMatchTeam::NCR });
        m_buttons.push_back({ JoinLegionTarget, 810.0f, 560.0f, 1480.0f, 612.0f,
          str::format(teamName(VrMatchTeam::Legion), " (", humans[1], humans[1] == 1 ? tr(" JOGADOR)", " PLAYER)") : tr(" JOGADORES)", " PLAYERS)")),
          true, selfTeam == VrMatchTeam::Legion });
      }

      const VrMatchClass classes[3] = { VrMatchClass::Assault, VrMatchClass::Shotgun, VrMatchClass::Sniper };
      for (uint32_t i = 0; i < 3; i++) {
        float l = 120.0f + 460.0f * float(i);
        m_buttons.push_back({ ClassTarget0 + int32_t(i), l, 625.0f, l + 440.0f, 677.0f, className(classes[i]), true, selfClass == classes[i] });
      }

      m_buttons.push_back({ LateSpawnTarget, 120.0f, ActionTop, 700.0f, ActionBottom, tr("ENTRAR NA PARTIDA", "JOIN THE MATCH"), true, false });
    } else if (hasMatch && late != VrMatchLateJoin::None) {
      // The countdown and the placing: only leaving
    } else if (hasMatch && snapshot.phase == VrMatchPhase::Warmup) {
      uint8_t self = vrNetMatchLocalId();
      VrMatchClass selfClass = VrMatchClass::Assault;
      VrMatchTeam selfTeam = VrMatchTeam::NCR;
      for (uint32_t i = 0; i < snapshot.playerCount; i++)
        if (!snapshot.players[i].bot && snapshot.players[i].id == self) {
          selfClass = snapshot.players[i].playerClass;
          selfTeam = snapshot.players[i].team;
        }

      const VrMatchClass classes[3] = { VrMatchClass::Assault, VrMatchClass::Shotgun, VrMatchClass::Sniper };
      for (uint32_t i = 0; i < 3; i++) {
        float l = 120.0f + 300.0f * float(i);
        m_buttons.push_back({ ClassTarget0 + int32_t(i), l, 590.0f, l + 280.0f, 650.0f, className(classes[i]), true, selfClass == classes[i] });
      }
      m_buttons.push_back({ TeamTarget, 1040.0f, 590.0f, 1480.0f, 650.0f,
        str::format(vrMatchTeamMode(snapshot.mode) ? tr("EQUIPE: ", "TEAM: ") : tr("VISUAL: ", "LOOK: "), teamName(selfTeam)),
        true, false });

      if (host) {
        VrMatchRuntimeStatus runtime = vrNetMatchRuntimeStatus();
        m_buttons.push_back({ StartTarget, 120.0f, ActionTop, 700.0f, ActionBottom,
          str::format(tr("INICIAR", "START"), " (", uint32_t(runtime.readyPlayers), "/", uint32_t(runtime.connectedPlayers),
            tr(" PRONTOS)", " READY)")), runtime.allReady, false });
      } else {
        bool ready = vrNetMatchLocalReady();
        m_buttons.push_back({ ReadyTarget, 120.0f, ActionTop, 700.0f, ActionBottom,
          ready ? tr("PRONTO (TOQUE PARA DESFAZER)", "READY (PRESS TO UNDO)") : tr("PRONTO", "READY"), true, ready });
      }
    } else if (hasMatch && snapshot.phase == VrMatchPhase::Active) {
      // 16/11 (MODWVR's scoreboard / death screen): the class for the next respawn, the look (FFA), the microphone
      uint8_t self = vrNetMatchLocalId();
      VrMatchClass selfClass = VrMatchClass::Assault;
      VrMatchTeam selfTeam = VrMatchTeam::NCR;
      for (uint32_t i = 0; i < snapshot.playerCount; i++)
        if (!snapshot.players[i].bot && snapshot.players[i].id == self) {
          selfClass = snapshot.players[i].playerClass;
          selfTeam = snapshot.players[i].team;
        }
      const VrMatchClass classes[3] = { VrMatchClass::Assault, VrMatchClass::Sniper, VrMatchClass::Shotgun };
      const int32_t classTargets[3] = { ClassTarget0, ClassTarget0 + 2, ClassTarget0 + 1 };
      for (uint32_t i = 0; i < 3; i++) {
        float l = 120.0f + 290.0f * float(i);
        m_buttons.push_back({ classTargets[i], l, 590.0f, l + 280.0f, 650.0f, className(classes[i]), true, selfClass == classes[i] });
      }
      bool ffa = snapshot.mode == VrMatchMode::FreeForAll;
      m_buttons.push_back({ TeamTarget, 1000.0f, 590.0f, 1480.0f, 650.0f,
        str::format(ffa ? tr("VISUAL: ", "LOOK: ") : tr("EQUIPE: ", "TEAM: "), teamName(selfTeam)), ffa, false });
      bool micOn = vrNvcoopHasPanel() ? (vrNvcoopGetMic() & VrNvcoopMicOn) != 0 : !vrVoiceMuted();
      m_buttons.push_back({ MicTarget, 120.0f, ActionTop, 520.0f, ActionBottom, micOn ? tr("MIC: LIGADO", "MIC: ON") : tr("MIC: DESLIGADO", "MIC: OFF"), true, micOn });
      m_buttons.push_back({ ArsenalTarget, 560.0f, ActionTop, 1040.0f, ActionBottom, tr("ARMAS / CRÉDITOS", "ARSENAL / CREDITS"), true, false });
      if (host)
        leave = confirming ? tr("CONFIRMAR: FECHAR", "CONFIRM: CLOSE") : tr("FECHAR SALA", "STOP HOSTING");
    } else if (hasMatch && snapshot.phase == VrMatchPhase::Traveling && host) {
      VrMatchRuntimeStatus runtime = vrNetMatchRuntimeStatus();
      m_buttons.push_back({ RetryTarget, 120.0f, ActionTop, 520.0f, ActionBottom, tr("TENTAR DE NOVO", "RETRY"), runtime.canRetry, false });
      m_buttons.push_back({ CancelTarget, 560.0f, ActionTop, 1040.0f, ActionBottom, tr("CANCELAR INÍCIO", "CANCEL START"), runtime.canCancel, false });
    } else if (hasMatch && snapshot.phase == VrMatchPhase::Finished && host) {
      // 16/11 (end screen): the host's three choices; FECHAR SALA ends PvP for everyone (asked twice)
      m_buttons.push_back({ RematchTarget, 120.0f, ActionTop, 520.0f, ActionBottom, tr("REVANCHE", "REMATCH"), true, false });
      m_buttons.push_back({ BackToLobbyTarget, 560.0f, ActionTop, 1040.0f, ActionBottom, tr("VOLTAR À SALA", "BACK TO THE ROOM"), true, false });
      leave = confirming ? tr("CONFIRMAR: FECHAR", "CONFIRM: CLOSE") : tr("FECHAR SALA", "CLOSE ROOM");
    }

    // 16/11 (map vote, NVCoop v22): at the round's end everyone votes the next arena; the host's REVANCHE / VOLTAR A SALA
    // takes the room there
    {
      uint8_t counts[3] = { };
      int mine = -1;
      if (hasMatch && snapshot.phase == VrMatchPhase::Finished && vrNetMatchArenaVotes(counts, mine)) {
        const VrMatchArena arenas[3] = { VrMatchArena::TheTops, VrMatchArena::UltraLuxe, VrMatchArena::Strip };
        for (uint32_t i = 0; i < 3; i++)
          m_buttons.push_back({ VoteTargets + int32_t(i), VoteLeft + (VoteWidth + VoteGap) * float(i), VoteTop,
            VoteLeft + (VoteWidth + VoteGap) * float(i) + VoteWidth, VoteBottom, std::string(), true, mine == int(i) });
        (void) arenas;
      }
    }

    m_buttons.push_back({ LeaveTarget, 1080.0f, ActionTop, 1480.0f, ActionBottom, leave, true, confirming });

    // 16/11 (MODWVR's scoreboard icons): each other human's row: MUTE (his voice here) and, for the host, KICK (twice)
    if (hasMatch && late == VrMatchLateJoin::None) {
      uint8_t self = vrNetMatchLocalId();
      bool kickArmed = m_kickUntil && int32_t(m_kickUntil - now) > 0;
      for (const RosterSlot& slot : rosterSlots(snapshot, float(Width), RosterTop, RosterRow, RosterRows)) {
        const VrMatchPlayer& player = snapshot.players[slot.index];
        if (player.bot || player.id == self || player.id >= 16)
          continue;
        float left = slot.x + slot.colWidth * 0.81f, right = slot.x + slot.colWidth;
        float split = host ? left + 0.5f * (right - left) : right;
        bool muted = vrNetPvpMuted(player.id);
        m_buttons.push_back({ MuteTargets + int32_t(player.id), left, slot.y - 16.0f, host ? split - 4.0f : right, slot.y + 16.0f,
          muted ? tr("MUDO", "MUTED") : "VOZ", true, muted });
        if (host)
          m_buttons.push_back({ KickTargets + int32_t(player.id), split + 4.0f, slot.y - 16.0f, right, slot.y + 16.0f,
            kickArmed && m_kickId == player.id ? tr("SIM?", "SURE?") : "KICK", true, kickArmed && m_kickId == player.id });
      }
    }
  }


  int32_t VrPvpScreen::hitAt(float x, float y) const {
    for (const Button& button : m_buttons)
      if (button.enabled && x >= button.l && x <= button.r && y >= button.t && y <= button.b)
        return button.target;

    return -1;
  }


  void VrPvpScreen::press(int32_t target) {
    m_drawn.clear();

    if (target == CloseTarget) {
      close("the close button");
      return;
    }

    if (isRoomRow(target)) {
      uint32_t row = uint32_t(target - RowTargets);
      if (row >= m_rooms.size())
        return;
      if (m_hasPicked && sameId(m_rooms[row].id, m_picked)) {
        m_hasPicked = false;
      } else {
        std::memcpy(m_picked, m_rooms[row].id, 8);
        m_hasPicked = true;
      }
      return;
    }

    if (target >= MuteTargets && target < MuteTargets + 16) {
      uint8_t id = uint8_t(target - MuteTargets);
      vrNetPvpSetMuted(id, !vrNetPvpMuted(id));
      return;
    }

    if (target >= KickTargets && target < KickTargets + 16) {
      uint8_t id = uint8_t(target - KickTargets);
      uint32_t now = GetTickCount();
      if (m_kickId != id || !m_kickUntil || int32_t(m_kickUntil - now) <= 0) {
        m_kickId = id;
        m_kickUntil = now + 3000;
        say(tr("APERTE DE NOVO PARA EXPULSAR.", "PRESS AGAIN TO KICK."), 3000, false);
        return;
      }
      m_kickUntil = 0;
      int result = vrNvcoopKick(id);
      Logger::info(str::format("VR: PvP: o host expulsou o jogador ", uint32_t(id), " (", result > 0 ? "na fila" : "recusado, ver NVCoop.log", ")"));
      say(result > 0 ? tr("JOGADOR EXPULSO.", "PLAYER KICKED.") : tr("NÃO FOI POSSÍVEL EXPULSAR.", "COULD NOT KICK."), 4000, result <= 0);
      return;
    }

    if (target >= KeyTargets && target < KeyTargets + 40) {
      uint32_t index = uint32_t(target - KeyTargets);
      char c = KeyRows[index / 10][index % 10];

      if (m_shift && c >= 'a' && c <= 'z')
        c = char(c - 'a' + 'A');

      m_draft = cleanName(m_draft + c);
      return;
    }

    switch (target) {
      case NameTarget:
        m_draft = m_name;
        m_shift = false;
        m_page = Page::Name;
        return;

      case ShiftTarget:
        m_shift = !m_shift;
        return;

      case SpaceTarget:
        if (!m_draft.empty() && m_draft.back() != ' ')
          m_draft += ' ';
        return;

      case EraseTarget:
        eraseLast(m_draft);
        return;

      case PasteTarget: {
        std::string text = clipboardText();
        if (cleanName(text).empty()) {
          say(tr("NADA DE TEXTO PARA COLAR (COPIE NO PC)", "NO TEXT TO PASTE (COPY IT ON THE PC)"), 5000, true);
          return;
        }
        m_draft = cleanName(m_draft + text);
        return;
      }

      case NameOkTarget: {
        std::string name = cleanName(m_draft);
        if (name.empty())
          return;
        m_name = name;
        saveName();
        m_page = Page::Browser;
        say(str::format(tr("NOME: ", "NAME: "), upper(codePage(m_name))), 3000, false);
        return;
      }

      case NameCancelTarget:
        m_page = Page::Browser;
        return;

      case RefreshTarget:
        refresh(true);
        say(str::format(m_rooms.size(), tr(" SALA(S) PVP ACHADA(S)", " PVP ROOM(S) FOUND")), 3000, false);
        return;

      case CreateTarget:
        m_page = Page::Create;
        return;

      case BackTarget:
        m_page = Page::Browser;
        return;

      case ArsenalTarget:
        m_page = Page::Arsenal;
        return;

      case ArsenalBackTarget:
        m_page = Page::Session;
        return;

      case ArsenalTabPrimary: case ArsenalTabPistol: case ArsenalTabSpecial:
        m_arsenalTab = target == ArsenalTabSpecial ? 2 : target == ArsenalTabPistol ? 1 : 0;
        return;

      case SpecialCardTargets: case SpecialCardTargets + 1: case SpecialCardTargets + 2: {
        const uint8_t kind = uint8_t(target - SpecialCardTargets + 1);
        if (!vrNetMatchBuySpecial(kind))
          say(tr("ESPECIAL RECUSADO. VEJA O LOG PVP.", "SPECIAL REFUSED. CHECK THE PVP LOG."), 5000, true);
        else if (vrNvcoopRole() == 2)
          say(tr("PEDIDO ENVIADO AO HOST; AGUARDE A CONFIRMACAO.", "REQUEST SENT TO HOST; WAIT FOR CONFIRMATION."), 3500, false);
        else
          say(kind == VrMatchSpecialPowerArmor ? tr("ARMADURA ATÔMICA COMPRADA: ABERTA NA SUA FRENTE, APERTE A NELA.", "POWER ARMOR BOUGHT: OPEN IN FRONT OF YOU, PRESS A AT IT.")
            : kind == VrMatchSpecialBt ? tr("BT COMPRADO: MARCADOR NO COLDRE 5.", "BT BOUGHT: MARKER IN HOLSTER 5.")
                                       : tr("VERTIBIRD COMPRADO: SINALIZADOR NO COLDRE 5.", "VERTIBIRD BOUGHT: FLARE IN HOLSTER 5."), 3500, false);
        return;
      }

      case ModTargets: case ModTargets + 1: case ModTargets + 2: {
        const uint8_t slot = m_arsenalTab == 1 ? 1 : 0;
        bool ok = vrNetMatchBuyMod(slot, uint8_t(target - ModTargets));
        say(ok ? tr("ACESSÓRIO COMPRADO: VALE NESTA ARMA ATÉ O FIM DA PARTIDA.", "ATTACHMENT BOUGHT: ON THIS WEAPON UNTIL THE MATCH ENDS.")
               : tr("ACESSÓRIO RECUSADO (CRÉDITOS / JÁ TEM). VEJA O LOG PVP.", "ATTACHMENT REFUSED (CREDITS / OWNED). CHECK THE PVP LOG."), 3500, !ok);
        return;
      }

      case CardTargets: case CardTargets + 1: case CardTargets + 2: case CardTargets + 3: case CardTargets + 4: case CardTargets + 5:
      case CardTargets + 6: case CardTargets + 7: case CardTargets + 8: case CardTargets + 9:
      case PistolCardTargets: case PistolCardTargets + 1: case PistolCardTargets + 2: case PistolCardTargets + 3:
      case PistolCardTargets + 4: case PistolCardTargets + 5:
      case ArsenalWeaponTarget0: case ArsenalWeaponTarget0 + 1: {
        const uint8_t slot = target >= PistolCardTargets && target < PistolCardTargets + int32_t(ArsenalCards) ? 1 : 0;
        const uint8_t choice = uint8_t(slot ? target - PistolCardTargets : target >= CardTargets ? target - CardTargets : target - ArsenalWeaponTarget0);
        VrMatchSnapshot snapshot;
        const VrMatchPlayer* player = nullptr;
        if (vrNetMatchSnapshot(snapshot)) {
          uint8_t self = vrNetMatchLocalId();
          for (uint32_t i = 0; i < snapshot.playerCount; ++i)
            if (!snapshot.players[i].bot && snapshot.players[i].id == self) { player = &snapshot.players[i]; break; }
        }
        const VrMatchWeaponOption* option = !player ? nullptr
          : slot ? vrMatchPistolOption(choice) : vrMatchWeaponOption(player->playerClass, choice);
        bool owned = player && (slot ? vrMatchPistolOwned(*player, choice) : vrMatchPrimaryOwned(*player, player->playerClass, choice));
        if (!vrNetMatchBuyWeapon(slot, choice)) {
          say(player && option && !owned && player->credits < option->price
              ? tr("CRÉDITOS INSUFICIENTES. GANHE CRÉDITOS ELIMINANDO OPONENTES.", "NOT ENOUGH CREDITS. EARN CREDITS BY ELIMINATING OPPONENTS.")
              : tr("COMPRA/EQUIPAMENTO RECUSADO. VEJA O LOG PVP.", "PURCHASE/EQUIP REFUSED. CHECK THE PVP LOG."), 5000, true);
        } else if (vrNvcoopRole() == 2) {
          say(tr("PEDIDO ENVIADO AO HOST; AGUARDE A CONFIRMAÇÃO.", "REQUEST SENT TO HOST; WAIT FOR CONFIRMATION."), 3500, false);
        } else {
          say(!owned ? tr("ARMA DESBLOQUEADA E EQUIPADA.", "WEAPON UNLOCKED AND EQUIPPED.")
                                    : tr("ARMA EQUIPADA.", "WEAPON EQUIPPED."), 3500, false);
        }
        return;
      }

      case ModeTarget:
        // 16/11: TDM -> FFA -> King of the Hill (needs NVCoop API 21) -> TDM; 17/11: -> CTF (24) -> Elimination (26) -> Horde (27) -> Juggernaut (28)
        m_settings.mode = nextMode(m_settings.mode);
        Logger::info(str::format("VR: PvP: Criar partida: modo ", uint32_t(m_settings.mode)));
        m_settings.scoreLimit = m_settings.mode == VrMatchMode::CaptureTheFlag ? VrMatchCtfScoreLimit
                              : m_settings.mode == VrMatchMode::Elimination ? VrMatchEliminationScoreLimit
                              : m_settings.mode == VrMatchMode::Horde ? VrMatchHordeScoreLimit
                              : m_settings.mode == VrMatchMode::Juggernaut ? VrMatchJuggernautScoreLimit
                              : m_settings.mode == VrMatchMode::KingOfTheHill ? VrMatchKothScoreLimit
                              : vrMatchTeamMode(m_settings.mode) ? VrMatchTeamKillLimit : VrMatchFreeForAllKillLimit;
        return;

      case ArenaTarget:
        m_settings.arena = m_settings.arena == VrMatchArena::TheTops ? VrMatchArena::UltraLuxe
                         : m_settings.arena == VrMatchArena::UltraLuxe ? VrMatchArena::Strip : VrMatchArena::TheTops;
        return;

      case DifficultyTarget:
        m_settings.botDifficulty = uint8_t((m_settings.botDifficulty + 1) % 3);
        return;

      case BotsMinus: case BotsPlus:
        m_settings.botCount = uint8_t(std::clamp<int>(int(m_settings.botCount) + (target == BotsPlus ? 1 : -1), 0, int(VrMatchBotLimit)));
        m_settings.botsEnabled = m_settings.botCount != 0;
        return;

      case TimeMinus: case TimePlus:
        m_settings.timeLimitSeconds = step(TimeChoices, m_settings.timeLimitSeconds, target == TimePlus ? 1 : -1);
        return;

      case ScoreMinus: case ScorePlus:
        m_settings.scoreLimit = m_settings.mode == VrMatchMode::CaptureTheFlag
          ? uint16_t(std::clamp<int>(int(m_settings.scoreLimit) + (target == ScorePlus ? 1 : -1), 1, 10))
          : m_settings.mode == VrMatchMode::Elimination   // rounds to win: 1..5 (best of 1..9)
          ? uint16_t(std::clamp<int>(int(m_settings.scoreLimit) + (target == ScorePlus ? 1 : -1), 1, 5))
          : m_settings.mode == VrMatchMode::Horde
          ? VrMatchHordeScoreLimit
          : m_settings.mode == VrMatchMode::Juggernaut
          ? uint16_t(std::clamp<int>(int(m_settings.scoreLimit) + (target == ScorePlus ? 5 : -5), 10, 100))
          : m_settings.mode == VrMatchMode::KingOfTheHill
          ? step(KothScores, m_settings.scoreLimit, target == ScorePlus ? 1 : -1)
          : vrMatchTeamMode(m_settings.mode)
          ? step(TdmScores, m_settings.scoreLimit, target == ScorePlus ? 1 : -1)
          : step(FfaScores, m_settings.scoreLimit, target == ScorePlus ? 1 : -1);
        return;

      case MaxMinus: case MaxPlus:
        m_settings.maxPlayers = uint8_t(std::clamp<int>(int(m_settings.maxPlayers) + (target == MaxPlus ? 1 : -1), 2, int(VrMatchPlayerLimit)));
        return;

      case CreateGoTarget: {
        if (!m_atMainMenu) {
          say(tr("O PVP COMEÇA NO MENU PRINCIPAL (SALVE A CAMPANHA E SAIA PARA O MENU).", "PVP STARTS AT THE MAIN MENU (SAVE YOUR CAMPAIGN AND QUIT TO THE MENU)."), 8000, true);
          return;
        }
        VrNvcoopPvpRoom room = { };
        room.mode = m_settings.mode == VrMatchMode::FreeForAll ? 2 : 1;
        room.arena = uint32_t(m_settings.arena);
        room.maxPlayers = m_settings.maxPlayers;
        room.bots = m_settings.botsEnabled ? m_settings.botCount : 0;
        room.timeLimitSeconds = m_settings.timeLimitSeconds;
        room.scoreLimit = m_settings.scoreLimit;
        std::string name = str::format("PVP ", modeShort(room.mode), " - ", arenaName(m_settings.arena));
        std::strncpy(room.name, name.c_str(), sizeof(room.name) - 1);
        if (m_name.empty()) {
          say(tr("DIGITE SEU NOME PRIMEIRO.", "TYPE YOUR NAME FIRST."), 5000, true);
          return;
        }
        // NVCoop's order: name, class, then the room
        vrNvcoopSetPvpPlayerName(m_name);
        vrNvcoopSetPvpPlayerClass(uint32_t(m_preferredClass));
        vrNetPvpSetHostSettings(m_settings);
        if (vrNvcoopHostPvp(room)) {
          m_page = Page::Session;
          say(tr("CARREGANDO O PERSONAGEM PVP E ABRINDO A SALA...", "LOADING THE PVP CHARACTER AND OPENING THE ROOM..."), 8000, false);
          Logger::info(str::format("VR: PvP: Criar partida: ", modeShort(room.mode), ", ", arenaName(m_settings.arena), ", bots ", room.bots,
            ", ", room.timeLimitSeconds / 60, " min, meta ", room.scoreLimit, ", até ", room.maxPlayers, " jogadores"));
        } else {
          VrNvcoopPvpStatus status;
          vrNvcoopGetPvpStatus(status);
          say(status.errorText[0] ? upper(codePage(status.errorText))
                                  : tr("O NEW VEGAS CO-OP RECUSOU CRIAR A PARTIDA.", "NEW VEGAS CO-OP REFUSED TO CREATE THE MATCH."), 10000, true);
        }
        return;
      }

      case JoinTarget: {
        const VrNvcoopPvpRoomInfo* room = nullptr;
        for (const VrNvcoopPvpRoomInfo& r : m_rooms)
          if (m_hasPicked && sameId(r.id, m_picked))
            room = &r;
        if (!room)
          return;
        if (room->locked) {
          say(tr("SALA COM SENHA: AINDA NÃO SUPORTADO.", "PASSWORD ROOMS ARE NOT SUPPORTED YET."), 6000, true);
          return;
        }
        if (m_name.empty()) {
          say(tr("DIGITE SEU NOME PRIMEIRO.", "TYPE YOUR NAME FIRST."), 5000, true);
          return;
        }
        // NVCoop's order: name, class, then the room
        vrNvcoopSetPvpPlayerName(m_name);
        vrNvcoopSetPvpPlayerClass(uint32_t(m_preferredClass));
        if (vrNvcoopJoinPvpRoom(room->id, "")) {
          m_page = Page::Session;
          say(tr("ENTRANDO NA SALA PVP...", "JOINING THE PVP ROOM..."), 8000, false);
        } else {
          VrNvcoopPvpStatus status;
          vrNvcoopGetPvpStatus(status);
          say(status.errorText[0] ? upper(codePage(status.errorText))
                                  : tr("O NEW VEGAS CO-OP RECUSOU A ENTRADA.", "NEW VEGAS CO-OP REFUSED TO JOIN."), 10000, true);
        }
        return;
      }

      case ClassTarget0: case ClassTarget0 + 1: case ClassTarget0 + 2: {
        const VrMatchClass classes[3] = { VrMatchClass::Assault, VrMatchClass::Shotgun, VrMatchClass::Sniper };
        m_preferredClass = classes[target - ClassTarget0];
        if (!vrNetMatchSetClass(classes[target - ClassTarget0]))
          say(tr("NÃO FOI POSSÍVEL TROCAR A CLASSE.", "COULD NOT CHANGE THE CLASS."), 5000, true);
        return;
      }

      case TeamTarget: {
        VrMatchSnapshot snapshot;
        if (!vrNetMatchSnapshot(snapshot))
          return;
        uint8_t self = vrNetMatchLocalId();
        VrMatchTeam current = VrMatchTeam::NCR;
        for (uint32_t i = 0; i < snapshot.playerCount; i++)
          if (!snapshot.players[i].bot && snapshot.players[i].id == self)
            current = snapshot.players[i].team;
        VrMatchTeam wanted = current == VrMatchTeam::NCR ? VrMatchTeam::Legion : VrMatchTeam::NCR;
        if (!vrNetMatchSetTeam(wanted))
          say(tr("EQUIPES DESEQUILIBRADAS: TROCA RECUSADA.", "TEAMS WOULD BE UNEVEN: CHANGE REFUSED."), 5000, true);
        return;
      }

      case MicTarget: {
        bool hasApi = vrNvcoopHasPanel();
        bool wantOn = hasApi ? (vrNvcoopGetMic() & VrNvcoopMicOn) == 0 : vrVoiceMuted();
        if (hasApi)
          vrNvcoopSetMic(wantOn);
        vrVoiceSetMuted(!wantOn);
        Logger::info(str::format("VR: PvP: microfone ", wantOn ? "ligado" : "desligado", " (voz do co-op e do FNVVR)"));
        return;
      }

      case JoinNcrTarget: case JoinLegionTarget:
        if (!vrNetMatchSetTeam(target == JoinNcrTarget ? VrMatchTeam::NCR : VrMatchTeam::Legion))
          say(tr("NÃO FOI POSSÍVEL ESCOLHER A EQUIPE.", "COULD NOT PICK THE TEAM."), 5000, true);
        return;

      case LateSpawnTarget:
        if (!vrNetMatchLateSpawn())
          say(tr("O PEDIDO NÃO CHEGOU AO HOST. TENTE DE NOVO.", "THE REQUEST DID NOT REACH THE HOST. TRY AGAIN."), 5000, true);
        else
          say(tr("ENTRANDO NA PARTIDA...", "JOINING THE MATCH..."), 3000, false);
        return;

      case ReadyTarget:
        vrNetMatchSetReady(!vrNetMatchLocalReady());
        return;

      case StartTarget:
        if (!vrNetMatchStart())
          say(errorText(vrNetMatchRuntimeStatus().error).empty() ? tr("NÃO FOI POSSÍVEL INICIAR.", "COULD NOT START.")
                                                                   : errorText(vrNetMatchRuntimeStatus().error), 6000, true);
        return;

      case RetryTarget:
        if (!vrNetMatchRetryTravel())
          say(tr("NÃO FOI POSSÍVEL TENTAR DE NOVO.", "COULD NOT RETRY."), 5000, true);
        return;

      case CancelTarget:
        if (vrNetMatchCancelTravel())
          say(tr("INÍCIO CANCELADO: DE VOLTA AO LOBBY.", "START CANCELLED: BACK TO THE LOBBY."), 5000, false);
        return;

      case VoteTargets: case VoteTargets + 1: case VoteTargets + 2: {
        VrMatchArena arena = VrMatchArena(target - VoteTargets);
        bool sent = vrNetMatchVoteArena(arena);
        Logger::info(str::format("VR: PvP: voto de arena ", uint32_t(target - VoteTargets), sent ? " enviado" : " recusado"));
        say(sent ? str::format(tr("VOTO: ", "VOTE: "), arenaName(arena)) : tr("VOTO RECUSADO.", "VOTE REFUSED."), 3000, !sent);
        return;
      }

      case RematchTarget:
        Logger::info("VR: PvP: fim da partida: o host escolheu REVANCHE");
        if (vrNetPvpRewardEnding()) {
          vrNetMatchRematch();
          say(tr("AGUARDE: ENCERRANDO A RECOMPENSA (SAINDO DO BT/VERTIBIRD). APERTE DE NOVO EM SEGUIDA.",
                 "WAIT: ENDING THE REWARD (LEAVING BT/VERTIBIRD). PRESS AGAIN IN A MOMENT."), 5000, false);
          return;
        }
        if (!vrNetMatchRematch())
          say(tr("NÃO FOI POSSÍVEL ABRIR A REVANCHE.", "COULD NOT OPEN THE REMATCH."), 5000, true);
        return;

      case BackToLobbyTarget:
        Logger::info("VR: PvP: fim da partida: o host escolheu VOLTAR À SALA");
        if (vrNetPvpRewardEnding()) {
          vrNetMatchBackToLobby();
          say(tr("AGUARDE: ENCERRANDO A RECOMPENSA (SAINDO DO BT/VERTIBIRD). APERTE DE NOVO EM SEGUIDA.",
                 "WAIT: ENDING THE REWARD (LEAVING BT/VERTIBIRD). PRESS AGAIN IN A MOMENT."), 5000, false);
          return;
        }
        if (!vrNetMatchBackToLobby())
          say(tr("NÃO FOI POSSÍVEL VOLTAR À SALA.", "COULD NOT GO BACK TO THE ROOM."), 5000, true);
        return;

      case LeaveTarget: {
        uint32_t now = GetTickCount();
        if (!m_leaveConfirmUntil || int32_t(m_leaveConfirmUntil - now) <= 0) {
          m_leaveConfirmUntil = now + 3000;
          say(tr("APERTE DE NOVO PARA SAIR (VOLTA AO MENU PRINCIPAL, SEM SALVAR).", "PRESS AGAIN TO LEAVE (BACK TO THE MAIN MENU, NO SAVE)."), 3000, false);
          return;
        }
        m_leaveConfirmUntil = 0;
        // 16/11: FECHAR SALA / SAIR wait for a killstreak reward's end (out of BT / the Vertibird first)
        if (vrNetPvpRewardEnding()) {
          vrNetPvpEndRewards("fechar sala / sair");
          say(tr("AGUARDE: SAINDO DO BT/VERTIBIRD E ENCERRANDO A RECOMPENSA. APERTE SAIR DE NOVO EM SEGUIDA.",
                 "WAIT: LEAVING BT/VERTIBIRD AND ENDING THE REWARD. PRESS LEAVE AGAIN IN A MOMENT."), 5000, false);
          return;
        }
        {
          VrMatchSnapshot ended;
          if (vrNetMatchSnapshot(ended) && ended.phase == VrMatchPhase::Finished)
            Logger::info(vrNvcoopRole() == 1 ? "VR: PvP: fim da partida: o host escolheu FECHAR SALA (todos voltam ao menu principal)"
                                             : "VR: PvP: fim da partida: o convidado escolheu SAIR");
        }
        bool taken = vrNetPvpLeave();
        m_closeWhenLeft = taken;
        m_resume = false;
        say(taken ? tr("SAINDO DO PVP...", "LEAVING PVP...") : tr("O NEW VEGAS CO-OP RECUSOU A SAÍDA.", "NEW VEGAS CO-OP REFUSED TO LEAVE."), 6000, !taken);
        return;
      }

      default:
        return;
    }
  }


  std::string VrPvpScreen::statusLine(bool& error) const {
    error = false;

    if (!m_message.empty() && int32_t(m_messageUntil - GetTickCount()) > 0) {
      error = m_messageError;
      return m_message;
    }

    if (!vrNetMatchEnabled()) {
      error = true;
      return tr("PVP DESLIGADO NA CONFIGURAÇÃO (D3D9.VRMATCHMODES = FALSE).", "PVP IS OFF IN THE SETTINGS (D3D9.VRMATCHMODES = FALSE).");
    }

    if (!m_hasApi) {
      error = true;
      return tr("O NEW VEGAS CO-OP INSTALADO NÃO TEM PVP (API 13). ATUALIZE OS DOIS MODS.",
                "THE INSTALLED NEW VEGAS CO-OP HAS NO PVP (API 13). UPDATE BOTH MODS.");
    }

    if (m_pvp.phase == VrNvcoopPvpError || m_pvp.errorCode) {
      error = true;
      return m_pvp.errorText[0] ? upper(codePage(m_pvp.errorText)) : str::format(tr("ERRO DO NEW VEGAS CO-OP ", "NEW VEGAS CO-OP ERROR "), m_pvp.errorCode);
    }

    if (m_page == Page::Session || m_page == Page::Arsenal) {
      VrMatchRuntimeStatus runtime = vrNetMatchRuntimeStatus();
      std::string text = errorText(runtime.error);
      if (!text.empty() && runtime.error != VrMatchError::NotReady) {
        error = true;
        return text;
      }
    }

    if (!m_atMainMenu && m_page != Page::Session && m_page != Page::Arsenal)
      return tr("CRIAR E ENTRAR SÓ NO MENU PRINCIPAL. A CAMPANHA NUNCA É CARREGADA NEM SALVA PELO PVP.",
                "CREATE AND JOIN ONLY AT THE MAIN MENU. PVP NEVER LOADS OR SAVES YOUR CAMPAIGN.");

    return tr("GATILHO: ESCOLHER     B: FECHAR", "TRIGGER: SELECT     B: CLOSE");
  }


  // The roster: TDM, NCR left and Legion right; FFA, by kills, left column then right
  void VrPvpScreen::rosterRows(VrPaintList& list, const VrMatchSnapshot& snapshot, float top, float rowHeight,
      uint32_t rowsPerColumn, float scale, bool actions) const {
    const VrPaintFont* font = m_images.font();
    if (!font)
      return;

    VrNvcoopPanelInfo info = { };
    VrNvcoopPanelPlayer names[16] = { };
    uint32_t nameCount = std::min(vrNvcoopGetPanel(info, names, 16), 16u);
    uint8_t self = vrNetMatchLocalId();
    bool warmup = snapshot.phase == VrMatchPhase::Warmup;
    bool tdm = vrMatchTeamMode(snapshot.mode);

    for (const RosterSlot& slot : rosterSlots(snapshot, float(list.width()), top, rowHeight, rowsPerColumn)) {
      const VrMatchPlayer& player = snapshot.players[slot.index];
      float x = slot.x, y = slot.y;
      // 16/11: fixed columns for every row (name 0-40 %, class 42-62 %, K/D ending at 80 %, the MUDO/KICK buttons 81-100 %)
      float cw = slot.colWidth;

      std::string name;
      if (!player.bot && player.id == self)
        name = m_name.empty() ? tr("VOCÊ", "YOU") : str::format(upper(codePage(m_name)), tr(" (VOCÊ)", " (YOU)"));
      for (uint32_t n = 0; name.empty() && !player.bot && n < nameCount; n++)
        if (names[n].id == player.id)
          name = upper(codePage(names[n].name));
      if (name.empty())
        name = player.bot ? str::format("BOT ", uint32_t(player.id - VrMatchBotIdFirst + 1))
                          : str::format(tr("JOGADOR ", "PLAYER "), uint32_t(player.id));
      if (player.bot)
        name += " (BOT)";

      const VrColour& colour = !player.connected ? Faint : (!player.bot && player.id == self) ? Amber : Dim;
      std::string lead = !tdm ? teamName(player.team).substr(0, 1) + " " : std::string();
      textAt(list, *font, lead + name, x, y, scale, cw * 0.40f, 0, colour);
      textAt(list, *font, className(player.playerClass), x + cw * 0.42f, y, scale * 0.9f, cw * 0.20f, 0, colour);
      std::string right = player.joining ? tr("ESCOLHENDO", "CHOOSING")
                        : warmup ? (player.bot ? std::string("BOT") : player.ready || player.id == 0 ? tr("PRONTO", "READY") : std::string("-"))
                                 : str::format(player.kills, " / ", player.deaths);
      textAt(list, *font, right, x + cw * (actions ? 0.80f : 1.0f), y, scale, cw * 0.16f, 2, colour);
    }
  }


  void VrPvpScreen::paint() {
    const VrPaintFont* font = m_images.font();
    uint32_t now = GetTickCount();
    bool error = false;
    std::string status = statusLine(error);

    VrMatchSnapshot snapshot;
    bool hasMatch = (m_page == Page::Session || m_page == Page::Arsenal) && vrNetMatchSnapshot(snapshot);

    std::string state = str::format(int(m_page), "|", m_hover, "|", status, "|", english() ? 1 : 0, "|", m_atMainMenu ? 1 : 0, "|",
      m_pvp.phase, "|", m_hasApi ? 1 : 0, "|", font ? 1 : 0, "|", int(m_settings.mode), int(m_settings.arena), int(m_settings.botCount),
      "|", m_settings.timeLimitSeconds, "|", m_settings.scoreLimit, "|", int(m_settings.maxPlayers), "|", m_hasPicked ? 1 : 0,
      "|", m_page == Page::Name ? m_draft + ((now / 500) % 2 ? "_" : " ") : std::string(),
      "|", m_page == Page::Arsenal ? (vrNetPvpSpecialCooldownMs() + 999) / 1000 : 0u);
    for (const Button& button : m_buttons)
      state += str::format("|", button.target, button.enabled ? 1 : 0, button.selected ? 1 : 0, button.label);
    for (const VrNvcoopPvpRoomInfo& room : m_rooms)
      state += str::format("|", room.name, room.players, room.maxPlayers, room.pingMs);
    if (hasMatch) {
      uint32_t lateMs = 0;
      VrMatchLateJoin late = vrNetMatchLateJoin(lateMs);
      state += str::format("|m", snapshot.revision, "|", snapshot.roundId, "|", int(late), "|", (lateMs + 999) / 1000,
        "|", snapshot.phase == VrMatchPhase::Finished ? (vrNetMatchFinishedMsLeft() + 999) / 1000 : 0u);
    }

    if (state == m_drawn)
      return;

    m_drawn = state;
    float w = float(Width), h = float(Height);
    m_list.clear();
    outline(m_list, 0.0f, 0.0f, w, h, 24.0f, 4.0f, Dim, Black);
    m_list.fillRect(Left, 128.0f, Right, 130.0f, Dim);

    if (font) {
      std::string page = m_page == Page::Browser ? tr("PARTIDAS PVP", "PVP MATCHES")
                       : m_page == Page::Create ? tr("CRIAR PARTIDA", "CREATE MATCH")
                       : m_page == Page::Name ? tr("SEU NOME NO PVP", "YOUR PVP NAME")
                       : m_page == Page::Arsenal ? tr("ARSENAL DA PARTIDA", "MATCH ARSENAL")
                       : tr("SALA PVP", "PVP ROOM");
      textAt(m_list, *font, "MCASSADOR VR (TM) - PVP", 0.5f * w, 50.0f, 1.0f, 1200.0f, 1, Amber);
      textAt(m_list, *font, page, 0.5f * w, 98.0f, 0.8f, 1200.0f, 1, Dim);
    }

    // Every button of the table, then each page's texts beside them
    for (const Button& button : m_buttons) {
      bool hover = m_hover == button.target && button.enabled;
      bool row = isRoomRow(button.target);
      if (row && !hover && !button.selected)
        continue;
      outline(m_list, button.l, button.t, button.r, button.b, row ? 10.0f : 14.0f, button.selected || hover ? 4.0f : 2.0f,
        !button.enabled ? Faint : button.selected || hover ? Amber : Dim, hover ? Lit : Black);
      if (font && !button.label.empty())
        textAt(m_list, *font, button.label, 0.5f * (button.l + button.r), 0.5f * (button.t + button.b), 0.8f,
          button.r - button.l - 24.0f, 1, button.enabled ? Amber : Faint);
    }

    if (font && m_page == Page::Browser) {
      textAt(m_list, *font, tr("SALA", "ROOM"), Left + 20.0f, RoomHeaderY, 0.55f, 500.0f, 0, Dim);
      textAt(m_list, *font, tr("MODO", "MODE"), 700.0f, RoomHeaderY, 0.55f, 150.0f, 0, Dim);
      textAt(m_list, *font, "ARENA", 870.0f, RoomHeaderY, 0.55f, 250.0f, 0, Dim);
      textAt(m_list, *font, tr("JOGADORES", "PLAYERS"), 1150.0f, RoomHeaderY, 0.55f, 180.0f, 0, Dim);
      textAt(m_list, *font, "PING", Right - 20.0f, RoomHeaderY, 0.55f, 120.0f, 2, Dim);

      if (m_rooms.empty())
        textAt(m_list, *font, m_hasApi ? tr("NENHUMA PARTIDA PVP ABERTA. CRIE UMA.", "NO PVP MATCHES OPEN. CREATE ONE.") : std::string("-"),
          0.5f * w, 420.0f, 1.0f, 1300.0f, 1, Amber);

      // 16/11 (item 5): the PvP profile (its own file; titles only, no power) and the last matches
      {
        VrPvpProfileSummary profile = vrPvpProfileGet();
        const char* const titles[4][2] = { { "RECRUTA", "RECRUIT" }, { "SOLDADO", "SOLDIER" }, { "VETERANO", "VETERAN" }, { "LENDA", "LEGEND" } };
        textAt(m_list, *font, str::format(tr("NÍVEL ", "LEVEL "), profile.level, " ", tr(titles[profile.title][0], titles[profile.title][1]),
          " - ", profile.xp % 1000, "/1000 XP"), Right - 90.0f, 98.0f, 0.55f, 420.0f, 2, Amber);
        if (m_rooms.size() <= 4 && !profile.history.empty()) {
          textAt(m_list, *font, str::format(tr("ÚLTIMAS PARTIDAS (", "LAST MATCHES ("), profile.matches, tr(" NO TOTAL, ", " IN ALL, "),
            profile.wins, tr(" VITÓRIAS)", " WINS)")), Left + 20.0f, 520.0f, 0.5f, 900.0f, 0, Dim);
          for (uint32_t i = 0; i < profile.history.size() && i < 3; i++)
            textAt(m_list, *font, profile.history[i], Left + 20.0f, 552.0f + 28.0f * float(i), 0.48f, 900.0f, 0, Dim);
        }
      }

      for (uint32_t i = 0; i < m_rooms.size(); i++) {
        const VrNvcoopPvpRoomInfo& room = m_rooms[i];
        float y = RoomsTop + 62.0f * float(i) + 27.0f;
        std::string name = upper(codePage(std::string(room.name, strnlen(room.name, sizeof(room.name)))));
        textAt(m_list, *font, (room.locked ? "* " : "") + (name.empty() ? std::string("?") : name), Left + 20.0f, y, 0.75f, 540.0f, 0, Amber);
        textAt(m_list, *font, modeShort(room.mode), 700.0f, y, 0.75f, 150.0f, 0, Amber);
        textAt(m_list, *font, arenaName(room.arena == 2 ? VrMatchArena::Strip : room.arena == 1 ? VrMatchArena::UltraLuxe : VrMatchArena::TheTops),
          870.0f, y, 0.75f, 250.0f, 0, Amber);
        textAt(m_list, *font, str::format(room.players, " / ", room.maxPlayers, room.phase == VrNvcoopPvpMatch ? tr(" (JOGANDO)", " (PLAYING)") : std::string()),
          1150.0f, y, 0.75f, 200.0f, 0, Amber);
        textAt(m_list, *font, room.pingMs ? str::format(room.pingMs, " MS") : std::string("-"), Right - 20.0f, y, 0.7f, 120.0f, 2, Dim);
      }
    }

    if (font && m_page == Page::Name) {
      // The draft as typed (the keys are buttons of the table)
      outline(m_list, 105.0f, 145.0f, 1495.0f, 220.0f, 12.0f, 3.0f, Dim, Black);
      std::string shown = upper(codePage(m_draft)) + ((now / 500) % 2 ? "_" : " ");
      textAt(m_list, *font, shown, 125.0f, 182.0f, 0.9f, 1350.0f, 0, Amber);
    }

    if (font && m_page == Page::Create) {
      const float rows[6] = { 200.0f, 280.0f, 360.0f, 440.0f, 520.0f, 600.0f };
      const std::string labels[6] = { tr("MODO", "MODE"), "ARENA", tr("BOTS", "BOTS"), tr("TEMPO", "TIME"),
        m_settings.mode == VrMatchMode::KingOfTheHill ? tr("META (SEGUNDOS NA ZONA)", "GOAL (SECONDS IN THE ZONE)")
        : m_settings.mode == VrMatchMode::Elimination ? tr("RODADAS PARA VENCER", "ROUNDS TO WIN")
        : m_settings.mode == VrMatchMode::Horde ? tr("META (SEM: ATÉ TODOS CAÍREM)", "GOAL (NONE: UNTIL ALL ARE DOWN)")
        : m_settings.mode == VrMatchMode::Juggernaut ? tr("META (PONTOS: ABATES + 1 A CADA 10 S DE BT)", "GOAL (POINTS: KILLS + 1 PER 10 S IN THE BT)")
        : vrMatchTeamMode(m_settings.mode) ? tr("META DA EQUIPE", "TEAM SCORE LIMIT") : tr("META (ELIMINAÇÕES)", "SCORE LIMIT (KILLS)"),
        tr("JOGADORES (MÁX.)", "PLAYERS (MAX)") };
      for (uint32_t i = 0; i < 6; i++)
        textAt(m_list, *font, labels[i], Left + 40.0f, rows[i], 0.8f, 520.0f, 0, Amber);
      const std::string values[4] = {
        m_settings.botCount ? str::format(uint32_t(m_settings.botCount), vrMatchTeamMode(m_settings.mode) ? tr(" (DIVIDIDOS NAS EQUIPES)", " (SPLIT ACROSS TEAMS)") : std::string())
                            : tr("DESLIGADOS", "OFF"),
        str::format(m_settings.timeLimitSeconds / 60, " MIN"),
        str::format(m_settings.scoreLimit),
        str::format(uint32_t(m_settings.maxPlayers)) };
      for (uint32_t i = 0; i < 4; i++)
        textAt(m_list, *font, values[i], 1050.0f, rows[2 + i], 0.8f, 470.0f, 1, Amber);
      textAt(m_list, *font, tr("DIFICULDADE DOS BOTS", "BOT DIFFICULTY"), Left + 40.0f, 680.0f, 0.8f, 560.0f, 0, Amber);
      textAt(m_list, *font, vrNvcoopHasPvp20() ? tr("O HOST CARREGA O PERSONAGEM PVP (SAVE PRÓPRIO) E ABRE A SALA NA ARENA.",
                                                 "THE HOST LOADS THE PVP CHARACTER (ITS OWN SAVE) AND OPENS THE ROOM IN THE ARENA.")
                                               : tr("DIFICULDADE: PRECISA DO NVCOOP COM API 20.", "DIFFICULTY NEEDS NVCOOP API 20."),
        0.5f * w, 735.0f, 0.5f, 1300.0f, 1, Dim);
    }

    if (font && m_page == Page::Arsenal) {
      const VrMatchPlayer* player = nullptr;
      if (hasMatch) {
        uint8_t self = vrNetMatchLocalId();
        for (uint32_t i = 0; i < snapshot.playerCount; ++i)
          if (!snapshot.players[i].bot && snapshot.players[i].id == self) { player = &snapshot.players[i]; break; }
      }

      // The credits by the title, top right
      if (player)
        textAt(m_list, *font, str::format(tr("ABATES ", "KILLS "), uint32_t(player->kills), tr("   -   CRÉDITOS ", "   -   CREDITS "),
          uint32_t(player->credits)), Right - 90.0f, 98.0f, 0.62f, 420.0f, 2, Amber);

      // The team card (no live 3D model of the character: too heavy for this panel; his team and kit instead)
      outline(m_list, 120.0f, CardsTop, 520.0f, CardsTop + 2.0f * CardHeight + CardGap, 16.0f, 3.0f, Dim, Black);
      if (player) {
        bool legion = player->team == VrMatchTeam::Legion;
        m_list.fillRoundedRect(136.0f, CardsTop + 16.0f, 504.0f, CardsTop + 150.0f, 12.0f,
          legion ? VrColour { 0.45f, 0.08f, 0.06f, 1.0f } : VrColour { 0.10f, 0.18f, 0.32f, 1.0f });
        textAt(m_list, *font, snapshot.mode == VrMatchMode::FreeForAll ? str::format(tr("VISUAL ", "LOOK "), teamName(player->team)) : teamName(player->team),
          320.0f, CardsTop + 70.0f, 1.3f, 340.0f, 1, Amber);
        textAt(m_list, *font, className(player->playerClass), 320.0f, CardsTop + 120.0f, 0.8f, 340.0f, 1, Amber);
        m_list.drawTextBlock(*font, classKit(player->playerClass), 320.0f, CardsTop + 230.0f, 340.0f, 0.62f, 0.5f, 4, Dim);
        textAt(m_list, *font, str::format(tr("+ GRANADA, ", "+ GRENADE, "), pistolName(player->pistolChoice), tr(" E FACA", " AND KNIFE")),
          320.0f, CardsTop + 330.0f, 0.55f, 360.0f, 1, Dim);
        textAt(m_list, *font, tr("CADA ELIMINACAO: +100", "EACH KILL: +100"), 320.0f, CardsTop + 400.0f, 0.6f, 360.0f, 1, Amber);
      } else {
        textAt(m_list, *font, tr("AGUARDANDO O PLACAR DO HOST...", "WAITING FOR THE HOST SCOREBOARD..."), 320.0f, CardsTop + 120.0f, 0.6f, 360.0f, 1, Dim);
      }

      if (player) {
        for (const Button& button : m_buttons) {
          if (button.target < SpecialCardTargets || button.target > SpecialCardTargets + 2)
            continue;
          const uint8_t kind = uint8_t(button.target - SpecialCardTargets + 1);
          const VrMatchSpecialRule& rule = vrMatchSpecialRule(kind);
          SpecialCard card = specialCard(snapshot, *player, kind);
          float cx = 0.5f * (button.l + button.r), inner = button.r - button.l - 24.0f;
          const VrImage* icon = vrNetPvpSpecialForm(kind) ? weaponIcon(vrNetPvpSpecialForm(kind)) : nullptr;
          if (icon) {
            float iw = button.r - button.l - 40.0f;
            m_list.drawImage(*icon, VrPaintImageUse::Shape, button.l + 20.0f, button.t + 20.0f, button.l + 20.0f + iw, button.t + 20.0f + 0.5f * iw,
              0.0f, 0.0f, 1.0f, 1.0f, card.buyable || card.mine ? Amber : Faint);
          } else {
            textAt(m_list, *font, kind == VrMatchSpecialBt ? "BT-7274" : kind == VrMatchSpecialPowerArmor ? "T-45D" : "VERTIBIRD", cx, button.t + 85.0f, 1.2f, inner, 1,
              card.buyable ? Amber : Faint);
          }
          textAt(m_list, *font, kind == VrMatchSpecialBt ? tr("TITAN BT", "TITAN BT") : kind == VrMatchSpecialPowerArmor ? tr("ARMADURA ATÔMICA", "POWER ARMOR") : "VERTIBIRD",
            cx, button.b - 122.0f, 0.7f, inner, 1, Amber);
          textAt(m_list, *font, str::format(rule.seconds ? str::format(rule.seconds, tr(" S - ", " S - ")) : tr("ATÉ MORRER - ", "UNTIL DEATH - "), rule.kills,
            tr(" ABATES - ", " KILLS - "), rule.price, tr(" CRÉDITOS", " CREDITS")), cx, button.b - 84.0f, 0.5f, inner, 1, Dim);
          textAt(m_list, *font, card.state, cx, button.b - 40.0f, 0.58f, inner, 1, card.mine ? Amber : card.buyable ? Amber : Red);
        }
        if (m_arsenalTab == 2)
          textAt(m_list, *font, tr("BT: UM POR EQUIPE, RECARGA DE 60 S. VERTIBIRD: SÓ NA RUA, UM NA PARTIDA. O ITEM VAI PARA O COLDRE 5.",
                                   "BT: ONE PER TEAM, 60 S COOLDOWN. VERTIBIRD: STREET ONLY, ONE PER MATCH. THE ITEM GOES TO HOLSTER 5."),
            CardsLeft + 1.5f * CardWidth + CardGap, CardsTop + CardHeight + 110.0f, 0.5f, 3.0f * CardWidth + 2.0f * CardGap, 1, Dim);

        for (const Button& button : m_buttons) {
          bool pistol = button.target >= PistolCardTargets && button.target < PistolCardTargets + int32_t(ArsenalCards);
          if (!pistol && (button.target < CardTargets || button.target >= CardTargets + int32_t(ArsenalCards)))
            continue;
          uint8_t choice = uint8_t(button.target - (pistol ? PistolCardTargets : CardTargets));
          const VrMatchWeaponOption* option = pistol ? vrMatchPistolOption(choice) : vrMatchWeaponOption(player->playerClass, choice);
          if (!option)
            continue;
          bool owned = pistol ? vrMatchPistolOwned(*player, choice) : vrMatchPrimaryOwned(*player, player->playerClass, choice);
          bool equipped = (pistol ? player->pistolChoice : player->weaponChoice) == choice;
          bool affordable = player->credits >= option->price;

          // The game's own Pip-Boy picture of the weapon (its form's inventory icon); 17/11: smaller (the cards are 205 tall)
          const uint32_t form = vrNetCatalogForm(option);
          if (const VrImage* icon = form ? weaponIcon(form) : nullptr) {
            float cw = button.r - button.l;
            float iw = cw > 250.0f ? cw - 90.0f : cw - 30.0f, ih = 0.5f * iw;
            float il = button.l + 0.5f * (cw - iw), it = button.t + 14.0f;
            m_list.drawImage(*icon, VrPaintImageUse::Shape, il, it, il + iw, it + ih, 0.0f, 0.0f, 1.0f, 1.0f,
              owned || affordable ? Amber : Faint);
          } else {
            textAt(m_list, *font, "?", 0.5f * (button.l + button.r), button.t + 90.0f, 1.4f, 100.0f, 1, Faint);
          }
          textAt(m_list, *font, pistol ? pistolName(choice) : weaponName(player->playerClass, choice), 0.5f * (button.l + button.r), button.b - 62.0f, 0.62f,
            button.r - button.l - 24.0f, 1, Amber);
          // 17/11 (ACESSÓRIOS): the row under the cards, for the equipped weapon: its picture, name, price or COMPRADO
          if (equipped) {
            textAt(m_list, *font, tr("ACESSÓRIOS", "ATTACHMENTS"), CardsLeft, ModRowTop + 14.0f, 0.6f, 260.0f, 0, Amber);
            textAt(m_list, *font, pistol ? pistolName(choice) : weaponName(player->playerClass, choice), CardsLeft, ModRowTop + 42.0f, 0.42f, 260.0f, 0, Dim);
            bool any = false;
            for (const Button& chip : m_buttons) {
              if (chip.target < ModTargets || chip.target > ModTargets + 2)
                continue;
              any = true;
              uint8_t mod = uint8_t(chip.target - ModTargets);
              uint32_t imod = 0, effect = 0;
              vrNetWeaponMod(form, mod, imod, effect);
              const char* names[16][2] = { { "MOD", "MOD" }, { "DANO+", "DAMAGE+" }, { "PENTE+", "BIG MAG" }, { "PRECISÃO", "ACCURACY" },
                { "LEVE", "LIGHT" }, { "MUNIÇÃO", "AMMO" }, { "MUNIÇÃO", "AMMO" }, { "SAQUE", "EQUIP" }, { "CADÊNCIA", "FIRE RATE" },
                { "VELOCIDADE", "VELOCITY" }, { "DURÁVEL", "DURABLE" }, { "SILENCIADOR", "SILENCER" }, { "FEIXE DUPLO", "SPLIT BEAM" },
                { "V.A.T.S.", "V.A.T.S." }, { "LUNETA", "SCOPE" }, { "V.A.T.S.", "V.A.T.S." } };
              bool have = chip.selected;
              std::string name = effect ? tr(names[effect & 15][0], names[effect & 15][1]) : str::format("MOD ", uint32_t(mod) + 1);
              std::string state = have ? tr("COMPRADO", "OWNED") : vrNvcoopHasPvp29() ? str::format(vrNetWeaponModPrice(effect), tr(" CRÉDITOS", " CREDITS"))
                                                                                      : tr("PRECISA NVCOOP 29", "NEEDS NVCOOP 29");
              // its own picture (the mod item's icon) at the left of the button, its name and price at the right
              float textLeft = chip.l + 10.0f;
              if (imod)
                if (const VrImage* modIcon = weaponIcon(imod)) {
                  m_list.drawImage(*modIcon, VrPaintImageUse::Shape, chip.l + 8.0f, chip.t + 6.0f, chip.l + 52.0f, chip.b - 6.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                    have ? Amber : chip.enabled ? Dim : Faint);
                  textLeft = chip.l + 60.0f;
                }
              textAt(m_list, *font, name, textLeft, chip.t + 18.0f, 0.46f, chip.r - textLeft - 8.0f, 0, have ? Amber : chip.enabled ? Amber : Faint);
              textAt(m_list, *font, state, textLeft, chip.t + 40.0f, 0.38f, chip.r - textLeft - 8.0f, 0, have ? Amber : chip.enabled ? Dim : Faint);
            }
            if (!any)
              textAt(m_list, *font, tr("ESTA ARMA NÃO TEM ACESSÓRIOS NO JOGO", "THIS WEAPON HAS NO MODS IN THE GAME"), ModRowLeft, ModRowTop + 28.0f, 0.5f,
                3.0f * ModWidth + 2.0f * ModGap, 0, Faint);
          }
          std::string state = !form ? str::format(tr("PRECISA DE ", "NEEDS "), option->plugin ? option->plugin : "?")
                            : equipped ? tr("EQUIPADA", "EQUIPPED")
                            : owned ? tr("EQUIPAR (DESBLOQUEADA)", "EQUIP (UNLOCKED)")
                            : affordable ? str::format(option->price, tr(" CRÉDITOS", " CREDITS"))
                            : str::format(tr("BLOQUEADA - ", "LOCKED - "), option->price);
          textAt(m_list, *font, state, 0.5f * (button.l + button.r), button.b - 26.0f, 0.55f, button.r - button.l - 24.0f, 1,
            equipped ? Amber : owned || affordable ? Dim : Red);
        }
      }
    }

    if (font && m_page == Page::Session) {
      if (!hasMatch) {
        bool host = vrNvcoopRole() == 1 || m_pvp.role == 1;
        std::string busy = m_pvp.phase == VrNvcoopPvpLoadingCharacter ? tr("CARREGANDO O PERSONAGEM PVP...", "LOADING THE PVP CHARACTER...")
                         : m_pvp.phase == VrNvcoopPvpStartingRoom ? (host ? tr("ABRINDO A SALA NA ARENA...", "OPENING THE ROOM IN THE ARENA...")
                                                                         : tr("ENTRANDO NA SALA...", "JOINING THE ROOM..."))
                         : m_pvp.phase == VrNvcoopPvpLeaving ? tr("SAINDO DO PVP...", "LEAVING PVP...")
                         : host ? tr("PREPARANDO O LOBBY...", "PREPARING THE LOBBY...")
                         : tr("AGUARDANDO O LOBBY DO HOST...", "WAITING FOR THE HOST'S LOBBY...");
        textAt(m_list, *font, busy, 0.5f * w, 400.0f, 1.2f, 1300.0f, 1, Amber);
      } else {
        // Heading: mode, arena, limits, then the phase (and the scores and clock once it runs)
        uint32_t humans = 0;
        for (uint32_t i = 0; i < snapshot.playerCount; i++)
          humans += !snapshot.players[i].bot && snapshot.players[i].connected;
        textAt(m_list, *font, str::format(modeName(snapshot.mode), " - ", arenaName(snapshot.arena), " - ", snapshot.timeLimitSeconds / 60,
          " MIN - ", tr("META ", "LIMIT "), snapshot.scoreLimit, " - ", humans, "/", uint32_t(snapshot.maxPlayers), tr(" JOGADORES", " PLAYERS")),
          Left, 160.0f, 0.62f, 1000.0f, 0, Amber);
        std::string phase = snapshot.phase == VrMatchPhase::Warmup ? tr("LOBBY: ESCOLHA EQUIPE E CLASSE", "LOBBY: PICK TEAM AND CLASS")
                          : snapshot.phase == VrMatchPhase::Traveling ? tr("INDO PARA OS PONTOS DE NASCIMENTO...", "GOING TO THE SPAWNS...")
                          : snapshot.phase == VrMatchPhase::Active ? str::format(tr("EM JOGO - ", "LIVE - "), clock(snapshot.secondsLeft))
                          : tr("PARTIDA ENCERRADA", "MATCH OVER");
        textAt(m_list, *font, phase, Right, 160.0f, 0.62f, 460.0f, 2, Dim);

        if (vrMatchTeamMode(snapshot.mode)) {
          textAt(m_list, *font, str::format("NCR ", snapshot.ncrScore), 60.0f, 205.0f, 0.8f, 700.0f, 0, Amber);
          textAt(m_list, *font, str::format(teamName(VrMatchTeam::Legion), " ", snapshot.legionScore), 0.5f * w + 20.0f, 205.0f, 0.8f, 700.0f, 0, Amber);
        }
        if (snapshot.phase == VrMatchPhase::Active) {
          uint8_t self = vrNetMatchLocalId();
          for (uint32_t i = 0; i < snapshot.playerCount; ++i)
            if (!snapshot.players[i].bot && snapshot.players[i].id == self) {
              // 16/11 (user's screenshot: drawn over the Legion's K/D): the credits by the title, top right
              textAt(m_list, *font, str::format(tr("ABATES ", "KILLS "), uint32_t(snapshot.players[i].kills),
                tr("   -   CRÉDITOS ", "   -   CREDITS "), uint32_t(snapshot.players[i].credits)), Right - 90.0f, 98.0f, 0.62f, 420.0f, 2, Amber);
              break;
            }
        }
        rosterRows(m_list, snapshot, RosterTop, RosterRow, RosterRows, 0.6f, true);

        uint32_t lateMs = 0;
        VrMatchLateJoin late = vrNetMatchLateJoin(lateMs);
        if (late == VrMatchLateJoin::Choosing) {
          uint8_t self = vrNetMatchLocalId();
          VrMatchClass selfClass = VrMatchClass::Assault;
          for (uint32_t i = 0; i < snapshot.playerCount; i++)
            if (!snapshot.players[i].bot && snapshot.players[i].id == self)
              selfClass = snapshot.players[i].playerClass;
          textAt(m_list, *font, str::format(tr("PARTIDA EM ANDAMENTO: ", "MATCH IN PROGRESS: "),
            vrMatchTeamMode(snapshot.mode) ? tr("ESCOLHA A EQUIPE (A COM MENOS JOGADORES EQUILIBRA) E A CLASSE",
                                                             "PICK A TEAM (THE ONE WITH FEWER PLAYERS EVENS IT) AND A CLASS")
                                                          : tr("ESCOLHA A CLASSE", "PICK A CLASS")),
            0.5f * w, 545.0f - (vrMatchTeamMode(snapshot.mode) ? 0.0f : -40.0f), 0.58f, 1360.0f, 1, Amber);
          textAt(m_list, *font, classKit(selfClass), Left, 705.0f, 0.6f, 1360.0f, 0, Dim);
        } else if (late == VrMatchLateJoin::Countdown) {
          textAt(m_list, *font, str::format(tr("NASCENDO EM ", "SPAWNING IN "), (lateMs + 999) / 1000, "..."), 0.5f * w, 640.0f, 1.2f, 1300.0f, 1, Amber);
        } else if (late == VrMatchLateJoin::Placing) {
          textAt(m_list, *font, tr("INDO PARA O PONTO DA EQUIPE...", "GOING TO THE TEAM'S SPAWN..."), 0.5f * w, 640.0f, 1.0f, 1300.0f, 1, Amber);
        }

        if (snapshot.phase == VrMatchPhase::Warmup) {
          uint8_t self = vrNetMatchLocalId();
          VrMatchClass selfClass = VrMatchClass::Assault;
          for (uint32_t i = 0; i < snapshot.playerCount; i++)
            if (!snapshot.players[i].bot && snapshot.players[i].id == self)
              selfClass = snapshot.players[i].playerClass;
          textAt(m_list, *font, classKit(selfClass), Left, 700.0f, 0.62f, 1360.0f, 0, Dim);
        } else if (snapshot.phase == VrMatchPhase::Traveling) {
          uint32_t ready = 0, total = 0, failed = 0;
          vrNetMatchBotsReady(&ready, &total, &failed);
          if (vrNvcoopRole() == 1 && total)
            textAt(m_list, *font, str::format(tr("BOTS PRONTOS: ", "BOTS READY: "), ready, " / ", total,
              failed ? str::format(tr("  (FALHAS: ", "  (FAILED: "), failed, ")") : std::string()), Left, 640.0f, 0.62f, 900.0f, 0, failed ? Red : Dim);
        } else if (snapshot.phase == VrMatchPhase::Active && late == VrMatchLateJoin::None) {
          // 16/11 (MODWVR's death screen): the respawn's countdown, what we are, nothing is saved
          uint8_t self = vrNetMatchLocalId();
          VrMatchClass selfClass = VrMatchClass::Assault;
          VrMatchTeam selfTeam = VrMatchTeam::NCR;
          for (uint32_t i = 0; i < snapshot.playerCount; i++)
            if (!snapshot.players[i].bot && snapshot.players[i].id == self) {
              selfClass = snapshot.players[i].playerClass;
              selfTeam = snapshot.players[i].team;
            }
          if (vrNvcoopOwnDowned() == 1) {
            uint32_t gone = m_deathAt ? now - m_deathAt : 0;
            uint32_t left = gone >= 3000 ? 0 : (3000 - gone + 999) / 1000;
            if (snapshot.mode == VrMatchMode::Elimination || snapshot.mode == VrMatchMode::Horde)
              textAt(m_list, *font, snapshot.mode == VrMatchMode::Elimination
                ? tr("VOCÊ CAIU - FORA ATÉ A PRÓXIMA RODADA (B FECHA; GATILHO TROCA O ALIADO ASSISTIDO)", "YOU ARE DOWN - OUT UNTIL THE NEXT ROUND (B CLOSES; TRIGGER SWITCHES THE TEAMMATE)")
                : tr("VOCÊ CAIU - VOLTA NO FIM DA ONDA (B FECHA; GATILHO TROCA O ALIADO ASSISTIDO)", "YOU ARE DOWN - BACK AT THE WAVE'S END (B CLOSES; TRIGGER SWITCHES THE TEAMMATE)"),
                0.5f * w, 680.0f, 0.7f, 1360.0f, 1, Red);
            else
            textAt(m_list, *font, left ? str::format(tr("VOCÊ MORREU - RENASCE EM ", "YOU DIED - RESPAWN IN "), left)
                                       : tr("RENASCENDO...", "RESPAWNING..."), 0.5f * w, 680.0f, 0.9f, 1300.0f, 1, Red);
          }
          // 16/11 (item 3): the kit we come back with and the credits (ARMAS / CRÉDITOS changes it before the respawn)
          const VrMatchPlayer* selfRow = nullptr;
          for (uint32_t i = 0; i < snapshot.playerCount; i++)
            if (!snapshot.players[i].bot && snapshot.players[i].id == self)
              selfRow = &snapshot.players[i];
          if (selfRow && vrNvcoopOwnDowned() == 1)
            textAt(m_list, *font, str::format(tr("VOLTA COM: ", "BACK WITH: "), weaponName(selfClass, selfRow->weaponChoice), " + ",
              pistolName(selfRow->pistolChoice), tr(" - CRÉDITOS ", " - CREDITS "), uint32_t(selfRow->credits),
              tr(" (TROQUE EM ARMAS / CRÉDITOS)", " (CHANGE IN ARSENAL / CREDITS)")), 0.5f * w, 640.0f, 0.55f, 1360.0f, 1, Amber);
          textAt(m_list, *font, str::format(tr("VOCÊ: ", "YOU: "), teamName(selfTeam), " ", className(selfClass),
            tr(" - NADA DA PARTIDA É SALVO - SAIR VOLTA AO MENU PRINCIPAL", " - NOTHING OF A MATCH IS SAVED - LEAVE TAKES YOU BACK")),
            0.5f * w, 728.0f, 0.55f, 1360.0f, 1, Dim);
        } else if (snapshot.phase == VrMatchPhase::Finished) {
          // 16/11 (end screen): the winner, the MVP (most kills, then fewest deaths), and what happens next
          VrNvcoopPanelInfo info = { };
          VrNvcoopPanelPlayer names[16] = { };
          uint32_t nameCount = std::min(vrNvcoopGetPanel(info, names, 16), 16u);
          uint8_t self = vrNetMatchLocalId();
          auto nameOf = [&] (const VrMatchPlayer& player) {
            if (player.bot)
              return str::format("BOT ", uint32_t(player.id - VrMatchBotIdFirst + 1));
            if (player.id == self && !m_name.empty())
              return upper(codePage(m_name));
            for (uint32_t n = 0; n < nameCount; n++)
              if (names[n].id == player.id && names[n].name[0])
                return upper(codePage(names[n].name));
            return str::format(tr("JOGADOR ", "PLAYER "), uint32_t(player.id));
          };

          const bool medalsEnabled = vrNetPvpMedalsEnabled();
          const VrMatchPlayer* scoreLeader = nullptr;
          for (uint32_t i = 0; i < snapshot.playerCount; i++) {
            const VrMatchPlayer& player = snapshot.players[i];
            if (!scoreLeader || player.kills > scoreLeader->kills || (player.kills == scoreLeader->kills && player.deaths < scoreLeader->deaths))
              scoreLeader = &player;
          }
          // Winners come from the host; clients only resolve the published id to a roster row.
          auto medalPlayer = [&] (VrMatchMedal medal) -> const VrMatchPlayer* {
            const uint8_t id = snapshot.medals.ids[uint8_t(medal)];
            if (id != VrMatchNoMedalWinner)
              for (uint32_t i = 0; i < snapshot.playerCount; ++i)
                if (snapshot.players[i].id == id)
                  return &snapshot.players[i];
            return nullptr;
          };
          const VrMatchPlayer* mvp = medalsEnabled ? medalPlayer(VrMatchMedal::Mvp) : scoreLeader;
          // 17/11 Juggernaut: the most points (kills + 1 per 10 s as him)
          VrNetModeExtra jugExtra;
          const VrMatchPlayer* jugBest = nullptr;
          uint32_t jugPoints = 0;
          if (snapshot.mode == VrMatchMode::Juggernaut) {
            bool has = vrNetPvpModeExtra(jugExtra);
            for (uint32_t i = 0; i < snapshot.playerCount && i < 16; i++) {
              uint32_t pts = snapshot.players[i].kills + (has ? uint32_t(jugExtra.jugTime5[i]) * 5u / 10u : 0u);
              if (!jugBest || pts > jugPoints) {
                jugBest = &snapshot.players[i];
                jugPoints = pts;
              }
            }
          }
          std::string winner = snapshot.mode == VrMatchMode::Juggernaut && jugBest
            ? str::format(tr("VENCEDOR: ", "WINNER: "), nameOf(*jugBest), " (", jugPoints, tr(" PONTOS)", " POINTS)"))
            : snapshot.mode == VrMatchMode::Horde
            ? str::format(tr("ONDA ", "WAVE "), snapshot.ncrScore, tr(" ALCANÇADA (MELHOR: ", " REACHED (BEST: "), vrPvpProfileGet().hordeBest, ")")
            : vrMatchTeamMode(snapshot.mode)
            ? (snapshot.ncrScore > snapshot.legionScore ? tr("VITÓRIA DA NCR", "NCR WINS")
               : snapshot.legionScore > snapshot.ncrScore ? tr("VITÓRIA DA LEGIÃO", "THE LEGION WINS") : tr("EMPATE", "DRAW"))
            : scoreLeader ? str::format(tr("VENCEDOR: ", "WINNER: "), nameOf(*scoreLeader)) : tr("SEM VENCEDOR", "NO WINNER");
          textAt(m_list, *font, str::format(tr("FIM DA PARTIDA - ", "MATCH OVER - "), winner), 0.5f * w, 566.0f, 0.72f, 1360.0f, 1, Amber);
          if (mvp)
            textAt(m_list, *font, str::format("MVP: ", nameOf(*mvp), " (", mvp->kills, " / ", mvp->deaths, ")",
              // 17/11: the blade-from-behind medal beside the MVP
              medalPlayer(VrMatchMedal::Backstabs) ? str::format(tr("   -   PELAS COSTAS: ", "   -   FROM BEHIND: "), nameOf(*medalPlayer(VrMatchMedal::Backstabs)),
                " (", medalPlayer(VrMatchMedal::Backstabs)->backstabs, ")") : std::string()), 0.5f * w,
              592.0f, 0.52f, 1360.0f, 1, Amber);
          else if (medalsEnabled)
            textAt(m_list, *font, tr("MVP: NÃO CONCEDIDO", "MVP: NOT AWARDED"), 0.5f * w, 592.0f, 0.52f, 1360.0f, 1, Dim);
          if (medalsEnabled) {
            const VrMatchMedal medals[4] = { VrMatchMedal::MostKills, VrMatchMedal::BestStreak,
              VrMatchMedal::MostHeadshots, VrMatchMedal::FewestDeaths };
            const std::string labels[4] = { tr("MAIS ABATES", "MOST KILLS"), tr("MAIOR SEQUÊNCIA", "BEST STREAK"),
              tr("TIROS NA CABEÇA", "HEADSHOTS"), tr("MENOS MORTES", "FEWEST DEATHS") };
            for (uint32_t i = 0; i < 4; ++i) {
              const VrMatchPlayer* player = medalPlayer(medals[i]);
              const float left = 120.0f + 345.0f * float(i), right = left + 325.0f;
              const float y = 625.0f;
              outline(m_list, left, y - 21.0f, right, y + 21.0f, 8.0f, 1.0f, Dim, Black);
              const uint16_t value = !player ? 0 : i == 0 ? player->kills : i == 1 ? player->bestStreak
                : i == 2 ? player->headshots : player->deaths;
              textAt(m_list, *font, player ? str::format(labels[i], " - ", value) : labels[i],
                0.5f * (left + right), y - 8.0f, 0.4f, 300.0f, 1, Dim);
              textAt(m_list, *font, player ? nameOf(*player) : tr("NÃO CONCEDIDA", "NOT AWARDED"),
                0.5f * (left + right), y + 11.0f, 0.44f, 300.0f, 1, player ? Amber : Faint);
            }
            static uint32_t loggedMedalRound = 0;
            if (loggedMedalRound != snapshot.roundId) {
              loggedMedalRound = snapshot.roundId;
              Logger::info(str::format("VR: PvP: medalhas: resultado do host exibido, rodada ", snapshot.roundId,
                ", MVP ", uint32_t(snapshot.medals.ids[uint8_t(VrMatchMedal::Mvp)])));
            }
          }

          // 16/11 (item 6): our accuracy this round (projectiles that hit an enemy)
          uint32_t shots = 0, hits = 0;
          std::string accuracy = vrPvpFeedbackRoundAccuracy(shots, hits) && shots
            ? str::format(tr("SUA PRECISÃO ", "YOUR ACCURACY "), (hits * 100 + shots / 2) / shots, "% (", hits, "/", shots, ")  -  ")
            : std::string();
          uint32_t msLeft = vrNetMatchFinishedMsLeft();
          std::string next = vrNvcoopRole() == 1
            ? str::format(tr("ESCOLHA: REVANCHE, VOLTAR À SALA OU FECHAR SALA. VOLTA À SALA SOZINHA EM ", "CHOOSE: REMATCH, BACK TO THE ROOM OR CLOSE IT. BACK TO THE ROOM BY ITSELF IN "),
                (msLeft + 999) / 1000, " S")
            : tr("AGUARDANDO O ANFITRIÃO...", "WAITING FOR THE HOST...");
          textAt(m_list, *font, accuracy + next, 0.5f * w, 733.0f, 0.46f, 1360.0f, 1, Dim);

          // 17/11: VOTE NO PRÓXIMO MAPA: its own band, three cards (the arena, its votes; my vote outlined, the leader marked)
          uint8_t votes[3] = { };
          int myVote = -1;
          if (vrNetMatchArenaVotes(votes, myVote)) {
            const VrMatchArena arenas[3] = { VrMatchArena::TheTops, VrMatchArena::UltraLuxe, VrMatchArena::Strip };
            uint8_t most = std::max(votes[0], std::max(votes[1], votes[2]));
            uint32_t leaders = 0;
            for (uint32_t i = 0; i < 3; i++)
              leaders += most && votes[i] == most;
            textAt(m_list, *font, tr("VOTE NO PRÓXIMO MAPA", "VOTE FOR THE NEXT MAP"), Left, 0.5f * (VoteTop + VoteBottom) - 10.0f, 0.5f,
              VoteLeft - Left - 20.0f, 0, Amber);
            textAt(m_list, *font, myVote < 0 ? tr("TOQUE NUMA ARENA", "TOUCH AN ARENA") : tr("PODE TROCAR O VOTO", "YOU CAN CHANGE IT"),
              Left, 0.5f * (VoteTop + VoteBottom) + 14.0f, 0.4f, VoteLeft - Left - 20.0f, 0, Dim);
            for (const Button& button : m_buttons) {
              if (button.target < VoteTargets || button.target > VoteTargets + 2)
                continue;
              uint32_t i = uint32_t(button.target - VoteTargets);
              bool leading = most && votes[i] == most;
              float cx = 0.5f * (button.l + button.r), inner = button.r - button.l - 24.0f;
              if (leading)
                m_list.fillRoundedRect(button.l + 14.0f, button.t + 5.0f, button.r - 14.0f, button.t + 9.0f, 2.0f, Amber);
              textAt(m_list, *font, arenaName(arenas[i]), cx, button.t + 21.0f, 0.55f, inner, 1, Amber);
              std::string detail = str::format(uint32_t(votes[i]), votes[i] == 1 ? tr(" VOTO", " VOTE") : tr(" VOTOS", " VOTES"));
              if (leading)
                detail += leaders > 1 ? tr("  -  EMPATE", "  -  TIED") : tr("  -  NA FRENTE", "  -  LEADING");
              if (myVote == int(i))
                detail += tr("  -  SEU VOTO", "  -  YOUR VOTE");
              textAt(m_list, *font, detail, cx, button.t + 42.0f, 0.4f, inner, 1, leading || myVote == int(i) ? Amber : Dim);
            }
          }
        }
      }
    }

    if (font)
      textAt(m_list, *font, status, 0.5f * w, StatusY, 0.62f, 1440.0f, 1, error ? Red : Dim);

    (void) now;

    if (!m_panel.paint(m_list)) {
      Logger::err("VR: PvP: failed to draw the screen; closed");
      m_failed = true;
      close("failed to draw");
    }
  }


  void VrPvpScreen::update(const VrPose* const aims[VrHandCount], const bool triggers[VrHandCount], bool back, bool atMainMenu) {
    if (!m_open || m_failed)
      return;

    m_atMainMenu = atMainMenu;

    bool backPressed = back && !m_backWas;
    m_backWas = back;

    if (backPressed) {
      if (m_page == Page::Create || m_page == Page::Name) {
        m_page = Page::Browser;
        m_drawn.clear();
      } else {
        close("B");
        return;
      }
    }

    static uint32_t s_nextRefresh = 0;
    uint32_t now = GetTickCount();
    if (!s_nextRefresh || int32_t(now - s_nextRefresh) >= 0) {
      s_nextRefresh = now + 250;
      refresh(false);
    }

    // 17/11 (logs-1611 hordas L1830-1895: after FECHAR SALA the screen stayed open at the main menu holding the trigger): PvP
    // over (NVCoop phase 0 or an error) after our leave: closed, the main menu's controls given back
    if (m_closeWhenLeft && (m_pvp.phase == VrNvcoopPvpNone || m_pvp.phase == VrNvcoopPvpError)) {
      m_closeWhenLeft = false;
      m_resume = false;
      vrNetPvpLeftCleanup("de volta ao menu principal");
      close("PvP left: back at the main menu, its controls given back");
      return;
    }

    // 16/11: opened by our death: closed by the respawn
    if (m_openedByDeath && vrNvcoopOwnDowned() != 1) {
      m_openedByDeath = false;
      close("respawned");
      return;
    }

    // 15/11 (join in progress): placed in the running match: the screen gives the controls back
    {
      uint32_t lateMs = 0;
      VrMatchLateJoin late = vrNetMatchLateJoin(lateMs);
      bool placed = (m_lateWas == VrMatchLateJoin::Countdown || m_lateWas == VrMatchLateJoin::Placing) && late == VrMatchLateJoin::None;
      m_lateWas = late;
      if (placed) {
        close("placed in the running match");
        return;
      }
    }

    // The PvP character loads (or is made the first time): the game needs the controls; back in the lobby by itself
    if ((m_pvp.phase == VrNvcoopPvpLoadingCharacter || m_pvp.phase == VrNvcoopPvpStartingRoom) && !atMainMenu) {
      close("the game loads the PvP character; opened again in the lobby");
      m_resume = true;
      return;
    }

    layout();

    float panelHeight = PanelWidth * float(Height) / float(Width);
    VrVector3 right  = vrRotate(m_pose.orientation, VrVector3 { 1.0f, 0.0f, 0.0f });
    VrVector3 up     = vrRotate(m_pose.orientation, VrVector3 { 0.0f, 1.0f, 0.0f });
    VrVector3 normal = vrRotate(m_pose.orientation, VrVector3 { 0.0f, 0.0f, 1.0f });
    int32_t hovers[VrHandCount]  = { -1, -1 };
    float   lengths[VrHandCount] = { 2.0f, 2.0f };
    bool    onPanel[VrHandCount] = { false, false };
    bool    pressed[VrHandCount] = { false, false };

    for (uint32_t i = 0; i < VrHandCount; i++) {
      pressed[i] = triggers[i] && !m_triggerWas[i];
      m_triggerWas[i] = triggers[i];

      if (!aims[i])
        continue;

      VrVector3 way = vrRotate(aims[i]->orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
      float facing = vrDot(way, normal);

      if (std::fabs(facing) > 1e-4f) {
        float t = vrDot(m_pose.position - aims[i]->position, normal) / facing;

        if (t > 0.0f && t < 5.0f) {
          VrVector3 at = aims[i]->position + way * t;
          float x = vrDot(at - m_pose.position, right), y = vrDot(at - m_pose.position, up);

          if (std::fabs(x) <= 0.5f * PanelWidth && std::fabs(y) <= 0.5f * panelHeight) {
            hovers[i]  = hitAt((x / PanelWidth + 0.5f) * float(Width), (0.5f - y / panelHeight) * float(Height));
            lengths[i] = t;
            onPanel[i] = true;
          }
        }
      }
    }

    for (uint32_t i = 0; i < VrHandCount; i++)
      if (pressed[i] && onPanel[i])
        m_hand = i;

    if (!onPanel[m_hand] && onPanel[1 - m_hand])
      m_hand = 1 - m_hand;

    for (uint32_t i = 0; i < VrHandCount; i++) {
      if (aims[i] && (onPanel[i] || i == m_hand)) {
        VrPointerSubmission laser;
        laser.origin = *aims[i];
        laser.length = lengths[i];
        laser.active = i == m_hand && hovers[i] >= 0;
        m_backend.showPointer(VrHand(i), laser);
        m_laser[i] = true;
      } else if (m_laser[i]) {
        m_backend.hidePointer(VrHand(i));
        m_laser[i] = false;
      }
    }

    m_hover = hovers[m_hand];

    if (pressed[m_hand] && m_hover >= 0) {
      press(m_hover);
      if (m_open)
        layout();
    }

    if (!m_open)
      return;

    paint();

    if (m_open)
      m_panel.show(m_pose, PanelWidth);
  }


  void VrPvpScreen::toggleScoreboard(const VrPose& head) {
    if (m_board) {
      m_board = false;
      m_boardPanel.hide();
      return;
    }

    VrVector3 forward = vrRotate(head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
    forward.y = 0.0f;
    float length = vrLength(forward);
    forward = length > 1e-3f ? forward * (1.0f / length) : VrVector3 { 0.0f, 0.0f, -1.0f };
    VrVector3 centre = head.position + forward * BoardAhead;
    m_boardPose = vrComputePanelPoseTowards(head, centre, vrLength(centre - head.position), MaxPitch);
    m_boardPose.position = centre;
    m_board = true;
    m_boardDrawn.clear();
    m_boardAt = 0;
  }


  void VrPvpScreen::updateScoreboard(bool inMatch) {
    if (!m_board)
      return;

    if (!inMatch || m_open) {
      m_board = false;
      m_boardPanel.hide();
      return;
    }

    uint32_t now = GetTickCount();
    if (!m_boardAt || now - m_boardAt >= 250) {
      m_boardAt = now;
      paintBoard();
    }

    if (m_board)
      m_boardPanel.show(m_boardPose, BoardPanelWidth);
  }


  void VrPvpScreen::paintBoard() {
    const VrPaintFont* font = m_images.font();
    VrMatchSnapshot snapshot;
    if (!font || !vrNetMatchSnapshot(snapshot))
      return;

    std::string state = str::format(snapshot.revision, "|", snapshot.roundId, "|", english() ? 1 : 0);
    if (state == m_boardDrawn)
      return;
    m_boardDrawn = state;

    float w = float(BoardWidth), h = float(BoardHeight);
    m_boardList.clear();
    outline(m_boardList, 0.0f, 0.0f, w, h, 22.0f, 4.0f, Dim, Black);

    textAt(m_boardList, *font, tr("PLACAR", "SCOREBOARD"), 60.0f, 50.0f, 0.95f, 500.0f, 0, Amber);
    std::string phase = snapshot.phase == VrMatchPhase::Active ? clock(snapshot.secondsLeft)
                      : snapshot.phase == VrMatchPhase::Finished ? tr("ENCERRADA", "OVER")
                      : snapshot.phase == VrMatchPhase::Traveling ? tr("INICIANDO", "STARTING")
                      : tr("LOBBY", "LOBBY");
    textAt(m_boardList, *font, phase, w - 60.0f, 50.0f, 0.95f, 400.0f, 2, Amber);
    textAt(m_boardList, *font, str::format(modeName(snapshot.mode), " - ", arenaName(snapshot.arena), " - ", tr("META ", "LIMIT "), snapshot.scoreLimit),
      0.5f * w, 100.0f, 0.6f, 1200.0f, 1, Dim);
    m_boardList.fillRect(40.0f, 128.0f, w - 40.0f, 130.0f, Dim);

    if (vrMatchTeamMode(snapshot.mode)) {
      textAt(m_boardList, *font, str::format("NCR  ", snapshot.ncrScore), 60.0f, 165.0f, 0.85f, 600.0f, 0, Amber);
      textAt(m_boardList, *font, str::format(teamName(VrMatchTeam::Legion), "  ", snapshot.legionScore), 0.5f * w + 20.0f, 165.0f, 0.85f, 600.0f, 0, Amber);
    }

    rosterRows(m_boardList, snapshot, 200.0f, 62.0f, 8, 0.68f);
    textAt(m_boardList, *font, tr("ESPERAR (Y): ESCONDER O PLACAR", "WAIT (Y): HIDE THE SCOREBOARD"), 0.5f * w, h - 34.0f, 0.55f, 1200.0f, 1, Dim);

    if (!m_boardPanel.paint(m_boardList)) {
      Logger::err("VR: PvP: failed to draw the scoreboard; hidden");
      m_board = false;
      m_boardPanel.hide();
    }
  }

}
