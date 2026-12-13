// 30/11 (user: a separate floating vehicle menu, helicopters / planes / cars, "clicking it, it appears right in front of me"): see
// vr_vehicle_menu.h. Our own drawing on two panels, the lasers as the Pip-Boy switch panel's (vr_pipboy_select.cpp). Every step logged
// ("VR: Vehicle menu: ...").
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "vr_nvse.h"
#include "vr_options_menu.h"
#include "vr_paint_panel.h"
#include "vr_term_style.h"
#include "vr_vehicle_controls.h"
#include "vr_vehicle_menu.h"
#include "vr_own_car.h"
#include "vr_power_armor.h"

namespace dxvk {

  // 05/12 (user: "open the mod's F10 menu from the controller"): vr_foreign_menu.cpp, New Vegas Drivables' own menu key (the row 'Garagem do
  // Drivables (F10)' in Outros, shown with the mod loaded)
  bool vrForeignMenuDrivablesLoaded();
  bool vrForeignMenuDrivablesOpen();
  bool vrForeignMenuToggleDrivables(const char* from);

  // vr_options_menu.cpp: the model rows (0 car, 1 plane, 2 Vertibird), set and saved as the VR menu does
  void vrOptionsSetVehicleModel(uint32_t kind, uint32_t model);
  // vr_aircraft.cpp: FNVVR's Vertibird call landing at once; its state for the menu (0 callable, metres = how far it is parked)
  void vrVertibirdCallNow(float heading);
  int vrVertibirdMenuStatus(float& metres);
  bool vrAircraftPiloting();
  // vr_weapon_hand.cpp: our BT (TitanFallout's, nobody in it), its orders' state (4 piloted), the move ahead of the player
  uintptr_t vrTitanWheelTarget(float& metres);
  uint32_t vrTitanOrderState();
  int vrTitanCallToFront(float& before, std::string& where);
  bool vrTitanModeActive();
  // vr_warthog_diag.cpp: the player in a seat of the Warthog
  bool vrWarthogSeatActive();
  // vr_net.cpp: the game's Havok ray (1 hit, share of the way; 0 clear; -1 none)
  int vrNetRay(const VrVector3& from, const VrVector3& to, float& share);

  namespace {

    // The list's panel (icons + list) and the card's, in pixels and metres
    constexpr uint32_t ListW = 1100, ListH = 870;
    constexpr uint32_t CardW = 760,  CardH = 860;
    constexpr float    ListWidth = 0.92f, CardWidth = 0.62f;
    constexpr float    MaxPitch  = 1.05f;

    // The list's layout
    constexpr float IconX = 85.0f, IconR = 54.0f;
    constexpr float CloseY = 95.0f;
    constexpr float CatY[3] = { 270.0f, 410.0f, 550.0f };
    constexpr float FrameL = 190.0f, FrameT = 20.0f, FrameR = 1085.0f, FrameB = 850.0f;
    constexpr float RowL = 212.0f, RowR = 1063.0f, RowTop = 128.0f, RowH = 88.0f, RowGap = 13.0f;
    constexpr uint32_t MostRows = 7;
    // The card's layout
    constexpr float PicL = 30.0f, PicT = 108.0f, PicR = 730.0f, PicB = 502.0f;
    constexpr float CallL = 30.0f, CallT = 676.0f, CallR = 730.0f, CallB = 826.0f;

    // Hover targets
    constexpr int32_t CloseTarget = 1;
    constexpr int32_t CallTarget  = 2;
    constexpr int32_t CatTargets  = 10;
    constexpr int32_t RowTargets  = 100;

    // Colours: the cyan frame, the orange choice
    const VrColour Cyan     = { 0.30f, 0.86f, 0.96f, 1.0f };
    const VrColour CyanDim  = { 0.30f, 0.86f, 0.96f, 0.45f };
    const VrColour Orange   = { 1.00f, 0.60f, 0.16f, 1.0f };
    const VrColour OrangeIn = { 0.36f, 0.17f, 0.03f, 0.92f };
    const VrColour Back     = { 0.02f, 0.035f, 0.045f, 0.84f };
    const VrColour RowBack  = { 0.0f, 0.0f, 0.0f, 0.55f };
    const VrColour White    = { 0.93f, 0.95f, 0.96f, 1.0f };
    const VrColour Grey     = { 0.55f, 0.58f, 0.60f, 1.0f };
    const VrColour Red      = { 0.98f, 0.40f, 0.33f, 1.0f };
    const VrColour CircleIn = { 0.02f, 0.03f, 0.035f, 0.85f };

    // 06/12: PowerArmor (vr_power_armor.cpp, model = its choice), PowerArmorAway (the parked one back to the inventory)
    enum class Kind { Car, Vertibird, Titan, Plane, OwnCar, DrivablesGarage, PowerArmor, PowerArmorAway };

    struct Entry {
      uint32_t    category;   // 0 cars, 1 helicopters, 2 planes
      Kind        kind;
      uint32_t    model;      // the model row's value
      const char* name;
      const char* picture;
    };

    const Entry Entries[] = {
      { 0, Kind::Car, 0, "Warthog", "FNVVR\\Menu\\veic_warthog.dds" },
      { 0, Kind::Car, 1, "Carro da Barbie", "FNVVR\\Menu\\veic_barbie.dds" },
      { 0, Kind::Car, 2, "Buggy", "FNVVR\\Menu\\veic_buggy.dds" },
      // 30/11 own cars, stage 1 (vr_own_car.cpp; FNVVR - Veiculos.esp, no Halo Warthog): the model is the row's value
      { 0, Kind::OwnCar, 1, "Carro da Barbie (FNVVR)", "FNVVR\\Menu\\veic_barbie.dds" },
      { 0, Kind::OwnCar, 2, "Buggy (FNVVR)", "FNVVR\\Menu\\veic_buggy.dds" },
      // 05/12: the personal tanks (vr_own_car rows 3 / 4; only with their plugin: MO2's 'FNVVR Tanques PESSOAL (NAO PUBLICAR)')
      { 0, Kind::OwnCar, 3, "Tanque", "FNVVR\\Menu\\veic_tanquepessoal_canhao.dds" },
      { 0, Kind::OwnCar, 4, "Tanque antia\xC3\xA9reo", "FNVVR\\Menu\\veic_tanquepessoal_aa.dds" },
      { 1, Kind::Vertibird, 0, "Vertibird (XRE)", "FNVVR\\Menu\\veic_vertibird.dds" },
      { 1, Kind::Vertibird, 8, "Gazelle", "FNVVR\\Menu\\veic_gazelle.dds" },
      { 1, Kind::Vertibird, 9, "Alouette II", "FNVVR\\Menu\\veic_alouette.dds" },
      { 1, Kind::Vertibird, 10, "Trotter Fly", "FNVVR\\Menu\\veic_trotter.dds" },
      { 1, Kind::Vertibird, 11, "Shark", "FNVVR\\Menu\\veic_shark.dds" },
      // 05/12: the personal helicopters (only with their files: MO2's 'FNVVR Helis PESSOAL (NAO PUBLICAR)')
      { 1, Kind::Vertibird, 12, "Little Bird", "FNVVR\\Menu\\veic_littlebird.dds" },
      { 1, Kind::Vertibird, 13, "Apache", "FNVVR\\Menu\\veic_apache.dds" },
      { 1, Kind::Titan, 0, "BT (Titan)", "FNVVR\\Menu\\veic_bt.dds" },
      // 05/12: New Vegas Drivables' own F10 menu (its garage), category 3 = only the terminal look's Outros, only with the mod loaded
      { 3, Kind::DrivablesGarage, 0, "Garagem do Drivables (F10)", "FNVVR\\Menu\\veic_buggy.dds" },
      { 2, Kind::Plane, 1, "Stearman", "FNVVR\\Menu\\veic_stearman.dds" },
      { 2, Kind::Plane, 2, "Maule", "FNVVR\\Menu\\veic_maule.dds" },
      { 2, Kind::Plane, 3, "Biplano de guerra", "FNVVR\\Menu\\veic_biplano.dds" },
      { 2, Kind::Plane, 4, "SIAI-Marchetti SF.260", "FNVVR\\Menu\\veic_sf260.dds" },
      { 2, Kind::Plane, 5, "Junkers F13", "FNVVR\\Menu\\veic_junkers.dds" },
      // 05/12: the personal VTOL jet (the XRE Vertibird's model 14; only with its files: MO2's 'FNVVR Jato PESSOAL (NAO PUBLICAR)')
      { 2, Kind::Vertibird, 14, "Jato VTOL", "FNVVR\\Menu\\veic_jatovtol.dds" },
    };

    // The Vertibird's other paints (VR menu rows 1-7), listed only while one of them is chosen
    const char* const VertibirdPaints[] = { "", "Vertibird MCassador escura", "Vertibird MCassador cl\xC3\xA1ssica", "Vertibird MCassador X-17",
      "Vertibird MCassador Branca", "Vertibird Falc\xC3\xA3o branco", "Vertibird Falc\xC3\xA3o mata", "Vertibird Falc\xC3\xA3o urbano" };

    const char* const CategoryIcons[3] = { "FNVVR\\Menu\\icon_carro.dds", "FNVVR\\Menu\\icon_heli.dds", "FNVVR\\Menu\\icon_aviao.dds" };

    bool  g_on    = true;
    bool  g_chord = true;
    float g_ahead = 7.0f;
    // 04/12 (user: "like New Vegas Drivables' F10 menu", a CONTROLES tab): d3d9.vrVehicleMenuStyle, True the terminal look, False the old two panels
    bool  g_style = true;

    // 04/12: the terminal look's one panel, in pixels and metres, and where it opens
    constexpr uint32_t TermW = 1600, TermH = 1000;
    constexpr float    TermWidth = 1.40f, TermAhead = 1.15f, TermBelow = 0.12f;
    // Its layout (pixels)
    constexpr float TabsTop = 42.0f, TabsBottom = 98.0f, TabW = 220.0f, TabsRight = 1556.0f;
    constexpr float SubTop = 132.0f, SubBottom = 176.0f, SubLeft = 48.0f, SubRight = 1552.0f;
    constexpr float ListL = 48.0f, ListR = 696.0f, ListTop = 208.0f, ListRowH = 52.0f, ListGap = 4.0f;
    constexpr uint32_t ListRows = 11;
    constexpr float ArrowL = 704.0f, ArrowR = 736.0f;
    constexpr float DetL = 752.0f, DetR = 1552.0f;
    constexpr float PrevT = 208.0f, PrevB = 500.0f;
    constexpr float StatT = 676.0f, StatB = 756.0f;
    constexpr float GoT = 812.0f, GoB = 876.0f;
    constexpr float CtrlL = 676.0f, CtrlR = 1552.0f, CtrlTop = 254.0f, CtrlRowH = 39.0f, CtrlKeyW = 330.0f;
    constexpr float DiagL = 48.0f, DiagR = 648.0f, DiagT = 204.0f, DiagB = 600.0f;
    constexpr float HintsY = 936.0f, FooterY = 972.0f;
    // Its hover targets past the old ones
    constexpr int32_t TopTabTargets  = 40;
    constexpr int32_t SubTabTargets  = 50;
    constexpr int32_t ScrollUpTarget = 3, ScrollDownTarget = 4;
    constexpr int32_t CtrlRowTargets = 400;

    bool english() {
      return vrOptionsMenuEnglish();
    }

    const char* tr(const char* portuguese, const char* englishText) {
      return english() ? englishText : portuguese;
    }

    // UTF-8 in the panel font's code page (Windows-1252: the game's font); what it lacks as '?'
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

    // Upper case in Windows-1252 (the accented small letters 0xE0-0xFE, but 0xF7)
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

    void outline(VrPaintList& list, float l, float t, float r, float b, float radius, float thick, const VrColour& line, const VrColour& inside) {
      list.fillRoundedRect(l, t, r, b, radius, line);
      list.fillRoundedRect(l + thick, t + thick, r - thick, b - thick, std::max(radius - thick, 0.0f), inside);
    }

    // The frame's corner accents (two short thick strokes at the top left and the bottom right)
    void accents(VrPaintList& list, float l, float t, float r, float b, const VrColour& colour) {
      list.fillRect(l, t, l + 70.0f, t + 6.0f, colour);
      list.fillRect(l, t, l + 6.0f, t + 40.0f, colour);
      list.fillRect(r - 70.0f, b - 6.0f, r, b, colour);
      list.fillRect(r - 6.0f, b - 40.0f, r, b, colour);
    }

    void textAt(VrPaintList& list, const VrPaintFont& font, const std::string& text, float x, float cy, float scale, float maxWidth,
                uint32_t align, const VrColour& colour) {
      float width = VrPaintList::measureText(font, text, 1.0f);

      if (width <= 0.0f)
        return;

      scale = std::min(scale, maxWidth / width);
      float capitals = font.metrics.glyph('A').ascent * scale;
      float left = align == 0 ? x : align == 1 ? x - 0.5f * width * scale : x - width * scale;
      list.drawText(font, text, left, cy + 0.5f * capitals, scale, colour);
    }

    uintptr_t playerRef() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    }

    template <typename T>
    T field(uintptr_t object, uintptr_t offset) {
      T value { };

      if (object && VrGameMemory::readable(object + offset, sizeof(T)))
        std::memcpy(&value, reinterpret_cast<const void*>(object + offset), sizeof(T));

      return value;
    }

    // The player in an interior (his parent cell's flag 1)
    bool inInterior(uintptr_t player) {
      constexpr uintptr_t RefParentCell = 0x40;
      uintptr_t cell = field<uintptr_t>(player, RefParentCell);
      return cell && VrGameMemory::readable(cell, 0xC4) && (field<uint8_t>(cell, 0x24) & 1);
    }

    // ---- The mods' scripts ----

    // Halo4Warthog.esp's car (ref 0x801). vmA: 0 its state (metres away, or below 0: -2 in use, -3 destroyed, -4 an airlift on,
    // -5 switched off by the mod, -6 its crew mounted), 1 the same checks then ready to move (its health kept as the airlift keeps it,
    // switched off), 2 MoveTo the player + SetAngle Z vmB, 3 SetPos vmB vmC vmD + _H4WAlignAfterLift + Enable, 4 SetPos again,
    // 5 the squared distance (units) from vmB vmC vmD, 6 its health, 7 its 3D loaded, 8 its fuel. Compiles only with the mod (H4WDriveQ)
    void* g_carScript = nullptr;
    bool  g_carTried  = false;
    // P51FlightNV.esp: 0 its state (metres, -1 no mod, -2 piloting, -6 none placed yet), 1 the mod's recall (Summon.gek)
    void* g_planeScript = nullptr;
    bool  g_planeTried  = false;
    void* g_sayScript   = nullptr;
    bool  g_sayTried    = false;

    void compileScripts(bool oneOnly = false) {   // stage 28: oneOnly = one script a call (compiled ahead)
      if (!g_carTried) {
        g_carTried = true;
        g_carScript = vrNvseCompile(
          "ref rWho\nfloat vmA\nfloat vmB\nfloat vmC\nfloat vmD\nref vmCar\nref vmCraft\narray_var vmFl\nfloat vmV\nfloat vmX\nfloat vmY\nfloat vmZ\n"
          "Begin Function { rWho, vmA, vmB, vmC, vmD }\n"
          "let vmCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n"
          "if eval (IsFormValid vmCar) == 0\nSetFunctionValue -1\nreturn\nendif\n"
          "if vmA == 0 || vmA == 1\n"
          "if eval (vmCar.GetDisabled) && (vmCar.GetVariable \"iInitialized\") < 0\nSetFunctionValue -3\nreturn\nendif\n"
          "if eval vmCar.GetDead || (vmCar.GetAV Health) <= 0\nSetFunctionValue -3\nreturn\nendif\n"
          "let vmCraft := GetFormFromMod \"Halo4Warthog.esp\" \"D02\"\n"
          "if eval IsFormValid vmCraft\nlet vmFl := vmCraft.AuxVarGetAsArr \"_H4WAirState\"\n"
          "if eval (ar_Size vmFl) == 14\nif eval vmFl[0]\nSetFunctionValue -4\nreturn\nendif\nendif\nendif\n"
          "if eval H4WDriveQ.iActivated || (vmCar.AuxVarGetFlt \"_H4WDriverPhase\") || (player.AuxVarGetFlt \"_H4WPlayerTurret\") || (vmCar.AuxVarGetFlt \"_H4WRemoteDrive\")\n"
          "SetFunctionValue -2\nreturn\nendif\n"
          "if eval (vmCar.AuxVarGetFlt \"_H4WPhase\" 0) || (vmCar.AuxVarGetFlt \"_H4WPhase\" 1) || (vmCar.AuxVarGetFlt \"_H4WPhase\" 2)\n"
          "SetFunctionValue -6\nreturn\nendif\n"
          "if vmCar.GetDisabled\nSetFunctionValue -5\nreturn\nendif\n"
          "if vmA == 0\nlet vmV := (vmCar.GetDistance player) / 69.99\nSetFunctionValue vmV\nreturn\nendif\n"
          "vmCar.AuxVarSetFlt \"_H4WAirHealth\" (vmCar.GetAV Health)\n"
          "vmCar.Disable\nSetFunctionValue 1\nreturn\nendif\n"
          "if vmA == 2\nvmCar.MoveTo player\nvmCar.SetAngle X 0\nvmCar.SetAngle Y 0\nvmCar.SetAngle Z vmB\nSetFunctionValue 1\nreturn\nendif\n"
          "if vmA == 3 || vmA == 4\nvmCar.SetPos X vmB\nvmCar.SetPos Y vmC\nvmCar.SetPos Z vmD\n"
          "if vmA == 3\nvmCar.AuxVarSetFlt \"_H4WAlignAfterLift\" 1\nvmCar.Enable\nendif\nSetFunctionValue 1\nreturn\nendif\n"
          "if vmA == 5\nlet vmX := (vmCar.GetPos X) - vmB\nlet vmY := (vmCar.GetPos Y) - vmC\nlet vmZ := (vmCar.GetPos Z) - vmD\n"
          "let vmV := vmX * vmX + vmY * vmY + vmZ * vmZ\nSetFunctionValue vmV\nreturn\nendif\n"
          "if vmA == 6\nlet vmV := vmCar.GetAV Health\nSetFunctionValue vmV\nreturn\nendif\n"
          "if vmA == 7\nlet vmV := vmCar.HasLoaded3D\nSetFunctionValue vmV\nreturn\nendif\n"
          "if vmA == 8\nlet vmV := vmCar.AuxVarGetFlt \"_fuelAmount\"\nSetFunctionValue vmV\nreturn\nendif\n"
          "if vmA == 9\nif vmCar.GetDisabled\nvmCar.Enable\nSetFunctionValue 1\nreturn\nendif\nSetFunctionValue 0\nreturn\nendif\n"
          "SetFunctionValue -9\nEnd\n");
        Logger::info(str::format("VR: Vehicle menu: the Warthog's script ", g_carScript ? "compiled (Halo4Warthog.esp loaded)"
          : "did NOT compile (Halo4Warthog.esp not loaded?): the cars cannot be called"));
        if (oneOnly)
          return;
      }

      if (!g_planeTried) {
        g_planeTried = true;
        g_planeScript = vrNvseCompile(
          "ref rWho\nfloat vmA\nfloat vmB\nfloat vmC\nfloat vmD\nref vmCraft\nfloat vmV\nint vmI\n"
          "Begin Function { rWho, vmA, vmB, vmC, vmD }\n"
          "set vmI to GetModIndex \"P51FlightNV.esp\"\nif vmI >= 255\nSetFunctionValue -1\nreturn\nendif\n"
          "if vmA == 1\nCall (CompileScript \"P51Flight/Summon.gek\")\nSetFunctionValue 1\nreturn\nendif\n"
          "if eval player.AuxVarGetFlt \"_P51Piloting\"\nSetFunctionValue -2\nreturn\nendif\n"
          "let vmCraft := player.AuxVarGetRef \"_P51Craft\"\n"
          "if eval (IsFormValid vmCraft) == 0\nSetFunctionValue -6\nreturn\nendif\n"
          "let vmV := (vmCraft.GetDistance player) / 69.99\nSetFunctionValue vmV\nEnd\n");
        Logger::info(str::format("VR: Vehicle menu: the P-51's script ", g_planeScript ? "compiled" : "did NOT compile: the planes cannot be called"));
        if (oneOnly)
          return;
      }

      if (!g_sayTried) {
        g_sayTried = true;
        g_sayScript = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
          "if fB == 0\n"
          "if fA == 1\nMessageEx \"Carro pronto na sua frente\"\n"
          "elseif fA == 2\nMessageEx \"Sem lugar livre e plano aqui na frente para o carro\"\n"
          "elseif fA == 3\nMessageEx \"BT na sua frente\"\n"
          "elseif fA == 4\nMessageEx \"Sem lugar livre para o BT aqui na frente\"\n"
          "elseif fA == 5\nMessageEx \"Nao da para chamar em lugar fechado\"\n"
          "endif\n"
          "else\n"
          "if fA == 1\nMessageEx \"Car ready in front of you\"\n"
          "elseif fA == 2\nMessageEx \"No clear, level spot ahead for the car\"\n"
          "elseif fA == 3\nMessageEx \"BT in front of you\"\n"
          "elseif fA == 4\nMessageEx \"No clear spot ahead for BT\"\n"
          "elseif fA == 5\nMessageEx \"Vehicles cannot be called indoors\"\n"
          "endif\n"
          "endif\nEnd\n");
      }
    }

    void say(int code) {
      uintptr_t player = playerRef();

      if (g_sayScript && player)
        vrNvseRunRefNumbers(g_sayScript, reinterpret_cast<void*>(player), float(code), english() ? 1.0f : 0.0f, 0.0f);
    }

    double carScript(float mode, float b = 0.0f, float c = 0.0f, float d = 0.0f) {
      double result = -99.0;

      if (!g_carScript || !vrNvseNumberRefNumbers(g_carScript, reinterpret_cast<void*>(playerRef()), mode, b, c, d, result))
        return -99.0;

      return result;
    }

    double planeScript(float mode) {
      double result = -99.0;

      if (!g_planeScript || !vrNvseNumberRefNumbers(g_planeScript, reinterpret_cast<void*>(playerRef()), mode, 0.0f, 0.0f, 0.0f, result))
        return -99.0;

      return result;
    }

    // ---- A spot for the car: a few metres ahead, the ground under its footprint level and near the player's height, nothing between ----

    struct Spot {
      VrVector3 at = { };   // game units: the centre, on the ground
      float     yawDegrees = 0.0f;
      float     metres = 0.0f;
      float     angle = 0.0f;
      int       tried = 0;
      std::string why;
    };

    bool findCarSpot(uintptr_t player, Spot& spot) {
      const float u = VrGameUnitsPerMetre;
      VrVector3 feet = field<VrVector3>(player, VrGame::RefLocation);
      float heading = field<float>(player, VrGame::RefHeading);
      VrVector3 fwd  = { std::sin(heading), std::cos(heading), 0.0f };
      VrVector3 side = { std::cos(heading), -std::sin(heading), 0.0f };
      // The mod's own footprint of the car (H4WAir/FindZone.gek: x across, y along, in units)
      static constexpr float Across[] = { 0.0f, -109.0f, 109.0f, -109.0f, 109.0f, 0.0f, 0.0f };
      static constexpr float Along[]  = { 0.0f, -226.0f, -226.0f, 202.0f, 202.0f, -244.0f, 214.0f };
      const float dists[]  = { g_ahead, g_ahead + 2.0f, g_ahead - 1.0f, g_ahead + 4.0f, g_ahead + 6.0f };
      static constexpr float Angles[] = { 0.0f, 20.0f, -20.0f, 40.0f, -40.0f, 65.0f, -65.0f };
      int steep = 0, blocked = 0, uneven = 0, noGround = 0;

      for (float angle : Angles) {
        for (float dist : dists) {
          float a = heading + angle * 0.0174533f;
          VrVector3 way = { std::sin(a), std::cos(a), 0.0f };
          VrVector3 centre = feet + way * (dist * u);
          float low = 1e9f, high = -1e9f;
          bool ok = true;
          spot.tried++;

          for (uint32_t i = 0; i < 7 && ok; i++) {
            VrVector3 p = centre + side * Across[i] + fwd * Along[i];
            VrVector3 top    = { p.x, p.y, feet.z + 3.5f * u };
            VrVector3 bottom = { p.x, p.y, feet.z - 8.0f * u };
            float share = 1.0f;
            int hit = vrNetRay(top, bottom, share);

            if (hit < 0) {
              spot.why = "no ray (the game's ray not hooked yet)";
              return false;
            }

            if (hit == 0) {
              ok = false;
              noGround++;
              break;
            }

            float z = top.z + (bottom.z - top.z) * share;
            low  = std::min(low, z);
            high = std::max(high, z);
          }

          if (!ok)
            continue;

          if (std::fabs(high - feet.z) > 2.5f * u || std::fabs(low - feet.z) > 3.0f * u) {
            steep++;
            continue;
          }

          if (high - low > 0.5f * u) {
            uneven++;
            continue;
          }

          // Nothing between the player and it (from in front of his chest), nothing in the car's own length at its body's height
          float share = 1.0f;
          VrVector3 chest  = feet + way * (0.6f * u) + VrVector3 { 0.0f, 0.0f, 1.3f * u };
          VrVector3 middle = { centre.x, centre.y, high + 1.0f * u };

          if (vrNetRay(chest, middle, share) == 1 && share < 0.97f) {
            blocked++;
            continue;
          }

          VrVector3 rear  = centre - fwd * (2.7f * u) + VrVector3 { 0.0f, 0.0f, high - centre.z + 0.9f * u };
          VrVector3 front = centre + fwd * (2.5f * u) + VrVector3 { 0.0f, 0.0f, high - centre.z + 0.9f * u };

          if (vrNetRay(rear, front, share) == 1) {
            blocked++;
            continue;
          }

          float yaw = std::fmod(heading * 57.29578f, 360.0f);
          spot.at = { centre.x, centre.y, high };
          spot.yawDegrees = yaw < 0.0f ? yaw + 360.0f : yaw;
          spot.metres = dist;
          spot.angle = angle;
          return true;
        }
      }

      spot.why = str::format(spot.tried, " spots tried: ", noGround, " with no ground under a point, ", steep, " more than 2.5 m over or under the player, ",
        uneven, " not level (over 0.5 m), ", blocked, " with something between or in the way");
      return false;
    }

    // ---- The car's call, over a second (the frame's thread; each step's scripts on the game's main loop) ----

    struct CarCall {
      int       step = 0;      // 0 none, 1 checked + switched off, 2 placed, 3 checked again, 4 done
      float     clock = 0.0f;
      Spot      spot;
      uint32_t  number = 0;
      uint32_t  model = 0;
    };

    CarCall g_car;
    uint32_t g_calls = 0;
    bool g_carReEnable = false;   // stage 28 (item 12): a load came while our call had it switched off

    void carCallTick(float dt) {
      if (g_car.step == 0)
        return;

      g_car.clock += dt;
      const float u = VrGameUnitsPerMetre;

      if (g_car.step == 1 && g_car.clock >= 0.15f) {
        g_car.step = 0;   // set again by the job
        vrNvseRunOnMainLoop([] {
          const Spot& s = g_car.spot;
          double moved = carScript(2.0f, s.yawDegrees);
          double placed = carScript(3.0f, s.at.x, s.at.y, s.at.z + 3.0f);
          Logger::info(str::format("VR: Vehicle menu: call #", g_car.number, ": the car moved as the mod's airlift lands it (MoveTo player, SetAngle Z ", s.yawDegrees,
            " ", moved == 1.0 ? "ok" : "FAILED", "; SetPos ", s.at.x, " ", s.at.y, " ", s.at.z + 3.0f, ", _H4WAlignAfterLift, Enable ", placed == 1.0 ? "ok" : "FAILED", ")"));
          say(1);
          g_car.step  = 2;
          g_car.clock = 0.0f;
        }, "the vehicle menu's car placed");
        return;
      }

      // MoveTo is deferred by the engine (the P-51 mod's FinishRecall.gek): a moment later the place checked, set again if it is not there
      if (g_car.step == 2 && g_car.clock >= 0.6f) {
        g_car.step = 0;
        vrNvseRunOnMainLoop([u] {
          const Spot& s = g_car.spot;
          double off = std::sqrt(std::max(carScript(5.0f, s.at.x, s.at.y, s.at.z + 3.0f), 0.0));
          bool again = off > 1.5f * u;

          if (again)
            carScript(4.0f, s.at.x, s.at.y, s.at.z + 3.0f);

          Logger::info(str::format("VR: Vehicle menu: call #", g_car.number, ": 0.6 s later the car is ", off / u, " m from its spot",
            again ? ": set there again (SetPos)" : ""));
          g_car.step  = 3;
          g_car.clock = 0.0f;
        }, "the vehicle menu's car checked");
        return;
      }

      if (g_car.step == 3 && g_car.clock >= 1.5f) {
        g_car.step = 0;
        vrNvseRunOnMainLoop([u] {
          const Spot& s = g_car.spot;
          uintptr_t player = playerRef();
          VrVector3 feet = field<VrVector3>(player, VrGame::RefLocation);
          double off = std::sqrt(std::max(carScript(5.0f, s.at.x, s.at.y, s.at.z + 3.0f), 0.0));
          double health = carScript(6.0f), loaded = carScript(7.0f), fuel = carScript(8.0f);
          Logger::info(str::format("VR: Vehicle menu: call #", g_car.number, " done: the car ", off / u, " m from its spot, ",
            vrLength(VrVector3 { s.at.x - feet.x, s.at.y - feet.y, 0.0f }) / u, " m from the player, its 3D ", loaded >= 0.5 ? "loaded" : "NOT loaded",
            ", health ", health, ", fuel ", fuel, ", drawn as model ", vrOptionsCarModelIndex()));
        }, "the vehicle menu's car reported");
      }
    }

    void callCar(const Entry& e) {
      uintptr_t player = playerRef();
      compileScripts();

      if (!g_carScript) {
        Logger::warn("VR: Vehicle menu: the car cannot be called: the Warthog's script did not compile (Halo4Warthog.esp not loaded?)");
        return;
      }

      if (g_car.step != 0) {
        Logger::info("VR: Vehicle menu: a car call is still on: this one ignored");
        return;
      }

      uint32_t was = vrOptionsCarModelIndex();
      vrOptionsSetVehicleModel(0, e.model);

      Spot spot;

      if (!findCarSpot(player, spot)) {
        Logger::info(str::format("VR: Vehicle menu: '", e.name, "' (model ", was, " -> ", e.model, ") not called: no spot ahead: ", spot.why));
        say(2);
        return;
      }

      uint32_t number = ++g_calls;
      g_car.spot   = spot;
      g_car.number = number;
      g_car.model  = e.model;
      vrNvseRunOnMainLoop([number, was, spot, name = std::string(e.name), model = e.model] {
        double r = carScript(1.0f);
        int code = int(std::lround(r));

        if (code != 1) {
          Logger::info(str::format("VR: Vehicle menu: call #", number, " '", name, "' refused by the mod's checks (", code,
            code == -2 ? ": in use, someone in it" : code == -3 ? ": destroyed" : code == -4 ? ": its airlift is on" : code == -5 ? ": switched off by the mod"
            : code == -6 ? ": its crew mounted" : code == -1 ? ": no car" : ": the script did not run", ")"));
          return;
        }

        Logger::info(str::format("VR: Vehicle menu: call #", number, " '", name, "' (model row ", was, " -> ", model, "): the mod's airlift checks passed, its health kept",
          " (_H4WAirHealth), switched off; its spot ", spot.metres, " m ahead turned ", spot.angle, " degrees (", spot.tried, " tried), the ground ",
          spot.at.z, ", heading ", spot.yawDegrees));
        g_car.step  = 1;
        g_car.clock = 0.0f;
      }, "the vehicle menu's car checked and switched off");
    }

    // 30/11: one of our own cars, on the spot our ray finds ahead (the Warthog's spot search)
    void callOwnCar(const Entry& e) {
      uintptr_t player = playerRef();
      Spot spot;

      if (!player || !findCarSpot(player, spot)) {
        Logger::info(str::format("VR: Vehicle menu: '", e.name, "' not called: no spot ahead: ", spot.why));
        say(2);
        return;
      }

      bool ok = vrOwnCarCall(e.model, spot.at, spot.yawDegrees);
      Logger::info(str::format("VR: Vehicle menu: '", e.name, "' ", ok ? "called" : "NOT called (see VR: Own car)", ": its spot ", spot.metres,
        " m ahead turned ", spot.angle, " degrees (", spot.tried, " tried), heading ", spot.yawDegrees));
    }

    void callVertibird(const Entry& e, float metres, int status) {
      uint32_t was = vrOptionsVertibirdModel();
      vrOptionsSetVehicleModel(2, e.model);

      if (status == 0 && metres < 30.0f) {
        Logger::info(str::format("VR: Vehicle menu: '", e.name, "': model row ", was, " -> ", e.model, "; the Vertibird stands ", metres,
          " m away already: not moved"));
        return;
      }

      uintptr_t player = playerRef();
      float heading = field<float>(player, VrGame::RefHeading);
      Logger::info(str::format("VR: Vehicle menu: '", e.name, "': model row ", was, " -> ", e.model, "; FNVVR's Vertibird call asked with no descent, heading ",
        heading * 57.29578f, " degrees (tags 'VR: Vertibird call:')"));
      vrVertibirdCallNow(heading);
    }

    void callPlane(const Entry& e) {
      compileScripts();
      uint32_t was = vrOptionsPlaneIndex();
      vrOptionsSetVehicleModel(1, e.model);
      uint32_t number = ++g_calls;
      vrNvseRunOnMainLoop([number, was, name = std::string(e.name), model = e.model] {
        double before = planeScript(0.0f);
        double r = planeScript(1.0f);
        double after = planeScript(0.0f);
        Logger::info(str::format("VR: Vehicle menu: call #", number, " '", name, "' (plane row ", was, " -> ", model, "): the P-51 mod's recall (P51Flight/Summon.gek, its '[' key) ",
          r == 1.0 ? "run" : "NOT run", ": the aircraft ", before >= 0.0 ? str::format(before, " m away before") : str::format("state ", before, " before"),
          ", ", after >= 0.0 ? str::format(after, " m after") : str::format("state ", after, " after"), " (it is placed 12 m ahead; its own checks: outdoors, not in combat, not piloting)"));
      }, "the vehicle menu's plane");
    }

    void callTitan(const Entry& e) {
      (void) e;
      uint32_t number = ++g_calls;
      vrNvseRunOnMainLoop([number] {
        float before = 0.0f;
        std::string where;
        int r = vrTitanCallToFront(before, where);
        Logger::info(str::format("VR: Vehicle menu: call #", number, " 'BT': ", r == 1 ? str::format("moved in front of the player from ", before, " m away: ", where)
          : r == 0 ? std::string("no BT of ours (TitanFallout's, nobody in it): not moved") : r == -1 ? str::format("no spot ahead: ", where)
          : std::string("the move's script did not run")));
        say(r == 1 ? 3 : r == -1 ? 4 : 0);
      }, "the vehicle menu's BT");
    }

    // ---- The panels ----

    class VehiclePanels {

    public:

      VehiclePanels(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
      : m_list(painter, backend, VrPanelId::VehicleMenu), m_card(painter, backend, VrPanelId::VehicleCard),
        m_listPaint(ListW, ListH), m_cardPaint(CardW, CardH), m_termPaint(TermW, TermH), m_backend(backend),
        m_images(images) { }

      bool isOpen() const {
        return m_open;
      }

      bool usable() {
        return !m_failed && m_images.font() != nullptr;
      }

      void open(const VrPose& head, const std::string& from) {
        // 04/12: the terminal look, one panel
        if (g_style) {
          openTerm(head, from);
          return;
        }

        VrVector3 forward = vrRotate(head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
        forward.y = 0.0f;
        float length = vrLength(forward);
        forward = length > 1e-3f ? forward * (1.0f / length) : VrVector3 { 0.0f, 0.0f, -1.0f };
        VrVector3 right = { -forward.z, 0.0f, forward.x };
        VrVector3 down  = { 0.0f, 0.14f, 0.0f };
        VrVector3 listAt = head.position + forward * 0.95f - right * 0.24f - down;
        VrVector3 cardAt = head.position + forward * 0.86f + right * 0.50f - down;
        m_listPose = vrComputePanelPoseTowards(head, listAt, vrLength(listAt - head.position), MaxPitch);
        m_listPose.position = listAt;
        m_cardPose = vrComputePanelPoseTowards(head, cardAt, vrLength(cardAt - head.position), MaxPitch);
        m_cardPose.position = cardAt;

        // The category and row of the models in use
        if (!m_chosenOnce) {
          m_chosenOnce = true;
          m_category = 0;
        }

        rebuildRows();
        m_open = true;
        m_triggerWas[0] = m_triggerWas[1] = true;
        m_backWas = true;
        m_hover = -1;
        m_poll = 0.0f;
        m_drawnList.clear();
        m_drawnCard.clear();
        Logger::info(str::format("VR: Vehicle menu: opened (", from, "), category ", m_category, ", ", m_rows.size(), " rows; models in use: car ",
          vrOptionsCarModelIndex(), ", plane ", vrOptionsPlaneIndex(), ", Vertibird ", vrOptionsVertibirdModel()));
      }

      void close(const char* why) {
        if (!m_open)
          return;

        m_open = false;
        m_list.hide();
        m_card.hide();

        for (uint32_t i = 0; i < VrHandCount; i++) {
          if (m_laser[i])
            m_backend.hidePointer(VrHand(i));

          m_laser[i] = false;
        }

        Logger::info(str::format("VR: Vehicle menu: closed (", why, ")"));
      }

      void update(const VrPose* const aims[VrHandCount], const bool triggers[VrHandCount], bool back, float dt, const VrActionState& actions) {
        if (!m_open || m_failed)
          return;

        if (g_style) {
          updateTerm(aims, triggers, back, dt, actions);
          return;
        }

        bool backPressed = back && !m_backWas;
        m_backWas = back;

        if (backPressed) {
          close("B");
          return;
        }

        int32_t hovers[VrHandCount]  = { -1, -1 };
        float   lengths[VrHandCount] = { 2.0f, 2.0f };
        bool    onPanel[VrHandCount] = { false, false };
        bool    pressed[VrHandCount] = { false, false };

        for (uint32_t i = 0; i < VrHandCount; i++) {
          pressed[i] = triggers[i] && !m_triggerWas[i];
          m_triggerWas[i] = triggers[i];

          if (!aims[i])
            continue;

          float x = 0.0f, y = 0.0f, t = 0.0f;

          if (hitPanel(*aims[i], m_listPose, ListWidth, ListW, ListH, x, y, t)) {
            hovers[i] = hitList(x, y);
            lengths[i] = t;
            onPanel[i] = true;
          }

          float x2 = 0.0f, y2 = 0.0f, t2 = 0.0f;

          if (hitPanel(*aims[i], m_cardPose, CardWidth, CardW, CardH, x2, y2, t2) && (!onPanel[i] || t2 < lengths[i])) {
            hovers[i] = hitCard(x2, y2);
            lengths[i] = t2;
            onPanel[i] = true;
          }
        }

        for (uint32_t i = 0; i < VrHandCount; i++) {
          if (pressed[i] && onPanel[i])
            m_hand = i;
        }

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

        // The row under the laser lit; the trigger chooses it (orange, shown on the card): moving the laser to the card never changes it
        m_hover = hovers[m_hand];

        if (pressed[m_hand] && m_hover >= 0)
          press(m_hover);

        if (!m_open)
          return;

        m_poll -= dt;

        if (m_poll <= 0.0f) {
          m_poll = 0.5f;
          readStatus();
        }

        paint();

        if (m_open) {
          m_list.show(m_listPose, ListWidth);
          m_card.show(m_cardPose, CardWidth);
        }
      }

    private:

      VrPaintPanel   m_list;
      VrPaintPanel   m_card;
      VrPaintList    m_listPaint;
      VrPaintList    m_cardPaint;
      VrPaintList    m_termPaint;   // 04/12: the terminal look (the VehicleMenu panel alone)
      IVRBackend&    m_backend;
      VrGameImages&  m_images;

      VrPose      m_listPose;
      VrPose      m_cardPose;
      bool        m_open    = false;
      bool        m_failed  = false;
      bool        m_chosenOnce = false;
      bool        m_triggerWas[VrHandCount] = { true, true };
      bool        m_backWas = true;
      bool        m_laser[VrHandCount] = { false, false };
      uint32_t    m_hand    = uint32_t(VrHand::Right);
      int32_t     m_hover   = -1;
      uint32_t    m_category = 0;
      uint32_t    m_row     = 0;
      std::vector<Entry> m_rows;
      float       m_poll    = 0.0f;
      // The chosen row's state: its text, its colour (0 ready, 1 here, 2 not callable), whether CHAMAR works, the numbers read
      std::string m_status;
      int         m_statusKind = 2;
      bool        m_callable = false;
      float       m_metres = 0.0f;
      int         m_code = 0;
      std::string m_drawnList;
      std::string m_drawnCard;
      // 04/12: the terminal look's state: its tab (0 VEICULOS, 1 CONTROLES), the sub-tab of each, the list's first row shown,
      // the controls page's row pointed at or stepped to, the sticks' steps, A (its press calls on its release, never with Y)
      uint32_t    m_tab = 0;
      uint32_t    m_sub[2] = { 0, 0 };
      uint32_t    m_scroll = 0;
      int32_t     m_ctrlRow = -1;
      VrTerm::StickSteps m_stickY, m_stickX;
      bool        m_aWas = true;
      bool        m_aWithY = false;
      float       m_hp = -1.0f, m_fuel = -1.0f;
      std::string m_drawnTerm;

      static bool hitPanel(const VrPose& aim, const VrPose& pose, float width, uint32_t w, uint32_t h, float& px, float& py, float& t) {
        float height = width * float(h) / float(w);
        VrVector3 right  = vrRotate(pose.orientation, VrVector3 { 1.0f, 0.0f, 0.0f });
        VrVector3 up     = vrRotate(pose.orientation, VrVector3 { 0.0f, 1.0f, 0.0f });
        VrVector3 normal = vrRotate(pose.orientation, VrVector3 { 0.0f, 0.0f, 1.0f });
        VrVector3 way = vrRotate(aim.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
        float facing = vrDot(way, normal);

        if (std::fabs(facing) <= 1e-4f)
          return false;

        t = vrDot(pose.position - aim.position, normal) / facing;

        if (t <= 0.0f || t >= 5.0f)
          return false;

        VrVector3 at = aim.position + way * t;
        float x = vrDot(at - pose.position, right), y = vrDot(at - pose.position, up);

        if (std::fabs(x) > 0.5f * width || std::fabs(y) > 0.5f * height)
          return false;

        px = (x / width + 0.5f) * float(w);
        py = (0.5f - y / height) * float(h);
        return true;
      }

      void rebuildRows() {
        m_rows.clear();
        uint32_t paint = vrOptionsVertibirdModel();

        for (const Entry& e : Entries) {
          // 04/12: the terminal look's sub-tabs: Carros (cars), Aereos (helicopters and planes), Outros (BT)
          bool inTab = !g_style ? e.category == m_category
            : m_sub[0] == 0 ? e.category == 0 : m_sub[0] == 1 ? (e.category == 2 || (e.category == 1 && e.kind != Kind::Titan))
            : m_sub[0] == 3 ? false : e.kind == Kind::Titan || (e.kind == Kind::DrivablesGarage && vrForeignMenuDrivablesLoaded());

          if (!inTab)
            continue;

          // 05/12: the personal helicopters' rows only with their files
          if (e.kind == Kind::Vertibird && !vrOptionsVertibirdModelPresent(e.model))
            continue;

          // 05/12: the personal tanks' rows only with their plugin
          if (e.kind == Kind::OwnCar && !vrOwnCarPresent(e.model))
            continue;

          // The Vertibird's other paints: the one chosen in the VR menu listed after the original
          if (e.kind == Kind::Vertibird && e.model == 8 && paint >= 1 && paint <= 7)
            m_rows.push_back({ 1, Kind::Vertibird, paint, VertibirdPaints[paint], "FNVVR\\Menu\\veic_vertibird.dds" });

          m_rows.push_back(e);
        }

        // 06/12 (user: "the suit ready to use in the Y+A menu"; vr_power_armor.cpp): the ARMADURA sub-tab: the game's power armours loaded
        // (names from the forms), then the parked one sent back to the inventory
        if (g_style && m_sub[0] == 3) {
          const std::vector<VrPowerArmorChoice>& armours = vrPowerArmorChoices();

          for (uint32_t i = 0; i < armours.size(); i++)
            m_rows.push_back({ 3, Kind::PowerArmor, i, armours[i].name.c_str(), "" });

          m_rows.push_back({ 3, Kind::PowerArmorAway, 0, tr("Guardar a armadura parada", "Store the parked armor"), "" });
        }

        if (!g_style && m_rows.size() > MostRows)
          m_rows.resize(MostRows);

        // The row of the model in use
        m_row = 0;

        for (uint32_t i = 0; i < m_rows.size(); i++) {
          if (isCurrent(m_rows[i]))
            m_row = i;
        }

        m_poll = 0.0f;
        followRow();
      }

      static bool isCurrent(const Entry& e) {
        switch (e.kind) {
          case Kind::Car:       return vrOptionsCarModelIndex() == e.model;
          case Kind::Plane:     return vrOptionsPlaneIndex() == e.model || (e.model == 1 && vrOptionsPlaneIndex() == 0);
          case Kind::Vertibird: return vrOptionsVertibirdModel() == e.model;
          default:              return false;
        }
      }

      int32_t hitList(float x, float y) const {
        if (std::hypot(x - IconX, y - CloseY) <= IconR)
          return CloseTarget;

        for (uint32_t c = 0; c < 3; c++) {
          if (std::hypot(x - IconX, y - CatY[c]) <= IconR)
            return CatTargets + int32_t(c);
        }

        for (uint32_t i = 0; i < m_rows.size(); i++) {
          float top = RowTop + float(i) * (RowH + RowGap);

          if (x >= RowL && x <= RowR && y >= top && y <= top + RowH)
            return RowTargets + int32_t(i);
        }

        return -1;
      }

      int32_t hitCard(float x, float y) const {
        if (x >= CallL && x <= CallR && y >= CallT && y <= CallB)
          return CallTarget;

        return -1;
      }

      void press(int32_t target) {
        if (target == CloseTarget) {
          close("the X");
          return;
        }

        if (target >= CatTargets && target < CatTargets + 3) {
          uint32_t c = uint32_t(target - CatTargets);

          if (c != m_category) {
            m_category = c;
            rebuildRows();
            Logger::info(str::format("VR: Vehicle menu: category ", c == 0 ? "cars" : c == 1 ? "helicopters" : "planes", ", ", m_rows.size(), " rows"));
          }

          return;
        }

        if (target >= RowTargets) {
          m_row = std::min<uint32_t>(uint32_t(target - RowTargets), m_rows.empty() ? 0u : uint32_t(m_rows.size() - 1));
          m_poll = 0.0f;
          if (m_row < m_rows.size())
            Logger::info(str::format("VR: Vehicle menu: '", m_rows[m_row].name, "' chosen"));
          return;
        }

        if (target == CallTarget) {
          if (m_row >= m_rows.size())
            return;

          const Entry e = m_rows[m_row];
          readStatus();

          if (!m_callable) {
            Logger::info(str::format("VR: Vehicle menu: CHAMAR on '", e.name, "' refused: ", m_status, " (state ", m_code, ", ", m_metres, " m)"));
            return;
          }

          Logger::info(str::format("VR: Vehicle menu: CHAMAR on '", e.name, "' (", m_status, ")"));
          close("a vehicle called");

          switch (e.kind) {
            case Kind::Car:       callCar(e); break;
            case Kind::OwnCar:    callOwnCar(e); break;
            case Kind::Vertibird: callVertibird(e, m_metres, m_code); break;
            case Kind::Plane:     callPlane(e); break;
            case Kind::Titan:     callTitan(e); break;
            case Kind::DrivablesGarage: vrForeignMenuToggleDrivables("the vehicle menu's row"); break;
            case Kind::PowerArmor:      vrPowerArmorMenuDeliver(e.model, "the vehicle menu"); break;
            case Kind::PowerArmorAway:  vrPowerArmorMenuSendAway("the vehicle menu"); break;
          }
        }
      }

      void setStatus(const std::string& text, int kind, bool callable) {
        m_status = codePage(text);
        m_statusKind = kind;
        m_callable = callable;
      }

      std::string metresText(float metres) const {
        return metres > 999.0f ? str::format(int(metres / 1000.0f + 0.5f), " km") : str::format(int(metres + 0.5f), " m");
      }

      void readStatus() {
        if (m_row >= m_rows.size()) {
          setStatus("", 2, false);
          return;
        }

        const Entry& e = m_rows[m_row];
        uintptr_t player = playerRef();
        compileScripts();
        m_code = 0;
        m_metres = 0.0f;
        m_hp = m_fuel = -1.0f;

        if (player && inInterior(player) && e.kind != Kind::Titan && e.kind != Kind::DrivablesGarage && e.kind != Kind::PowerArmor
         && e.kind != Kind::PowerArmorAway) {
          setStatus(tr("Lugar fechado: chame do lado de fora", "Indoors: call it from outside"), 2, false);
          return;
        }

        switch (e.kind) {
          case Kind::Car: {
            double r = carScript(0.0f);
            m_code = int(std::lround(r));
            m_metres = float(r);
            bool here = r >= 0.0 && r < 12.0;
            bool model = isCurrent(e);

            if (!g_carScript)
              setStatus(tr("Mod do Warthog n\xC3\xA3o carregado", "Warthog mod not loaded"), 2, false);
            else if (r >= 0.0)
              setStatus(here && model ? str::format(tr("J\xC3\xA1 est\xC3\xA1 aqui", "Already here"), " (", metresText(m_metres), ")")
                : str::format(tr("Pronto", "Ready"), " (", metresText(m_metres), model ? "" : tr(", troca o modelo", ", switches the model"), ")"), here && model ? 1 : 0, true);
            else
              setStatus(m_code == -2 ? tr("Em uso: algu\xC3\xA9m dentro", "In use: someone in it") : m_code == -3 ? tr("Destru\xC3\xAD" "do", "Destroyed")
                : m_code == -4 ? tr("Entrega a\xC3\xA9rea em andamento", "Airlift on its way") : m_code == -5 ? tr("Desligado pelo mod", "Switched off by the mod")
                : m_code == -6 ? tr("Tripula\xC3\xA7\xC3\xA3o a bordo", "Crew on board") : tr("Indispon\xC3\xADvel", "Unavailable"), 2, false);
            break;
          }

          case Kind::OwnCar: {
            float metres = 0.0f;
            int code = vrOwnCarMenuStatus(e.model, metres);
            m_code = code;
            m_metres = metres;

            // 01/12: the car's HP and fuel shown; a wreck called again for caps
            float hp = -1.0f, fuel = -1.0f;
            int cost = 0;
            bool known = vrOwnCarCondition(e.model, hp, fuel, cost);
            m_hp = known ? hp : -1.0f;   // 04/12: shown in the terminal look's stat box
            m_fuel = known ? fuel : -1.0f;
            std::string cond = known ? str::format(hp >= 0.0f ? str::format(tr(" \xC2\xB7 vida ", " \xC2\xB7 HP "), int(hp + 0.5f), "%") : std::string(),
              fuel >= 0.0f ? str::format(tr(" \xC2\xB7 comb. ", " \xC2\xB7 fuel "), int(fuel + 0.5f), "%") : std::string()) : std::string();

            if (code == -4)
              setStatus(str::format(tr("Destru\xC3\xAD" "do: chamar um novo por ", "Destroyed: call a new one for "), cost, tr(" tampinhas", " caps")), 2, true);
            else if (code == 1)
              setStatus(str::format(tr("J\xC3\xA1 est\xC3\xA1 aqui", "Already here"), " (", metresText(metres), ")", cond,
                known && (hp < 99.5f || fuel < 99.5f) ? tr(": chamar = consertar / abastecer", ": call = repair / refuel") : ""), 1, true);
            else if (code == 0)
              setStatus(metres >= 0.0f ? str::format(tr("Pronto", "Ready"), " (", metresText(metres), ")") : std::string(tr("Pronto: aparece na frente", "Ready: appears in front")), 0, true);
            else
              setStatus(code == -1 ? tr("FNVVR - Veiculos.esp n\xC3\xA3o carregado", "FNVVR - Veiculos.esp not loaded") : code == -2 ? tr("Voc\xC3\xAA est\xC3\xA1 nele", "You are in it")
                : tr("Indispon\xC3\xADvel", "Unavailable"), 2, false);
            break;
          }

          case Kind::Vertibird: {
            float metres = 0.0f;
            int code = vrVertibirdMenuStatus(metres);
            m_code = code;
            m_metres = metres;
            bool model = isCurrent(e);

            if (code == 0 && metres < 30.0f)
              setStatus(model ? str::format(tr("J\xC3\xA1 est\xC3\xA1 aqui", "Already here"), " (", metresText(metres), ")")
                : str::format(tr("Aqui perto: troca o modelo", "Nearby: switches the model"), " (", metresText(metres), ")"), 1, !model);
            else if (code == 0)
              setStatus(str::format(tr("Pronto", "Ready"), " (", metresText(metres), ")"), 0, true);
            else
              setStatus(code == 1 ? tr("XRE Vertibird n\xC3\xA3o carregado", "XRE Vertibird not loaded") : code == 2 ? tr("Em voo ou em uso", "Flying or in use")
                : code == 3 ? tr("J\xC3\xA1 est\xC3\xA1 vindo", "On its way") : code == 4 ? tr("Vertibird n\xC3\xA3o encontrado", "Vertibird not found")
                : tr("Ocupado", "Busy"), 2, false);
            break;
          }

          case Kind::Plane: {
            double r = planeScript(0.0f);
            m_code = int(std::lround(r));
            m_metres = float(r);
            bool model = isCurrent(e);

            if (!g_planeScript || m_code == -1)
              setStatus(tr("Mod do P-51 n\xC3\xA3o carregado", "P-51 mod not loaded"), 2, false);
            else if (m_code == -2)
              setStatus(tr("Pilotando", "Flying it"), 2, false);
            else if (m_code == -6)
              setStatus(tr("Pronto", "Ready"), 0, true);
            else if (r >= 0.0)
              setStatus(r < 15.0 && model ? str::format(tr("J\xC3\xA1 est\xC3\xA1 aqui", "Already here"), " (", metresText(m_metres), ")")
                : str::format(tr("Pronto", "Ready"), " (", metresText(m_metres), model ? "" : tr(", troca o modelo", ", switches the model"), ")"), r < 15.0 && model ? 1 : 0, true);
            else
              setStatus(tr("Indispon\xC3\xAD" "vel", "Unavailable"), 2, false);
            break;
          }

          case Kind::DrivablesGarage: {
            m_metres = -1.0f;

            if (!vrForeignMenuDrivablesLoaded())
              setStatus(tr("New Vegas Drivables n\xC3\xA3o carregado", "New Vegas Drivables not loaded"), 2, false);
            else if (vrForeignMenuDrivablesOpen())
              setStatus(tr("J\xC3\xA1 aberto: chamar fecha", "Already open: call closes it"), 1, true);
            else
              setStatus(tr("Pronto: abre o menu F10 do mod", "Ready: opens the mod's F10 menu"), 0, true);
            break;
          }

          // 06/12: the power armour (vr_power_armor.cpp vrPowerArmorMenuStatus / vrPowerArmorMenuParked)
          case Kind::PowerArmor: {
            float metres = -1.0f;
            int code = vrPowerArmorMenuStatus(e.model, metres);
            m_code = code;
            m_metres = code == 1 ? metres : -1.0f;

            if (code == 0)
              setStatus(tr("Pronto: aparece aberta na sua frente", "Ready: it appears open in front of you"), 0, true);
            else if (code == 1)
              setStatus(str::format(tr("Pronto: a parada (", "Ready: the parked one ("), metresText(metres), tr(") volta ao invent\xC3\xA1rio", ") goes back to the inventory")), 0, true);
            else
              setStatus(code == -1 ? tr("Armadura at\xC3\xB4mica desligada", "Power armor is off") : code == -2 ? tr("Na partida PvP: compre o especial", "In a PvP match: buy the special")
                : code == -3 ? tr("Saia da armadura vestida primeiro", "Get out of the worn armor first")
                : code == -4 ? tr("Sem treinamento de armadura at\xC3\xB4mica", "No Power Armor Training") : tr("Indispon\xC3\xADvel", "Unavailable"), 2, false);
            break;
          }

          case Kind::PowerArmorAway: {
            float metres = -1.0f;
            int code = vrPowerArmorMenuParked(metres);
            m_code = code;
            m_metres = metres;

            if (code == 1)
              setStatus(str::format(tr("Pronto: volta ao invent\xC3\xA1rio (", "Ready: back to the inventory ("), metresText(metres), ")"), 1, true);
            else
              setStatus(code == -1 ? tr("Armadura at\xC3\xB4mica desligada", "Power armor is off") : tr("Nenhuma armadura parada por perto", "No parked armor nearby"), 2, false);
            break;
          }

          case Kind::Titan: {
            float metres = 0.0f;
            uintptr_t bt = vrTitanWheelTarget(metres);
            m_metres = metres;

            if (vrTitanOrderState() == 4)
              setStatus(tr("Pilotando", "Piloting"), 2, false);
            else if (!bt)
              setStatus(tr("Nenhum BT seu: use o Titan Drop Marker", "No BT of yours: use the Titan Drop Marker"), 2, false);
            else
              setStatus(metres < 8.0f ? str::format(tr("J\xC3\xA1 est\xC3\xA1 aqui", "Already here"), " (", metresText(metres), ")")
                : str::format(tr("Pronto", "Ready"), " (", metresText(metres), ")"), metres < 8.0f ? 1 : 0, true);
            break;
          }
        }
      }

      void drawCircleButton(const VrPaintFont* font, float cx, float cy, bool chosen, bool hovered, const VrImage* icon, const char* glyph) {
        const VrColour& ring = chosen ? Orange : hovered ? Cyan : CyanDim;
        m_listPaint.fillRoundedRect(cx - IconR, cy - IconR, cx + IconR, cy + IconR, IconR, ring);
        m_listPaint.fillRoundedRect(cx - IconR + 4.0f, cy - IconR + 4.0f, cx + IconR - 4.0f, cy + IconR - 4.0f, IconR - 4.0f,
          hovered ? VrColour { 0.05f, 0.10f, 0.12f, 0.92f } : CircleIn);
        const VrColour& tint = chosen ? Orange : White;

        if (icon)
          m_listPaint.drawImage(*icon, VrPaintImageUse::Shape, cx - 36.0f, cy - 36.0f, cx + 36.0f, cy + 36.0f, 0.0f, 0.0f, 1.0f, 1.0f, tint);
        else if (font && glyph)
          textAt(m_listPaint, *font, glyph, cx, cy, 1.0f, 2.0f * IconR - 24.0f, 1, tint);

        // The chosen one's chevron, as the reference
        if (chosen && font)
          textAt(m_listPaint, *font, ">", cx + IconR + 22.0f, cy, 1.0f, 30.0f, 1, Orange);
      }

      void paint() {
        const VrPaintFont* font = m_images.font();
        const VrImage* icons[3] = { m_images.picture(CategoryIcons[0]), m_images.picture(CategoryIcons[1]), m_images.picture(CategoryIcons[2]) };

        // The list
        std::string state = str::format(m_category, "|", m_row, "|", m_hover, "|", english() ? 1 : 0, "|", font ? 1 : 0, "|", m_rows.size());

        for (const Entry& e : m_rows)
          state += str::format("|", isCurrent(e) ? 1 : 0);

        if (state != m_drawnList) {
          m_drawnList = state;
          m_listPaint.clear();

          drawCircleButton(font, IconX, CloseY, false, m_hover == CloseTarget, nullptr, "X");

          for (uint32_t c = 0; c < 3; c++)
            drawCircleButton(font, IconX, CatY[c], c == m_category, m_hover == CatTargets + int32_t(c), icons[c], c == 0 ? "C" : c == 1 ? "H" : "A");

          outline(m_listPaint, FrameL, FrameT, FrameR, FrameB, 12.0f, 3.0f, CyanDim, Back);
          accents(m_listPaint, FrameL, FrameT, FrameR, FrameB, Cyan);

          if (font) {
            textAt(m_listPaint, *font, upper(codePage(tr("Ve\xC3\xAD" "culos", "Vehicles"))), FrameL + 40.0f, 72.0f, 1.25f, 500.0f, 0, White);
            const char* cat = m_category == 0 ? tr("Carros", "Cars") : m_category == 1 ? tr("Helic\xC3\xB3pteros", "Helicopters") : tr("Avi\xC3\xB5" "es", "Planes");
            textAt(m_listPaint, *font, codePage(cat), FrameR - 40.0f, 72.0f, 0.75f, 330.0f, 2, Cyan);
          }

          m_listPaint.fillRect(FrameL + 20.0f, 108.0f, FrameR - 20.0f, 110.0f, CyanDim);

          for (uint32_t i = 0; i < m_rows.size(); i++) {
            const Entry& e = m_rows[i];
            float top = RowTop + float(i) * (RowH + RowGap), bottom = top + RowH, middle = 0.5f * (top + bottom);
            bool chosen = i == m_row, hovered = m_hover == RowTargets + int32_t(i);

            if (chosen)
              outline(m_listPaint, RowL, top, RowR, bottom, 10.0f, 3.0f, Orange, OrangeIn);
            else
              outline(m_listPaint, RowL, top, RowR, bottom, 10.0f, 2.0f, hovered ? Cyan : VrColour { 0.30f, 0.86f, 0.96f, 0.18f }, RowBack);

            const VrColour& tint = chosen ? White : Cyan;

            if (icons[e.category])
              m_listPaint.drawImage(*icons[e.category], VrPaintImageUse::Shape, RowL + 24.0f, middle - 30.0f, RowL + 84.0f, middle + 30.0f, 0.0f, 0.0f, 1.0f, 1.0f, tint);

            if (font) {
              std::string name = codePage(e.name);
              textAt(m_listPaint, *font, name, RowL + 112.0f, middle, 1.0f, 560.0f, 0, chosen ? Orange : White);

              if (isCurrent(e))
                textAt(m_listPaint, *font, codePage(tr("em uso", "in use")), RowR - 24.0f, middle, 0.62f, 150.0f, 2, chosen ? Orange : CyanDim);
            }
          }

          if (!m_listPaint.vertices().empty() && !m_list.paint(m_listPaint)) {
            Logger::err("VR: Vehicle menu: failed to draw the list, closed (not opened again this session)");
            m_failed = true;
            close("failed to draw");
            return;
          }
        }

        // The card
        const Entry* e = m_row < m_rows.size() ? &m_rows[m_row] : nullptr;
        const VrImage* picture = e ? m_images.picture(e->picture) : nullptr;
        std::string cardState = str::format(e ? e->name : "-", "|", m_status, "|", m_statusKind, "|", m_callable ? 1 : 0, "|", m_hover == CallTarget ? 1 : 0,
          "|", picture ? 1 : 0, "|", english() ? 1 : 0, "|", font ? 1 : 0);

        if (cardState == m_drawnCard)
          return;

        m_drawnCard = cardState;
        m_cardPaint.clear();
        float w = float(CardW);
        outline(m_cardPaint, 0.0f, 0.0f, w, float(CardH), 12.0f, 3.0f, CyanDim, Back);
        accents(m_cardPaint, 0.0f, 0.0f, w, float(CardH), Cyan);

        if (font && e)
          textAt(m_cardPaint, *font, upper(codePage(e->name)), 36.0f, 62.0f, 1.05f, w - 72.0f, 0, White);

        m_cardPaint.fillRect(30.0f, 94.0f, w - 30.0f, 96.0f, CyanDim);

        if (picture)
          m_cardPaint.drawImage(*picture, VrPaintImageUse::Picture, PicL, PicT, PicR, PicB, 0.0f, 0.0f, 1.0f, 1.0f, VrColour { 1.0f, 1.0f, 1.0f, 1.0f });
        else {
          m_cardPaint.fillRoundedRect(PicL, PicT, PicR, PicB, 8.0f, RowBack);

          if (font && e && icons[e->category])
            m_cardPaint.drawImage(*icons[e->category], VrPaintImageUse::Shape, 0.5f * (PicL + PicR) - 90.0f, 0.5f * (PicT + PicB) - 90.0f,
              0.5f * (PicL + PicR) + 90.0f, 0.5f * (PicT + PicB) + 90.0f, 0.0f, 0.0f, 1.0f, 1.0f, CyanDim);
        }

        if (font) {
          const VrColour& c = m_statusKind == 0 ? Cyan : m_statusKind == 1 ? Cyan : Red;
          textAt(m_cardPaint, *font, m_status, 0.5f * w, 570.0f, 0.85f, w - 60.0f, 1, c);
        }

        bool hot = m_hover == CallTarget && m_callable;
        const VrColour& line = m_callable ? Orange : Grey;
        outline(m_cardPaint, CallL, CallT, CallR, CallB, 10.0f, 3.0f, line,
          hot ? VrColour { 0.55f, 0.27f, 0.05f, 0.95f } : m_callable ? OrangeIn : VrColour { 0.08f, 0.08f, 0.08f, 0.9f });

        if (e && icons[e->category])
          m_cardPaint.drawImage(*icons[e->category], VrPaintImageUse::Shape, CallL + 40.0f, 0.5f * (CallT + CallB) - 40.0f, CallL + 120.0f,
            0.5f * (CallT + CallB) + 40.0f, 0.0f, 0.0f, 1.0f, 1.0f, m_callable ? White : Grey);

        if (font)
          textAt(m_cardPaint, *font, upper(codePage(tr("Chamar ve\xC3\xAD" "culo", "Call vehicle"))), 0.5f * (CallL + CallR) + 40.0f, 0.5f * (CallT + CallB),
            1.2f, CallR - CallL - 200.0f, 1, line);

        if (!m_card.paint(m_cardPaint)) {
          Logger::err("VR: Vehicle menu: failed to draw the card, closed (not opened again this session)");
          m_failed = true;
          close("failed to draw");
        }
      }


      // ---- 04/12 (user: the menu as New Vegas Drivables' F10 menu, a Pip-Boy green terminal, and a CONTROLES tab): the terminal look ----

      static const char* subName(uint32_t tab, uint32_t sub) {
        if (tab == 0)
          return sub == 0 ? tr("Carros", "Cars") : sub == 1 ? tr("A\xC3\xA9reos", "Aircraft") : sub == 2 ? tr("Outros", "Others")
            : tr("Armadura", "Power armor");

        uint32_t count = 0;
        const VrControlPage* pages = vrVehicleControlPages(count);
        return sub < count ? (english() ? pages[sub].tabEn : pages[sub].tabPt) : "";
      }

      static uint32_t subCount(uint32_t tab) {
        uint32_t count = 0;
        vrVehicleControlPages(count);
        return tab == 0 ? 4u : count;   // 06/12: + Armadura
      }

      const VrControlPage* controlPage() const {
        uint32_t count = 0;
        const VrControlPage* pages = vrVehicleControlPages(count);
        return m_sub[1] < count ? &pages[m_sub[1]] : nullptr;
      }

      // For the log, in plain letters
      std::string where() const {
        uint32_t count = 0;
        const VrControlPage* pages = vrVehicleControlPages(count);
        uint32_t sub = m_sub[m_tab];
        return m_tab == 0 ? str::format("VEICULOS > ", sub == 0 ? "Carros" : sub == 1 ? "Aereos" : sub == 2 ? "Outros" : "Armadura")
          : str::format("CONTROLES > ", sub < count ? pages[sub].tabEn : "?");
      }

      // The list's first row shown keeps the chosen one in view
      void followRow() {
        uint32_t total = uint32_t(m_rows.size());

        if (m_row < m_scroll)
          m_scroll = m_row;
        else if (m_row >= m_scroll + ListRows)
          m_scroll = m_row + 1 - ListRows;

        m_scroll = std::min(m_scroll, total > ListRows ? total - ListRows : 0u);
      }

      void openTerm(const VrPose& head, const std::string& from) {
        m_listPose = VrTerm::placeAhead(head, TermAhead, TermBelow, MaxPitch);
        rebuildRows();
        m_open = true;
        m_triggerWas[0] = m_triggerWas[1] = true;
        m_backWas = true;
        m_aWas = true;
        m_aWithY = true;   // the A of the Y+A that opened it never calls
        m_hover = -1;
        m_poll = 0.0f;
        m_stickX.reset();
        m_stickY.reset();
        m_drawnTerm.clear();
        m_card.hide();
        Logger::info(str::format("VR: Vehicle menu: opened (", from, ", terminal look), tab ", where(), ", ", m_rows.size(), " rows; models in use: car ",
          vrOptionsCarModelIndex(), ", plane ", vrOptionsPlaneIndex(), ", Vertibird ", vrOptionsVertibirdModel()));
      }

      void setTab(uint32_t tab, uint32_t sub, const char* by) {
        tab = std::min(tab, 1u);
        sub = std::min(sub, subCount(tab) - 1);

        if (tab == m_tab && sub == m_sub[tab])
          return;

        m_tab = tab;
        m_sub[tab] = sub;
        m_ctrlRow = -1;

        if (tab == 0) {
          m_scroll = 0;
          rebuildRows();
        }

        Logger::info(str::format("VR: Vehicle menu: tab ", where(), " (", by, ")", tab == 0 ? str::format(", ", m_rows.size(), " rows") : std::string()));
      }

      // Left / right: every sub-tab of both tabs in a row, round
      void stepTab(int32_t dir) {
        uint32_t n0 = subCount(0), n1 = subCount(1), all = n0 + n1;
        uint32_t at = m_tab == 0 ? m_sub[0] : n0 + m_sub[1];
        at = (at + all + uint32_t(dir > 0 ? 1 : all - 1)) % all;

        if (at < n0)
          setTab(0, at, "the stick");
        else
          setTab(1, at - n0, "the stick");
      }

      void stepRow(int32_t dir) {
        if (m_tab == 0) {
          if (m_rows.empty())
            return;

          uint32_t n = uint32_t(m_rows.size());
          m_row = (m_row + n + uint32_t(dir > 0 ? 1 : n - 1)) % n;
          followRow();
          m_poll = 0.0f;
          Logger::info(str::format("VR: Vehicle menu: '", m_rows[m_row].name, "' chosen (the stick)"));
        } else if (const VrControlPage* page = controlPage()) {
          int32_t n = int32_t(page->count);
          m_ctrlRow = m_ctrlRow < 0 ? (dir > 0 ? 0 : n - 1) : (m_ctrlRow + n + dir) % n;
        }
      }

      int32_t hitTerm(float x, float y) const {
        // The top tabs, right to left: FECHAR, CONTROLES, VEICULOS
        if (y >= TabsTop && y <= TabsBottom) {
          for (int32_t i = 0; i < 3; i++) {
            float r = TabsRight - float(i) * (TabW + 8.0f), l = r - TabW;

            if (x >= l && x <= r)
              return i == 0 ? CloseTarget : TopTabTargets + (2 - i);
          }
        }

        if (y >= SubTop && y <= SubBottom) {
          uint32_t n = subCount(m_tab);
          float w = std::min(210.0f, (SubRight - SubLeft) / float(n));
          int32_t i = int32_t((x - SubLeft) / w);

          if (x >= SubLeft && i >= 0 && i < int32_t(n))
            return SubTabTargets + i;
        }

        if (m_tab == 0) {
          for (uint32_t i = 0; i < ListRows && m_scroll + i < m_rows.size(); i++) {
            float top = ListTop + float(i) * (ListRowH + ListGap);

            if (x >= ListL && x <= ListR && y >= top && y <= top + ListRowH)
              return RowTargets + int32_t(m_scroll + i);
          }

          if (m_rows.size() > ListRows && x >= ArrowL && x <= ArrowR) {
            float bottom = ListTop + float(ListRows) * (ListRowH + ListGap) - ListGap;

            if (y >= ListTop && y <= ListTop + 40.0f)
              return ScrollUpTarget;

            if (y >= bottom - 40.0f && y <= bottom)
              return ScrollDownTarget;
          }

          if (x >= DetL && x <= DetR && y >= GoT && y <= GoB)
            return CallTarget;
        } else if (const VrControlPage* page = controlPage()) {
          for (uint32_t i = 0; i < page->count; i++) {
            float top = CtrlTop + float(i) * CtrlRowH;

            if (x >= CtrlL && x <= CtrlR && y >= top && y < top + CtrlRowH)
              return CtrlRowTargets + int32_t(i);
          }
        }

        return -1;
      }

      void pressTerm(int32_t target) {
        if (target >= TopTabTargets && target < TopTabTargets + 2) {
          uint32_t tab = uint32_t(target - TopTabTargets);
          setTab(tab, m_sub[tab], "the laser");
          return;
        }

        if (target >= SubTabTargets && target < SubTabTargets + 16) {
          setTab(m_tab, uint32_t(target - SubTabTargets), "the laser");
          return;
        }

        if (target == ScrollUpTarget || target == ScrollDownTarget) {
          uint32_t total = uint32_t(m_rows.size());
          uint32_t most = total > ListRows ? total - ListRows : 0u;
          m_scroll = target == ScrollUpTarget ? (m_scroll > 3 ? m_scroll - 3 : 0u) : std::min(most, m_scroll + 3);
          return;
        }

        if (target >= CtrlRowTargets) {
          m_ctrlRow = target - CtrlRowTargets;
          return;
        }

        // The rows, CHAMAR and the close as the old panels
        press(target);
      }

      void updateTerm(const VrPose* const aims[VrHandCount], const bool triggers[VrHandCount], bool back, float dt, const VrActionState& actions) {
        bool backPressed = back && !m_backWas;
        m_backWas = back;

        if (backPressed) {
          close("B");
          return;
        }

        int32_t hovers[VrHandCount]  = { -1, -1 };
        float   lengths[VrHandCount] = { 2.0f, 2.0f };
        bool    onPanel[VrHandCount] = { false, false };
        bool    pressed[VrHandCount] = { false, false };

        for (uint32_t i = 0; i < VrHandCount; i++) {
          pressed[i] = triggers[i] && !m_triggerWas[i];
          m_triggerWas[i] = triggers[i];
          float x = 0.0f, y = 0.0f, t = 0.0f;

          if (aims[i] && VrTerm::hitPanel(*aims[i], m_listPose, TermWidth, TermW, TermH, x, y, t)) {
            hovers[i] = hitTerm(x, y);
            lengths[i] = t;
            onPanel[i] = true;
          }
        }

        for (uint32_t i = 0; i < VrHandCount; i++) {
          if (pressed[i] && onPanel[i])
            m_hand = i;
        }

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

        // A controls row under the laser is the one lit on the controllers
        if (m_tab == 1 && m_hover >= CtrlRowTargets)
          m_ctrlRow = m_hover - CtrlRowTargets;

        if (pressed[m_hand] && m_hover >= 0)
          pressTerm(m_hover);

        if (!m_open)
          return;

        // The sticks (either; the one pushed further): up / down the rows, sides the sub-tabs
        const VrVector2& a = actions.move;
        const VrVector2& b = actions.turn;
        float sx = std::fabs(a.x) >= std::fabs(b.x) ? a.x : b.x;
        float sy = std::fabs(a.y) >= std::fabs(b.y) ? a.y : b.y;
        bool sideways = std::fabs(sx) > std::fabs(sy);
        int32_t dx = m_stickX.step(sideways ? sx : 0.0f, dt);
        int32_t dy = m_stickY.step(sideways ? 0.0f : sy, dt);

        if (dx)
          stepTab(dx);

        if (dy)
          stepRow(-dy);   // forward = up the list

        // A: CHAMAR on its release, if Y was not held meanwhile (Y+A closes the menu)
        bool aNow = actions.isPressed(VrAction::Activate);
        bool yNow = actions.isPressed(VrAction::PauseHold) || actions.isPressed(VrAction::MenuOption);

        if (aNow && !m_aWas)
          m_aWithY = yNow;
        else if (aNow && yNow)
          m_aWithY = true;

        if (!aNow && m_aWas && !m_aWithY && m_tab == 0) {
          Logger::info("VR: Vehicle menu: A pressed (CHAMAR)");
          press(CallTarget);
        }

        if (!aNow)
          m_aWithY = false;

        m_aWas = aNow;

        if (!m_open)
          return;

        if (m_tab == 0) {
          m_poll -= dt;

          if (m_poll <= 0.0f) {
            m_poll = 0.5f;
            readStatus();
          }
        }

        paintTerm();

        if (m_open)
          m_list.show(m_listPose, TermWidth);
      }

      static const char* captionOf(const Entry& e) {
        switch (e.kind) {
          case Kind::Car:       return tr("Halo Warthog \xC2\xB7 modelo desenhado", "Halo Warthog \xC2\xB7 drawn model");
          case Kind::OwnCar:    return e.model >= 3 ? tr("Tanque pessoal \xC2\xB7 FNVVR", "Personal tank \xC2\xB7 FNVVR")
                                     : tr("Carro pr\xC3\xB3prio do FNVVR", "FNVVR's own car");
          case Kind::Vertibird: return e.model == 14 ? tr("Jato VTOL \xC2\xB7 XRE", "VTOL jet \xC2\xB7 XRE")
                                     : e.model >= 8 ? tr("Helic\xC3\xB3ptero \xC2\xB7 XRE", "Helicopter \xC2\xB7 XRE") : tr("Vertibird \xC2\xB7 XRE", "Vertibird \xC2\xB7 XRE");
          case Kind::Plane:     return tr("Avi\xC3\xA3o \xC2\xB7 P-51 Flight", "Plane \xC2\xB7 P-51 Flight");
          case Kind::Titan:     return tr("Titan \xC2\xB7 TitanFallout", "Titan \xC2\xB7 TitanFallout");
          case Kind::DrivablesGarage: return tr("Menu do mod \xC2\xB7 New Vegas Drivables", "The mod's menu \xC2\xB7 New Vegas Drivables");
          case Kind::PowerArmor:
          case Kind::PowerArmorAway:  return tr("Armadura at\xC3\xB4mica \xC2\xB7 do jogo", "Power armor \xC2\xB7 the game's");
        }

        return "";
      }

      static const char* modOf(const Entry& e) {
        switch (e.kind) {
          case Kind::Car:       return "Halo4Warthog.esp";
          case Kind::OwnCar:    return e.model >= 3 ? "FNVVR - Tanques Pessoal.esp" : "FNVVR - Veiculos.esp";
          case Kind::Vertibird: return "XRocket.esp";
          case Kind::Plane:     return "P51FlightNV.esp";
          case Kind::Titan:     return "TitanFallout.esp";
          case Kind::DrivablesGarage: return "New Vegas Drivables.esm";
          case Kind::PowerArmor:
          case Kind::PowerArmorAway:  return "FNVVR";
        }

        return "";
      }

      static const char* descriptionOf(const Entry& e) {
        switch (e.kind) {
          case Kind::Car:
            return tr("O carro do mod Halo Warthog, desenhado com este modelo; chega na sua frente j\xC3\xA1 pousado.",
                      "The Halo Warthog mod's car, drawn as this model; it arrives in front of you, already landed.");
          case Kind::OwnCar:
            if (e.model >= 3)
              return tr("Anda para onde o anal\xC3\xB3gico esquerdo aponta; a torre segue o seu olhar. Gatilho atira, B troca de banco, A sai.",
                        "Drives where the left stick points; the turret follows your gaze. Trigger fires, B changes seat, A gets out.");
            return tr("Sem o mod do Warthog: volante na m\xC3\xA3o, bancos para os companheiros. Chamar de novo conserta e abastece.",
                      "No Warthog mod needed: wheel by hand, seats for companions. Calling it again repairs and refuels.");
          case Kind::Vertibird:
            if (e.model == 14)
              return tr("O jato no lugar do Vertibird do XRE: pousa na sua frente; decola na vertical (VTOL), voa com asas, paira devagar e perto do ch\xC3\xA3o.",
                        "The jet instead of the XRE Vertibird: it lands in front of you; takes off straight up (VTOL), flies on its wings, hovers slow and low.");
            return e.model >= 8 ? tr("Este helic\xC3\xB3ptero no lugar do Vertibird do XRE, com os mesmos controles; pousa na hora.",
                                     "This helicopter instead of the XRE Vertibird, same controls; it lands at once.")
              : tr("O Vertibird do XRE com esta pintura; pousa na hora na sua frente.", "The XRE Vertibird in this paint; it lands at once in front of you.");
          case Kind::Plane:
            return tr("O avi\xC3\xA3o do mod P-51 Flight com este modelo; o mod o p\xC3\xB5" "e 12 m \xC3\xA0 frente (ao ar livre, fora de combate).",
                      "The P-51 Flight mod's plane as this model; the mod puts it 12 m ahead (outdoors, out of combat).");
          case Kind::Titan:
            return tr("O seu BT do TitanFallout (ningu\xC3\xA9m dentro) trazido para a sua frente.", "Your TitanFallout BT (nobody in it) brought in front of you.");
          case Kind::DrivablesGarage:
            return tr("Abre o menu F10 do New Vegas Drivables (garagem, cavalos, corrida). Atalho: segure Y e clique o anal\xC3\xB3gico direito.",
                      "Opens New Vegas Drivables' F10 menu (garage, horses, racing). Shortcut: hold Y and click the right stick.");
          case Kind::PowerArmor:
            return tr("Completa (corpo + capacete), em p\xC3\xA9 e aberta na sua frente: A nela entra. Sair: segure A (m\xC3\xA3o vazia) ou menu VR > Corpo.",
                      "Complete (body + helmet), standing open in front of you: A at it gets in. Out: hold A (empty hand) or VR menu > Body.");
          case Kind::PowerArmorAway:
            return tr("A armadura at\xC3\xB4mica parada perto de voc\xC3\xAA volta ao invent\xC3\xA1rio (com a condi\xC3\xA7\xC3\xA3o dela).",
                      "The power armor parked near you goes back to the inventory (its condition kept).");
        }

        return "";
      }

      void paintTerm() {
        const VrPaintFont* font = m_images.font();
        const VrControlPage* page = m_tab == 1 ? controlPage() : nullptr;
        const Entry* e = m_tab == 0 && m_row < m_rows.size() ? &m_rows[m_row] : nullptr;
        const VrImage* picture = e ? m_images.picture(e->picture) : nullptr;

        // Drawn again only when something shown changed
        std::string state = str::format(m_tab, "|", m_sub[0], "|", m_sub[1], "|", m_row, "|", m_scroll, "|", m_hover, "|", m_ctrlRow, "|",
          english() ? 1 : 0, "|", font ? 1 : 0, "|", m_rows.size(), "|", picture ? 1 : 0);

        if (m_tab == 0) {
          state += str::format("|", m_status, "|", m_statusKind, "|", m_callable ? 1 : 0, "|", int(m_metres), "|", int(m_hp), "|", int(m_fuel));

          for (const Entry& r : m_rows)
            state += str::format("|", isCurrent(r) ? 1 : 0);
        }

        if (state == m_drawnTerm)
          return;

        m_drawnTerm = state;
        VrPaintList& list = m_termPaint;
        list.clear();
        VrTerm::frame(list);

        // The title, the top tabs, the sub-tabs
        if (font)
          VrTerm::text(list, *font, VrTerm::upper(codePage(m_tab == 0 ? tr("Ve\xC3\xAD" "culos", "Vehicles") : tr("Controles", "Controls"))),
            56.0f, 72.0f, 40.0f, 620.0f, 0, VrTerm::Bright);

        const char* tabNames[3] = { tr("Ve\xC3\xAD" "culos", "Vehicles"), tr("Controles", "Controls"), tr("[X] Fechar", "[X] Close") };

        for (int32_t i = 0; i < 3; i++) {
          float r = TabsRight - float(i) * (TabW + 8.0f), l = r - TabW;
          uint32_t which = uint32_t(2 - i);
          bool hovered = i == 0 ? m_hover == CloseTarget : m_hover == TopTabTargets + int32_t(which);
          VrTerm::tab(list, font, l, TabsTop, r, TabsBottom, codePage(tabNames[which]), 20.0f, which < 2 && which == m_tab, hovered);
        }

        VrTerm::rule(list, 40.0f, 1560.0f, 116.0f, VrTerm::Faint);
        uint32_t subs = subCount(m_tab);
        float subW = std::min(210.0f, (SubRight - SubLeft) / float(subs));

        for (uint32_t i = 0; i < subs; i++) {
          float l = SubLeft + float(i) * subW;
          VrTerm::tab(list, font, l + 2.0f, SubTop, l + subW - 2.0f, SubBottom, codePage(subName(m_tab, i)), 16.0f, i == m_sub[m_tab],
            m_hover == SubTabTargets + int32_t(i));
        }

        VrTerm::rule(list, 40.0f, 1560.0f, 190.0f, VrTerm::Faint);

        if (m_tab == 0)
          paintVehicles(list, font, e, picture);
        else if (page)
          paintControls(list, font, *page);

        // The hints
        std::vector<std::pair<std::string, std::string>> keys;

        if (m_tab == 0) {
          keys = { { codePage(tr("Gatilho", "Trigger")), codePage(tr("Escolher", "Choose")) }, { "A", codePage(tr("Chamar", "Call")) },
                   { codePage(tr("Anal\xC3\xB3gico", "Stick")), codePage(tr("Linha / aba", "Row / tab")) }, { "B", codePage(tr("Fechar", "Close")) } };
        } else {
          keys = { { codePage(tr("Laser", "Laser")), codePage(tr("Acende os bot\xC3\xB5" "es", "Lights the buttons")) },
                   { codePage(tr("Anal\xC3\xB3gico", "Stick")), codePage(tr("Linha / aba", "Row / tab")) }, { "B", codePage(tr("Fechar", "Close")) } };
        }

        VrTerm::hints(list, font, 56.0f, 1544.0f, HintsY, keys,
          codePage(tr("FNVVR \xC2\xB7 menu de ve\xC3\xAD" "culos \xC2\xB7 Y+A abre e fecha (a p\xC3\xA9) \xC2\xB7 Y+B: menu VR",
                      "FNVVR \xC2\xB7 vehicle menu \xC2\xB7 Y+A opens and closes it (on foot) \xC2\xB7 Y+B: VR menu")), FooterY);

        if (!m_list.paint(list)) {
          Logger::err("VR: Vehicle menu: failed to draw the terminal look, closed (not opened again this session)");
          m_failed = true;
          close("failed to draw");
        }
      }

      void paintVehicles(VrPaintList& list, const VrPaintFont* font, const Entry* e, const VrImage* picture) {
        // The list
        for (uint32_t i = 0; i < ListRows && m_scroll + i < m_rows.size(); i++) {
          uint32_t index = m_scroll + i;
          const Entry& r = m_rows[index];
          float top = ListTop + float(i) * (ListRowH + ListGap);
          VrTerm::row(list, font, ListL, top, ListR, top + ListRowH, VrTerm::upper(codePage(r.name)),
            isCurrent(r) ? VrTerm::upper(codePage(tr("em uso", "in use"))) : std::string(), 21.0f, index == m_row,
            m_hover == RowTargets + int32_t(index));
        }

        if (m_rows.empty() && font)
          VrTerm::text(list, *font, codePage(tr("Nada nesta aba", "Nothing on this tab")), ListL + 16.0f, ListTop + 26.0f, 20.0f, 600.0f, 0, VrTerm::Dim);

        if (m_rows.size() > ListRows) {
          float bottom = ListTop + float(ListRows) * (ListRowH + ListGap) - ListGap;
          bool up = m_scroll > 0, down = m_scroll + ListRows < m_rows.size();
          VrTerm::button(list, font, ArrowL, ListTop, ArrowR, ListTop + 40.0f, "^", 16.0f, up, m_hover == ScrollUpTarget);
          VrTerm::button(list, font, ArrowL, bottom - 40.0f, ArrowR, bottom, "v", 16.0f, down, m_hover == ScrollDownTarget);
          VrTerm::scrollBar(list, 0.5f * (ArrowL + ArrowR) - 2.0f, ListTop + 50.0f, bottom - 50.0f, m_scroll, ListRows, uint32_t(m_rows.size()));
        }

        // The details
        VrTerm::box(list, DetL, PrevT, DetR, PrevB, 2.0f, VrTerm::Faint, VrColour { 0.0f, 0.0f, 0.0f, 0.45f });

        if (picture) {
          // The picture's own shape (16:9) in the middle, a little green
          float h = PrevB - PrevT - 16.0f, w = std::min(DetR - DetL - 16.0f, h * 16.0f / 9.0f);
          float cx = 0.5f * (DetL + DetR);
          list.drawImage(*picture, VrPaintImageUse::Picture, cx - 0.5f * w, PrevT + 8.0f, cx + 0.5f * w, PrevB - 8.0f, 0.0f, 0.0f, 1.0f, 1.0f,
            VrColour { 0.80f, 1.0f, 0.84f, 1.0f });
        } else if (e && e->kind != Kind::PowerArmor && e->kind != Kind::PowerArmorAway) {
          const VrImage* icon = m_images.picture(CategoryIcons[std::min(e->category, 2u)]);

          if (icon)
            list.drawImage(*icon, VrPaintImageUse::Shape, 0.5f * (DetL + DetR) - 80.0f, 0.5f * (PrevT + PrevB) - 80.0f,
              0.5f * (DetL + DetR) + 80.0f, 0.5f * (PrevT + PrevB) + 80.0f, 0.0f, 0.0f, 1.0f, 1.0f, VrTerm::Dim);
        }

        if (!e || !font)
          return;

        VrTerm::text(list, *font, VrTerm::upper(codePage(captionOf(*e))), DetL, 530.0f, 15.0f, DetR - DetL, 0, VrTerm::Dim);
        VrTerm::text(list, *font, VrTerm::upper(codePage(e->name)), DetL, 574.0f, 34.0f, DetR - DetL, 0, VrTerm::Bright);
        VrTerm::block(list, *font, codePage(descriptionOf(*e)), DetL, 606.0f, 15.0f, DetR - DetL, 2, VrTerm::Text);

        // The stat boxes: how far, its condition or its model, the mod it needs
        float bw = (DetR - DetL - 24.0f) / 3.0f;
        bool distKnown = m_statusKind != 2 && m_metres >= 0.0f;
        VrTerm::stat(list, font, DetL, StatT, DetL + bw, StatB, codePage(tr("Dist\xC3\xA2ncia", "Distance")),
          distKnown ? codePage(metresText(m_metres)) : std::string("--"), VrTerm::Bright);

        if (e->kind == Kind::OwnCar)
          VrTerm::stat(list, font, DetL + bw + 12.0f, StatT, DetL + 2.0f * bw + 12.0f, StatB, codePage(tr("Vida / combust\xC3\xADvel", "Health / fuel")),
            m_hp >= 0.0f || m_fuel >= 0.0f ? str::format(m_hp >= 0.0f ? str::format(int(m_hp + 0.5f), "%") : std::string("--"), " / ",
              m_fuel >= 0.0f ? str::format(int(m_fuel + 0.5f), "%") : std::string("--")) : std::string("--"), VrTerm::Bright);
        else if (e->kind == Kind::Titan)
          VrTerm::stat(list, font, DetL + bw + 12.0f, StatT, DetL + 2.0f * bw + 12.0f, StatB, codePage(tr("Tipo", "Kind")), "TITAN", VrTerm::Bright);
        else if (e->kind == Kind::DrivablesGarage)
          VrTerm::stat(list, font, DetL + bw + 12.0f, StatT, DetL + 2.0f * bw + 12.0f, StatB, codePage(tr("Tipo", "Kind")), "MENU F10", VrTerm::Bright);
        else if (e->kind == Kind::PowerArmor) {
          const std::vector<VrPowerArmorChoice>& armours = vrPowerArmorChoices();
          std::string helmet = e->model < armours.size() && !armours[e->model].helmetName.empty() ? armours[e->model].helmetName
            : std::string(tr("Sem capacete", "No helmet"));
          VrTerm::stat(list, font, DetL + bw + 12.0f, StatT, DetL + 2.0f * bw + 12.0f, StatB, codePage(tr("Capacete", "Helmet")),
            VrTerm::upper(codePage(helmet)), VrTerm::Bright);
        }
        else if (e->kind == Kind::PowerArmorAway)
          VrTerm::stat(list, font, DetL + bw + 12.0f, StatT, DetL + 2.0f * bw + 12.0f, StatB, codePage(tr("Tipo", "Kind")),
            VrTerm::upper(codePage(tr("Guardar", "Store"))), VrTerm::Bright);
        else
          VrTerm::stat(list, font, DetL + bw + 12.0f, StatT, DetL + 2.0f * bw + 12.0f, StatB, codePage(tr("Modelo", "Model")),
            VrTerm::upper(codePage(isCurrent(*e) ? tr("Em uso", "In use") : tr("Troca ao chamar", "Switched on call"))), VrTerm::Bright);

        VrTerm::stat(list, font, DetL + 2.0f * bw + 24.0f, StatT, DetR, StatB, "Mod", modOf(*e), VrTerm::Text);

        // The state and CHAMAR
        VrTerm::text(list, *font, VrTerm::upper(m_status), DetL, 786.0f, 17.0f, DetR - DetL, 0, m_statusKind == 2 ? VrTerm::Warn : VrTerm::Bright);
        VrTerm::button(list, font, DetL, GoT, DetR, GoB, codePage(tr("[A] Chamar ve\xC3\xAD" "culo", "[A] Call vehicle")), 26.0f, m_callable,
          m_hover == CallTarget);
      }

      void paintControls(VrPaintList& list, const VrPaintFont* font, const VrControlPage& page) {
        bool en = english();
        uint32_t lit = 0;

        for (uint32_t i = 0; i < page.count; i++)
          lit |= page.rows[i].buttons;

        uint32_t strong = m_ctrlRow >= 0 && uint32_t(m_ctrlRow) < page.count ? page.rows[m_ctrlRow].buttons : 0u;
        vrDrawTouchControllers(list, font, DiagL, DiagT, DiagR, DiagB, lit, strong, en);

        if (!font)
          return;

        VrTerm::rule(list, DiagL, DiagR, 624.0f, VrTerm::Faint);
        VrTerm::text(list, *font, VrTerm::upper(codePage(en ? "Tip" : "Dica")), DiagL, 650.0f, 15.0f, 300.0f, 0, VrTerm::Dim);
        VrTerm::block(list, *font, codePage(en ? page.noteEn : page.notePt), DiagL, 672.0f, 16.0f, DiagR - DiagL, 6, VrTerm::Text);

        // The table: the page's title, then a row per button
        VrTerm::text(list, *font, VrTerm::upper(codePage(en ? page.titleEn : page.titlePt)), CtrlL, 222.0f, 22.0f, CtrlR - CtrlL - 200.0f, 0,
          VrTerm::Bright);
        VrTerm::text(list, *font, VrTerm::upper(codePage(en ? "Button  |  what it does" : u8"Botão  |  função")), CtrlR, 222.0f, 13.0f, 300.0f, 2,
          VrTerm::Dim);

        for (uint32_t i = 0; i < page.count; i++) {
          const VrControlRow& r = page.rows[i];
          float top = CtrlTop + float(i) * CtrlRowH, bottom = top + CtrlRowH - 4.0f, middle = 0.5f * (top + bottom);
          bool chosen = int32_t(i) == m_ctrlRow;

          if (chosen)
            VrTerm::box(list, CtrlL, top, CtrlR, bottom, 2.0f, VrTerm::Bright, VrTerm::Fill);
          else if (i % 2 == 0)
            list.fillRect(CtrlL, top, CtrlR, bottom, VrColour { 0.2f, 0.8f, 0.35f, 0.05f });

          VrTerm::text(list, *font, VrTerm::upper(codePage(en ? r.keyEn : r.keyPt)), CtrlL + 12.0f, middle, 15.0f, CtrlKeyW - 20.0f, 0,
            chosen ? VrTerm::Bright : VrTerm::Bright.faded(0.9f));
          VrTerm::text(list, *font, codePage(en ? r.whatEn : r.whatPt), CtrlL + CtrlKeyW, middle, 16.0f, CtrlR - CtrlL - CtrlKeyW - 12.0f, 0,
            chosen ? VrTerm::Bright : VrTerm::Text);
        }
      }
    };

    std::unique_ptr<VehiclePanels> g_panels;
    std::atomic<bool>              g_asked { false };
    std::string                    g_askedFrom;
    std::atomic<bool>              g_open { false };
    uint32_t                       g_eat = 0;
    bool                           g_comboWas = false;
    bool                           g_said = false;

  }


  void vrVehicleMenuConfigure(bool on, bool chord, float ahead) {
    g_on    = on;
    g_chord = chord;
    g_ahead = std::clamp(ahead, 4.0f, 20.0f);
    Logger::info(str::format("VR: Vehicle menu: ", on ? "on" : "OFF", " (d3d9.vrVehicleMenu); Y+A on foot opens it ", chord ? "(on" : "(off",
      ", d3d9.vrVehicleMenuChord); the VR menu's row Veiculos > Chamar veiculo (menu); the car put ", g_ahead, " m ahead (d3d9.vrVehicleMenuAhead)"));
  }


  // 04/12 (user: the menu in New Vegas Drivables' F10 look, with a CONTROLES tab): d3d9.vrVehicleMenuStyle
  void vrVehicleMenuSetStyle(bool terminal) {
    g_style = terminal;
    Logger::info(str::format("VR: Vehicle menu: ", terminal ? "the terminal look (tabs VEICULOS / CONTROLES)" : "the old two panels", " (d3d9.vrVehicleMenuStyle)"));
  }


  void vrVehicleMenuRequest(const char* from) {
    g_askedFrom = from ? from : "?";
    g_asked.store(true);
  }


  bool vrVehicleMenuOpen() {
    return g_open.load();
  }


  // stage 28 (item 9): one of the menu's scripts compiled ahead (vr_warthog_diag's precompile); false: all done
  bool vrVehicleMenuPrecompileStep() {
    if (g_carTried && g_planeTried && g_sayTried)
      return false;

    compileScripts(true);
    return true;
  }


  void vrVehicleMenuFrame(VrPainter& painter, IVRBackend& backend, VrGameImages& images, VrInputState& input,
                          VrGameStateKind state, const std::function<void()>& closeOthers) {
    // The frame's time (the renderer's screens' hook has none of its own)
    static auto last = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    float dt = std::clamp(std::chrono::duration<float>(now - last).count(), 0.0f, 0.1f);
    last = now;

    if (!g_panels) {
      g_panels = std::make_unique<VehiclePanels>(painter, backend, images);
      Logger::info("VR: Vehicle menu: ready");
    }

    if (state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu) {
      if (g_car.step != 0)
        Logger::info(str::format("VR: Vehicle menu: a load while the car was being placed (step ", g_car.step, "): stopped"));

      if (g_car.step == 1)
        g_carReEnable = true;   // stage 28 (item 12): switched off by us, not yet placed

      g_car.step = 0;
    }
    else if (g_carReEnable && state == VrGameStateKind::InGame) {
      g_carReEnable = false;
      vrNvseRunOnMainLoop([] {
        double r = carScript(9.0f);
        Logger::info(str::format("VR: Vehicle menu: after the load the car our call had switched off: ", r == 1.0 ? "switched on again where it was"
          : r == 0.0 ? "already on" : "the script did not run", " (stage 28)"));
      }, "the vehicle menu's car switched on after a load");
    }

    carCallTick(dt);

    bool inGame = state == VrGameStateKind::InGame;
    bool onFoot = inGame && !vrAircraftPiloting() && !vrTitanModeActive() && !vrWarthogSeatActive();

    // Y+A: opens it on foot, closes it; both kept from the game until let go
    bool y = input.hasActions && (input.actions.isPressed(VrAction::PauseHold) || input.actions.isPressed(VrAction::MenuOption));
    bool a = input.hasActions && (input.actions.isPressed(VrAction::Activate) || input.actions.isPressed(VrAction::MenuSelect));
    bool combo = false;

    if (g_on && g_chord && y && a && !g_comboWas && (onFoot || g_panels->isOpen())) {
      g_comboWas = true;
      combo = true;

      if (g_panels->isOpen())
        g_panels->close("Y+A");
      else
        vrVehicleMenuRequest("Y+A");
    } else if (!y && !a) {
      g_comboWas = false;
    }

    if (g_comboWas) {
      for (VrAction act : { VrAction::PauseHold, VrAction::MenuOption, VrAction::Activate, VrAction::MenuSelect })
        input.actions.setPressed(act, false);
    }

    (void) combo;

    if (g_asked.exchange(false)) {
      if (!g_on) {
        Logger::info(str::format("VR: Vehicle menu: asked (", g_askedFrom, ") but d3d9.vrVehicleMenu is False"));
      } else if (!onFoot || !input.isHeadTracked || !g_panels->usable()) {
        Logger::warn(str::format("VR: Vehicle menu: asked (", g_askedFrom, ") but it cannot be shown now (in game on foot ", onFoot ? 1 : 0,
          ", head tracked ", input.isHeadTracked ? 1 : 0, ", font and drawing ", g_panels->usable() ? 1 : 0, "): not opened"));
      } else {
        if (closeOthers)
          closeOthers();

        if (!g_said) {
          g_said = true;
          compileScripts();
        }

        g_panels->open(input.headPose, g_askedFrom);
      }
    }

    if (g_panels->isOpen() && !inGame)
      g_panels->close("left the game (a menu, a load)");

    if (g_panels->isOpen() && !onFoot)
      g_panels->close("not on foot any more");

    bool wasOpen = g_panels->isOpen();

    if (wasOpen) {
      const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];
      const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
      const VrPose* aims[VrHandCount] = { };
      bool triggers[VrHandCount] = { };
      bool back = false;

      if (input.hasActions) {
        aims[uint32_t(VrHand::Left)]      = left.isActive ? &left.aimPose : nullptr;
        aims[uint32_t(VrHand::Right)]     = right.isActive ? &right.aimPose : nullptr;
        triggers[uint32_t(VrHand::Left)]  = input.actions.isPressed(VrAction::Magazine) || input.actions.isPressed(VrAction::MenuLeftTrigger);
        triggers[uint32_t(VrHand::Right)] = input.actions.isPressed(VrAction::Attack) || input.actions.isPressed(VrAction::MenuSelect)
          || input.actions.isPressed(VrAction::MenuRightTrigger);
        back = input.actions.isPressed(VrAction::MenuBack) || input.actions.isPressed(VrAction::Jump);
      }

      g_panels->update(aims, triggers, back, dt, input.actions);
    }

    // While it is open every control is its own; once it closes, what was held stays away from the game until let go
    if (wasOpen || g_panels->isOpen()) {
      g_eat = input.actions.pressed;
      input.actions = VrActionState();
    } else if (g_eat) {
      g_eat &= input.actions.pressed;
      input.actions.pressed &= ~g_eat;
    }

    g_open.store(g_panels->isOpen());
  }

}
