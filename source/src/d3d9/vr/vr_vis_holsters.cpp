// 07/12 (user: "Visible Holsters v1.0.3", a MODWVR add-on, written again inside FNVVR; GPL-3 like the rest of FNVVR): the weapons kept
// on the body are seen where they are kept. Only its behaviour was taken (its INI, its MCM pages and the texts its log writes); none of
// its code, bytes or files. See vr_vis_holsters.h.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_hotkeys.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_holsters8.h"
#include "vr_math.h"
#include "vr_module_path.h"
#include "vr_nvse.h"
#include "vr_offhand.h"
#include "vr_vis_holsters.h"
#include "vr_weapon_drawn.h"

namespace dxvk {

  bool vrFirstPersonDrawShift(VrVector3& shift);            // vr_weapon_hand.cpp
  bool vrWeaponIsTitanMarkerOrFlare(const uint8_t* form);   // vr_weapon_hand.cpp
  bool vrClimbEnsureLoop();                                 // vr_climb.cpp

  namespace {

    // ---- the settings ---------------------------------------------------------------------------------------------------------

    struct Entry {
      const char* name;
      float       def;
      float       lo;
      float       hi;
      bool        isBool;
    };

    // The add-on's INI defaults (neutral names; d3d9.vrVisHolster + the name)
    const Entry g_table[VisSettingCount] = {
      { "Enabled",            1.0f,    0.0f,   1.0f, true  },
      { "ShowNumbered",       1.0f,    0.0f,   1.0f, true  },
      { "PutAwayAt",          1.0f,    0.0f,   2.0f, false },   // 0 nowhere, 1 the back, 2 the old hip spot
      { "Side",               0.0f,    0.0f,   2.0f, false },   // 0 the hand that held it, 1 left, 2 right
      { "ReplaceBalls",       1.0f,    0.0f,   1.0f, true  },
      { "SetAngle",           1.0f,    0.0f,   1.0f, true  },
      { "SwapPause",          0.3f,    0.0f,   3.0f, false },
      { "NewPause",           1.0f,    0.0f,   5.0f, false },
      { "HideInMenus",        1.0f,    0.0f,   1.0f, true  },
      { "Scale",              1.0f,    0.5f,   2.0f, false },
      { "BarrelAxis",         0.0f,   -3.0f,   3.0f, false },
      { "TopAxis",            0.0f,   -3.0f,   3.0f, false },
      { "Trace",              1.0f,    0.0f,   1.0f, true  },
      { "PowerArmorOutward",  0.02f,  -0.2f,   0.3f, false },
      { "PowerArmorBehind",   0.0f,   -0.2f,   0.3f, false },
      { "GripToDraw",         1.0f,    0.0f,   1.0f, true  },
      { "GripRadius",        10.0f,    2.0f,  60.0f, false },
      { "Shoulders",          1.0f,    0.0f,   1.0f, true  },
      { "GrabRadius",        16.0f,    4.0f,  60.0f, false },
      { "TwoWeapons",         1.0f,    0.0f,   1.0f, true  },
      { "BothLean",           0.0f,  -45.0f,  45.0f, false },
      { "BothApart",          0.10f,  -0.3f,   0.3f, false },
      // 07/12 (user asked for the selfie view): on by default (the add-on's INI has 1, its MCM 0)
      { "Selfie",             1.0f,    0.0f,   1.0f, true  },
      { "SelfieDistance",   110.0f,   30.0f, 1000.0f, false },   // units in front of you (70 = 1 m)
      { "SelfieRaise",        5.0f,  -50.0f,  100.0f, false },   // units the hand is over the head's top (below 0: under it)
      { "SelfieHold",         0.6f,    0.0f,   5.0f, false },    // seconds the hand stays up
      // Pistols
      { "PistolsTipForward",  10.0f, -180.0f, 180.0f, false }, { "PistolsTurnOutward", -0.08f, -180.0f, 180.0f, false },
      { "PistolsTwist",        0.0f, -180.0f, 180.0f, false }, { "PistolsForward",      0.0f,   -1.0f,   1.0f, false },
      { "PistolsOutward",      0.03f,  -1.0f,   1.0f, false }, { "PistolsUp",           0.0f,   -1.0f,   1.0f, false },
      // Rifles and big guns
      { "RiflesTipForward",   15.0f, -180.0f, 180.0f, false }, { "RiflesTurnOutward",  -0.08f, -180.0f, 180.0f, false },
      { "RiflesTwist",         0.0f, -180.0f, 180.0f, false }, { "RiflesForward",       0.0f,   -1.0f,   1.0f, false },
      { "RiflesOutward",       0.04f,  -1.0f,   1.0f, false }, { "RiflesUp",            0.0f,   -1.0f,   1.0f, false },
      // Melee
      { "MeleeTipForward",    10.0f, -180.0f, 180.0f, false }, { "MeleeTurnOutward",   -0.08f, -180.0f, 180.0f, false },
      { "MeleeTwist",          0.0f, -180.0f, 180.0f, false }, { "MeleeForward",        0.0f,   -1.0f,   1.0f, false },
      { "MeleeOutward",        0.03f,  -1.0f,   1.0f, false }, { "MeleeUp",             0.0f,   -1.0f,   1.0f, false },
      // Thrown and mines
      { "ThrownTipForward",  180.0f, -180.0f, 180.0f, false }, { "ThrownTurnOutward",  -0.08f, -180.0f, 180.0f, false },
      { "ThrownTwist",         0.0f, -180.0f, 180.0f, false }, { "ThrownForward",       0.0f,   -1.0f,   1.0f, false },
      { "ThrownOutward",       0.03f,  -1.0f,   1.0f, false }, { "ThrownUp",            0.0f,   -1.0f,   1.0f, false },
      // On the back (TipForward = lean sideways, TurnOutward = about its own length)
      { "BackTipForward",      0.0f, -180.0f, 180.0f, false }, { "BackTurnOutward",   180.0f, -180.0f, 180.0f, false },
      { "BackTwist",           0.0f, -180.0f, 180.0f, false }, { "BackForward",        -0.17f,  -1.0f,   1.0f, false },
      { "BackOutward",        -0.08f,  -1.0f,   1.0f, false }, { "BackUp",             -0.15f,  -1.0f,   1.0f, false },
    };

    constexpr uint32_t KindPistols = 0, KindRifles = 1, KindMelee = 2, KindThrown = 3, KindBack = 4;
    constexpr uint32_t HangTip = 0, HangTurn = 1, HangTwist = 2, HangForward = 3, HangOutward = 4, HangUp = 5;

    constexpr float UnitsPerMetre = 70.0f;   // the add-on's "game units, about 70 = 1 metre"
    constexpr float Deg = 0.017453293f;
    constexpr float BackZoneRadius = 0.22f;  // the shoulder draw's zone round its reach spot (vr_holster_modwvr.cpp BackRadius)
    constexpr uint32_t MaxModels = 16;

    std::mutex g_mutex;
    uint32_t   g_vhClones = 0;   // 07/12 (perf0712b): ObjectClone calls of ours that gave a copy (holster models, the selfie, its guns), the session's
    float g_value[VisSettingCount] = { };
    bool  g_valueInit = false;
    bool  g_configured = false;

    float value(uint32_t id) {
      return id < VisSettingCount ? g_value[id] : 0.0f;
    }

    bool on(uint32_t id) {
      return value(id) >= 0.5f;
    }

    void initValues() {
      if (g_valueInit)
        return;

      g_valueInit = true;

      for (uint32_t i = 0; i < VisSettingCount; i++)
        g_value[i] = g_table[i].def;
    }

    std::wstring savedPath() {
      std::wstring directory = vrModuleDirectory();
      return directory.empty() ? directory : directory + L"fnvvr\\vr_visholsters_saved.ini";
    }

    std::wstring wide(const std::string& text) {
      if (text.empty())
        return std::wstring();

      int n = MultiByteToWideChar(CP_ACP, 0, text.c_str(), int(text.size()), nullptr, 0);
      std::wstring out(size_t(std::max(n, 0)), L'\0');

      if (n > 0)
        MultiByteToWideChar(CP_ACP, 0, text.c_str(), int(text.size()), out.data(), n);

      return out;
    }

    std::string readString(const wchar_t* section, const std::wstring& key) {
      std::wstring path = savedPath();
      wchar_t buffer[512] = { };

      if (path.empty())
        return std::string();

      GetPrivateProfileStringW(section, key.c_str(), L"", buffer, 512, path.c_str());
      char narrow[1024] = { };
      WideCharToMultiByte(CP_ACP, 0, buffer, -1, narrow, sizeof(narrow) - 1, nullptr, nullptr);
      return narrow;
    }

    bool writeString(const wchar_t* section, const std::wstring& key, const std::string& text) {
      std::wstring path = savedPath();
      return !path.empty() && WritePrivateProfileStringW(section, key.c_str(), wide(text).c_str(), path.c_str()) != 0;
    }

    std::string number(float v) {
      char text[32];
      std::snprintf(text, sizeof(text), "%.4g", v);
      return text;
    }

    bool trace() {
      return on(VisTrace);
    }

    uint32_t g_logs = 0;

    void say(const std::string& line) {
      if (g_logs++ < 2000 || g_logs % 200 == 0)
        Logger::info("VR: VisHolster: " + line);
    }

    std::string hex8(uint32_t v) {
      char text[16];
      std::snprintf(text, sizeof(text), "%08X", v);
      return text;
    }

    std::string units(float metres) {
      char text[32];
      std::snprintf(text, sizeof(text), "%.1f", metres * UnitsPerMetre);
      return text;
    }

    // ---- vectors ---------------------------------------------------------------------------------------------------------------

    VrVector3 cross(const VrVector3& a, const VrVector3& b) {
      return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    VrVector3 unit(const VrVector3& v, const VrVector3& fallback) {
      float l = vrLength(v);
      return l > 1e-6f && std::isfinite(l) ? v * (1.0f / l) : fallback;
    }

    // Turns \p v about the unit axis \p k by \p degrees (right hand)
    VrVector3 turn(const VrVector3& v, const VrVector3& k, float degrees) {
      if (degrees == 0.0f)
        return v;

      float c = std::cos(degrees * Deg), s = std::sin(degrees * Deg);
      return v * c + cross(k, v) * s + k * (vrDot(k, v) * (1.0f - c));
    }

    // ---- the forms -------------------------------------------------------------------------------------------------------------

    template<class T> T& field(void* p, size_t offset) { return *reinterpret_cast<T*>(static_cast<char*>(p) + offset); }
    bool readable(const void* p, size_t n) { return p && VrGameMemory::readable(reinterpret_cast<uintptr_t>(p), n); }

    struct FormInfo {
      bool        valid  = false;
      uint32_t    formId = 0;
      int32_t     type   = -1;
      std::string name;
      std::string path;
    };

    std::map<const uint8_t*, FormInfo> g_forms;

    const FormInfo& formInfo(const uint8_t* form) {
      auto it = g_forms.find(form);

      if (it != g_forms.end())
        return it->second;

      FormInfo info;

      if (form && readable(form, VrGame::WeaponAnimationType + 1) && field<uint8_t>(const_cast<uint8_t*>(form), VrGame::FormType) == VrGame::FormTypeWeapon) {
        info.valid  = true;
        info.formId = field<uint32_t>(const_cast<uint8_t*>(form), VrGame::FormId);
        info.type   = field<int8_t>(const_cast<uint8_t*>(form), VrGame::WeaponAnimationType);
        const char* name = field<const char*>(const_cast<uint8_t*>(form), VrGame::WeaponFullName);
        info.name = name && readable(name, 1) ? std::string(name, strnlen(name, 128)) : std::string("?");
        const char* path = field<const char*>(const_cast<uint8_t*>(form), VrGame::WeaponModelPath);
        info.path = path && readable(path, 1) ? std::string(path, strnlen(path, 260)) : std::string();

        if (vrWeaponIsTitanMarkerOrFlare(form))
          info.valid = false;
      }

      return g_forms.emplace(form, info).first->second;
    }

    const uint8_t* formById(uint32_t id) {
      static const bool lookup = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      return lookup && id ? static_cast<const uint8_t*>(reinterpret_cast<void* (__cdecl*)(uint32_t)>(VrGame::FormById)(id)) : nullptr;
    }

    // The kind of hang by the animation type: 0 pistols (3, 4), 1 rifles and big guns (5-9), 2 melee (1, 2), 3 thrown and mines (10-13); -1 not shown (fists)
    int32_t kindOf(int32_t type) {
      if (type == 3 || type == 4)
        return int32_t(KindPistols);
      if (type >= 5 && type <= 9)
        return int32_t(KindRifles);
      if (type == 1 || type == 2)
        return int32_t(KindMelee);
      if (type >= 10 && type <= 13)
        return int32_t(KindThrown);
      return -1;
    }

    const char* kindName(int32_t kind) {
      static const char* const Names[] = { "pistol", "rifle", "melee", "thrown", "back" };
      return kind >= 0 && kind < 5 ? Names[kind] : "?";
    }

    // ---- what the update shows, for the hook ---------------------------------------------------------------------------------

    struct Shown {
      uint32_t       formId = 0;
      const uint8_t* form   = nullptr;
      // Its form's facts (g_forms' node: never erased, read by the hook)
      const FormInfo* info  = nullptr;
      int32_t        kind   = 0;
      int32_t        spot   = -1;
      // The game world: where its grip is, and its barrel / top / side directions
      VrVector3      grip   = { };
      VrVector3      b      = { };
      VrVector3      t      = { };
      VrVector3      s      = { };
      float          scale  = 1.0f;
    };

    std::vector<Shown> g_shown;

    // The numbered holsters' weapons as the last update placed them (tracking space), for the grip rule
    bool      g_slotShown[8]      = { };
    VrVector3 g_slotGrip[8]       = { };
    bool      g_slotOnShoulder[8] = { };
    bool      g_slotReplaced[8]   = { };

    // The angle each holster's weapon was given by hand: its barrel and top in the body frame (forward, right, up)
    struct Angle {
      bool      known = false;
      VrVector3 b     = { };
      VrVector3 t     = { };
    };

    Angle g_angle[8];

    // The carry of a numbered holster by a hand (vr_holsters8's 3 s hold): its weapon's barrel / top in the hand's frame
    struct Carry {
      int32_t   slot   = -1;
      bool      weapon = false;
      VrVector3 b      = { };
      VrVector3 t      = { };
    };

    Carry g_carry[2];
    VrVector3 g_lastB[8], g_lastT[8];
    bool      g_lastKnown[8] = { };

    // The shoulders (0 left, 1 right): the weapon kept on each
    uint32_t g_shoulder[2] = { };
    bool     g_shoulderShown[2] = { };
    VrVector3 g_shoulderGrip[2] = { };

    // Where each weapon was shown last (spot: 0-7 holsters, 8-9 back, 10-11 hip; -2 in the hand; -1 nowhere), its pause
    struct Track {
      int32_t  spot   = -1;
      uint64_t hidden = 0;
      bool     byHand = false;
    };

    std::map<uint32_t, Track> g_track;
    const uint8_t* g_lastEquipped = nullptr;

    // The weapon out: its hand and where that hand was (tracking), to know where it was put away
    bool           g_wasOut      = false;
    const uint8_t* g_outForm     = nullptr;
    int32_t        g_outHand     = -1;
    VrVector3      g_outAt       = { };
    bool           g_outAtKnown  = false;
    int32_t        g_lastHand    = 1;

    // A shoulder weapon being equipped to be drawn into a hand
    struct EquipDraw {
      int32_t  hand    = -1;
      uint32_t formId  = 0;
      uint64_t since   = 0;
      int32_t  shoulder = -1;
    };

    EquipDraw g_equipDraw;
    std::atomic<int32_t> g_equipResult { -1 };   // -1 waiting / none, 0 not in the inventory, 1 equipped
    std::atomic<uint32_t> g_equipResultForm { 0 };

    // The swap of roles (a shoulder weapon with no numbered holster taken by the other hand)
    struct Swap {
      int32_t  stage      = -1;
      int32_t  mainHand   = -1;
      uint32_t mainForm   = 0;
      int32_t  secondHand = -1;
      uint32_t secondForm = 0;
      int32_t  secondSlot = -1;
      uint64_t since      = 0;
      uint64_t lastTry    = 0;
      bool     refusedSaid = false;
    };

    Swap g_swap;

    // The grips: last frame's, and a grip ours until it opens
    bool g_gripWas[2] = { };
    bool g_claim[2]   = { };

    // The inventory check of the shoulder weapons (the main loop answers)
    std::atomic<uint32_t> g_countForm[2];
    std::atomic<int32_t>  g_countValue[2];
    std::atomic<bool>     g_countReady[2];
    uint64_t g_countAt = 0;

    // The save the shoulders belong to
    std::string g_saveName;
    bool        g_loadSeen  = true;
    uint64_t    g_saveAt    = 0;
    bool        g_wasLoading = false;

    // Power armour (for the log)
    int32_t g_paWas = -1;

    // 07/12: the selfie view (its own part, at the end of this file)
    void selfieUpdate(const VrVisHolsterInput& in);
    void selfieLoading(const char* why);

    // The cost
    double   g_updateMs = 0.0, g_updateMost = 0.0, g_placeMs = 0.0, g_placeMost = 0.0;
    uint32_t g_updates = 0, g_places = 0;
    uint64_t g_costAt  = 0;
    uint32_t g_modelsKept = 0;

    // ---- the saved file ------------------------------------------------------------------------------------------------------

    void saveAngle(uint32_t slot) {
      const Angle& a = g_angle[slot];
      std::wstring key = std::to_wstring(slot + 1);

      if (!a.known) {
        writeString(L"HolsterAngles", key, std::string());
        return;
      }

      VrVector3 s = cross(a.b, a.t);
      char text[256];
      std::snprintf(text, sizeof(text), "%.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f", a.b.x, a.b.y, a.b.z, a.t.x, a.t.y, a.t.z, s.x, s.y, s.z);
      writeString(L"HolsterAngles", key, text);
    }

    void loadAngles() {
      for (uint32_t i = 0; i < 8; i++) {
        std::string text = readString(L"HolsterAngles", std::to_wstring(i + 1));
        float v[9] = { };
        g_angle[i] = Angle();

        if (!text.empty() && std::sscanf(text.c_str(), "%f %f %f %f %f %f %f %f %f", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8]) >= 6) {
          VrVector3 b = unit({ v[0], v[1], v[2] }, { 0.0f, 0.0f, -1.0f });
          VrVector3 t = { v[3], v[4], v[5] };
          t = unit(t - b * vrDot(t, b), { 1.0f, 0.0f, 0.0f });
          g_angle[i] = { true, b, t };
        }
      }
    }

    void loadSettings() {
      for (uint32_t i = 0; i < VisSettingCount; i++) {
        std::string text = readString(L"Settings", wide(g_table[i].name));

        if (text.empty())
          continue;

        char* end = nullptr;
        float v = std::strtof(text.c_str(), &end);

        if (end != text.c_str() && std::isfinite(v))
          g_value[i] = std::clamp(v, g_table[i].lo, g_table[i].hi);
      }
    }

    // The shoulders under the save's name
    void saveShoulders(const char* why) {
      if (g_saveName.empty())
        return;

      writeString(L"ShoulderSaves", wide(g_saveName), hex8(g_shoulder[0]) + " " + hex8(g_shoulder[1]));

      if (trace())
        say(str::format("saved with the game '", g_saveName, "': left shoulder ", hex8(g_shoulder[0]), ", right shoulder ", hex8(g_shoulder[1]), " (", why, ")"));
    }

    void readShoulders() {
      std::string text = g_saveName.empty() ? std::string() : readString(L"ShoulderSaves", wide(g_saveName));
      unsigned l = 0, r = 0;
      bool found = !text.empty() && std::sscanf(text.c_str(), "%x %x", &l, &r) == 2;
      g_shoulder[0] = found ? l : 0;
      g_shoulder[1] = found ? r : 0;
      say(str::format("read for the save '", g_saveName, "': left shoulder ", hex8(g_shoulder[0]), ", right shoulder ", hex8(g_shoulder[1]),
        found ? "" : " (nothing kept for this save)"));
    }

    // BGSSaveLoadManager (the pointer at 0x011DE134, fnv-decomp extern DAT_011de134), its most recent save's file name at +0x14 (pMostRecentSaveGame,
    // set by LoadGame 0x00850760 and SaveGame 0x008503B0 through SetMostRecentSaveGame 0x00851250; LoadMostRecentSaveGame 0x008512F0 reads "_f14")
    std::string currentSaveName() {
      constexpr uintptr_t SaveLoadManager = 0x011DE134;
      constexpr uintptr_t MostRecentSave  = 0x14;

      if (!VrGameMemory::readable(SaveLoadManager, 4))
        return std::string();

      uintptr_t manager = *reinterpret_cast<const uintptr_t*>(SaveLoadManager);

      if (!manager || !VrGameMemory::readable(manager + MostRecentSave, 4))
        return std::string();

      const char* name = *reinterpret_cast<const char* const*>(manager + MostRecentSave);
      return name && readable(name, 1) ? std::string(name, strnlen(name, 260)) : std::string();
    }

    // ---- the scripts ---------------------------------------------------------------------------------------------------------

    void* g_equipScript = nullptr;
    void* g_countScript = nullptr;
    bool  g_scriptsTried = false;

    void compileScripts() {
      if (g_scriptsTried || !vrNvseAvailable())
        return;

      g_scriptsTried = true;
      g_equipScript = vrNvseCompile("ref rItem\nshort iHave\nBegin Function { rItem }\nset iHave to player.GetItemCount rItem\nif iHave < 1\nSetFunctionValue 0\nreturn\nendif\n"
        "player.EquipItem rItem 0 1\nSetFunctionValue 1\nEnd\n");
      g_countScript = vrNvseCompile("ref rItem\nBegin Function { rItem }\nSetFunctionValue (player.GetItemCount rItem)\nEnd\n");
      say(str::format("scripts: equip ", g_equipScript ? "ready" : "NOT compiled", ", count ", g_countScript ? "ready" : "NOT compiled"));
    }

    bool askEquip(uint32_t formId) {
      compileScripts();

      if (!g_equipScript || !vrClimbEnsureLoop())
        return false;

      g_equipResult = -1;
      g_equipResultForm = formId;
      void* script = g_equipScript;

      vrNvseRunOnMainLoop([script, formId] {
        void* form = const_cast<uint8_t*>(formById(formId));
        double result = 0.0;
        bool ran = form && vrNvseNumber(script, form, result);
        g_equipResult = ran && result >= 0.5 ? 1 : 0;
      }, "VisHolster: shoulder weapon equip");

      return true;
    }

    void askCounts() {
      compileScripts();

      if (!g_countScript || !vrClimbEnsureLoop())
        return;

      void* script = g_countScript;
      uint32_t forms[2] = { g_shoulder[0], g_shoulder[1] };

      vrNvseRunOnMainLoop([script, forms] {
        for (uint32_t s = 0; s < 2; s++) {
          if (!forms[s])
            continue;

          void* form = const_cast<uint8_t*>(formById(forms[s]));
          double count = 0.0;

          if (form && vrNvseNumber(script, form, count)) {
            g_countForm[s] = forms[s];
            g_countValue[s] = int32_t(count);
            g_countReady[s] = true;
          }
        }
      }, "VisHolster: shoulder weapons counted");
    }

    // ---- helpers of the update -----------------------------------------------------------------------------------------------

    const char* sideName(int32_t s) {
      return s == 0 ? "left" : "right";
    }

    std::string spotName(int32_t spot) {
      if (spot >= 0 && spot < 8)
        return str::format("holster ", spot + 1);
      if (spot == 8 || spot == 9)
        return str::format("your back (", sideName(spot - 8), " shoulder)");
      if (spot == 10 || spot == 11)
        return str::format("the old ", sideName(spot - 10), " hip spot");
      if (spot == -2)
        return "the hand (hidden)";
      return "nowhere (hidden)";
    }

    int32_t onShoulder(uint32_t formId) {
      if (!formId || !on(VisShoulders))
        return -1;

      for (int32_t s = 0; s < 2; s++) {
        if (g_shoulder[s] == formId)
          return s;
      }

      return -1;
    }

    // The default hang at a holster: barrel down, top to the front; twisted about the barrel, tipped toward the front, turned away from the body
    void holsterHang(uint32_t kind, float sg, const VrVector3& F, const VrVector3& R, const VrVector3& U, VrVector3& b, VrVector3& t) {
      b = U * -1.0f;
      t = F;
      float twist = value(vrVisHang(kind, HangTwist)), tip = value(vrVisHang(kind, HangTip)), out = value(vrVisHang(kind, HangTurn));
      t = turn(t, b, twist);
      b = turn(b, R, tip);
      t = turn(t, R, tip);
      b = turn(b, U, -sg * out);
      t = turn(t, U, -sg * out);
    }

    // On the back: barrel down, flat against the back (its side facing out behind you, its top across the back); TurnOutward and Twist
    // about its own length, TipForward leans it sideways along the back, BothLean puts the two tops apart like a V
    void backHang(float sg, bool both, const VrVector3& F, const VrVector3& R, const VrVector3& U, VrVector3& b, VrVector3& t) {
      b = U * -1.0f;
      t = R;
      float about = value(vrVisHang(KindBack, HangTurn)) + value(vrVisHang(KindBack, HangTwist));
      float lean = -sg * value(vrVisHang(KindBack, HangTip)) + (both ? sg * value(VisBothLean) : 0.0f);
      t = turn(t, b, about);
      b = turn(b, F, lean);
      t = turn(t, F, lean);
    }

    struct Want {
      const uint8_t* form   = nullptr;
      uint32_t       formId = 0;
      int32_t        kind   = 0;
      int32_t        spot   = -1;
      VrVector3      at     = { };
      VrVector3      b      = { };
      VrVector3      t      = { };
    };

    bool pausedNow(uint32_t formId, int32_t spot, uint64_t now, const std::string& name) {
      Track& tr = g_track[formId];

      if (tr.spot != spot) {
        bool fromHand = tr.spot == -2;

        if (tr.spot >= 0 && !tr.byHand && !fromHand && value(VisSwapPause) > 0.0f)
          tr.hidden = std::max(tr.hidden, now + uint64_t(value(VisSwapPause) * 1000.0f));

        if (trace())
          say(str::format("'", name, "' (", hex8(formId), ") now at ", spotName(spot), tr.spot >= 0 && !tr.byHand && !fromHand && value(VisSwapPause) > 0.0f
            ? str::format(" (hidden ", value(VisSwapPause), " s first: it changed holster)") : std::string(), tr.byHand ? " (put back by hand: shown at once)" : ""));

        tr.spot = spot;
        tr.byHand = false;
      }

      return now < tr.hidden;
    }

    void markGone(uint32_t formId, int32_t spot, const std::string& name) {
      Track& tr = g_track[formId];

      if (tr.spot != spot) {
        if (trace() && tr.spot >= 0)
          say(str::format("'", name, "' (", hex8(formId), ") no longer shown: ", spotName(spot)));

        tr.spot = spot;
      }
    }

    // The reach spot's hang for a shoulder (tracking)
    VrVector3 backGrip(const VrVisHolsterInput& in, int32_t s, bool both) {
      float sg = s ? 1.0f : -1.0f;
      const VrVector3& F = in.backForward;
      const VrVector3 O = in.backRight * sg;
      VrVector3 at = in.backSpot[s] + F * value(vrVisHang(KindBack, HangForward)) + O * value(vrVisHang(KindBack, HangOutward))
        + VrVector3 { 0.0f, value(vrVisHang(KindBack, HangUp)), 0.0f };

      if (both)
        at = at + O * value(VisBothApart);

      if (in.powerArmor)
        at = at - F * value(VisPaBehind);

      return at;
    }

    // The eight hotkeys as vr_holsters8 last read them, copied once a frame (into the same strings: no allocation once they are long enough)
    VrHotKeyItem g_keysNow[8];
    bool         g_keysOk[8] = { };

    void readKeys() {
      for (int32_t k = 0; k < 8; k++)
        g_keysOk[k] = vrHolsters8Key(k, g_keysNow[k]);
    }

    int32_t hotkeyOf(uint32_t formId, VrHotKeyItem* item = nullptr) {
      if (!formId)
        return -1;

      for (int32_t k = 0; k < 8; k++) {
        const VrHotKeyItem& it = g_keysNow[k];

        if (g_keysOk[k] && it.form && formInfo(it.form).valid && formInfo(it.form).formId == formId) {
          if (item)
            *item = it;

          return k;
        }
      }

      return -1;
    }

    void clearShown() {
      std::lock_guard<std::mutex> lock(g_mutex);
      g_shown.clear();
    }

    void putAwayDone(const VrVisHolsterInput& in, const uint8_t* form, int32_t hand, const VrVector3& at) {
      const FormInfo& fi = formInfo(form);

      if (!fi.valid || !on(VisShoulders))
        return;

      // Over a shoulder: the nearest reach spot (or where it hangs there) within the zone
      int32_t best = -1;
      float nearest = 1e9f;

      if (in.backKnown) {
        for (int32_t s = 0; s < 2; s++) {
          float d = std::min(vrLength(at - in.backSpot[s]), vrLength(at - backGrip(in, s, false)));

          if (d < nearest) {
            nearest = d;
            best = s;
          }
        }
      }

      float limit = std::max(value(VisGrabRadius) / UnitsPerMetre, BackZoneRadius);
      int32_t k = hotkeyOf(fi.formId);

      if (best >= 0 && nearest <= limit) {
        int32_t s = best;
        uint32_t was = g_shoulder[s];

        if (g_shoulder[1 - s] == fi.formId)
          g_shoulder[1 - s] = 0;

        g_shoulder[s] = fi.formId;
        g_track[fi.formId].byHand = true;
        std::string instead;

        if (was && was != fi.formId) {
          const uint8_t* old = formById(was);
          instead = str::format(", in place of '", old ? formInfo(old).name : hex8(was), "'");
        }

        say(str::format("put away over your ", sideName(s), " shoulder (hand ", units(nearest), " units from the spot): '", fi.name, "' stays there",
          k >= 0 ? str::format(" (its holster ", k + 1, " shows empty meanwhile)") : std::string(), instead));
        saveShoulders("a weapon put over a shoulder");
        return;
      }

      int32_t s = onShoulder(fi.formId);

      if (k >= 0 && in.slotKnown[k]) {
        float d = vrLength(at - in.slotAt[k]);
        float lim = in.slotRadius[k] + 0.06f;

        if (d <= lim) {
          g_track[fi.formId].byHand = true;

          if (s >= 0) {
            g_shoulder[s] = 0;
            say(str::format(sideName(s), " shoulder: '", fi.name, "' was put back in its holster ", k + 1, " by hand (", units(d), " units): the spot is free"));
            saveShoulders("a weapon put back in its holster");
          } else if (trace()) {
            say(str::format("'", fi.name, "' put back in its holster ", k + 1, " by hand (", units(d), " units): shown there at once"));
          }

          return;
        }

        if (s >= 0)
          say(str::format("let go ", units(d), " units from its holster ", k + 1, " (limit ", units(lim), "): it stays on the shoulder"));
      } else if (s >= 0 && trace()) {
        say(str::format("'", fi.name, "' let go away from the shoulders (", units(nearest), " units): it stays on the ", sideName(s), " shoulder"));
      } else if (trace()) {
        say(str::format("'", fi.name, "' put away by the ", sideName(hand), " hand ", units(nearest), " units from the nearest shoulder (limit ", units(limit), ")"));
      }
    }

  }


  // ---- the settings' access ---------------------------------------------------------------------------------------------------

  uint32_t vrVisHolsterSettingCount() {
    return VisSettingCount;
  }

  const char* vrVisHolsterSettingName(uint32_t id) {
    return id < VisSettingCount ? g_table[id].name : "";
  }

  bool vrVisHolsterSettingIsBool(uint32_t id) {
    return id < VisSettingCount && g_table[id].isBool;
  }

  float vrVisHolsterSettingDefault(uint32_t id) {
    return id < VisSettingCount ? g_table[id].def : 0.0f;
  }

  void vrVisHolstersConfigureValue(uint32_t id, float v) {
    initValues();

    if (id < VisSettingCount && std::isfinite(v))
      g_value[id] = std::clamp(v, g_table[id].lo, g_table[id].hi);
  }

  void vrVisHolstersConfigured() {
    initValues();
    loadSettings();
    loadAngles();
    g_configured = true;

    uint32_t angles = 0;

    for (const Angle& a : g_angle)
      angles += a.known ? 1 : 0;

    static const char* const PutAway[] = { "nowhere", "on the back", "at the old hip spot" };
    static const char* const Sides[] = { "the hand that held it", "always left", "always right" };
    say(str::format(on(VisEnabled) ? "on" : "OFF (d3d9.vrVisHolsterEnabled)", ": numbered holsters ", on(VisShowNumbered) ? "shown" : "not shown",
      ", the put-away weapon in no holster ", PutAway[std::clamp(int32_t(value(VisPutAwayAt)), 0, 2)], " (side: ", Sides[std::clamp(int32_t(value(VisSide)), 0, 2)],
      "), draw only at the weapon's grip ", on(VisGripToDraw) ? str::format("on (", value(VisGripRadius), " units)") : std::string("off"),
      ", shoulders ", on(VisShoulders) ? str::format("keep a weapon (grab within ", value(VisGrabRadius), " units, second hand ", on(VisTwoWeapons) ? "too" : "no", ")") : std::string("off"),
      ", scale ", value(VisScale), ", pauses ", value(VisSwapPause), " / ", value(VisNewPause), " s, hidden in menus ", on(VisHideInMenus) ? "yes" : "no",
      ", ", angles, " holster angle(s) set by hand (fnvvr\\vr_visholsters_saved.ini)"));

    say(on(VisSelfie) ? str::format("selfie view: on (d3d9.vrVisHolsterSelfie): a hand ", value(VisSelfieRaise), " units over the head's top for ", value(VisSelfieHold),
                                    " s calls the copy of your body ", value(VisSelfieDistance), " units in front of you; held up again it goes")
                      : std::string("selfie view: off (d3d9.vrVisHolsterSelfie)"));

    say("lit as the first-person model (WorldLights), hung on the holsters' own places each frame (HangUnder), the game's resting spot test (EquippedWeaponAt) "
      "and the measuring tools (SelfTest / Measure) are not made: the cost is in the 'cost' lines");
  }

  float vrVisHolsterGet(uint32_t id) {
    initValues();
    return value(id);
  }

  void vrVisHolsterSet(uint32_t id, float v) {
    initValues();

    if (id >= VisSettingCount || !std::isfinite(v))
      return;

    v = std::clamp(v, g_table[id].lo, g_table[id].hi);
    g_value[id] = v;
    bool saved = writeString(L"Settings", wide(g_table[id].name), number(v));
    say(str::format("the VR menu: ", g_table[id].name, " = ", v, saved ? " (saved)" : " (NOT saved)"));

    if (id == VisEnabled && v < 0.5f)
      clearShown();
  }

  void vrVisHolstersResetAngles(const char* by) {
    for (uint32_t i = 0; i < 8; i++) {
      g_angle[i] = Angle();
      saveAngle(i);
    }

    say(str::format("holster angles: all back to the usual way each kind of weapon hangs (", by, ")"));
  }


  void vrVisHolstersLoading(const char* why) {
    if (!g_loadSeen || !g_wasLoading)
      say(str::format("a game was loaded (", why, "): the weapons hidden until in game; the shoulders read again for that save"));

    g_loadSeen = true;
    g_wasLoading = true;
    g_equipDraw = EquipDraw();
    g_swap = Swap();
    g_carry[0] = g_carry[1] = Carry();
    g_wasOut = false;
    g_claim[0] = g_claim[1] = false;
    g_track.clear();
    g_lastEquipped = nullptr;
    clearShown();
    selfieLoading(why);
  }


  // ---- the grip rule (vr_holsters8's press) ----------------------------------------------------------------------------------

  int32_t vrVisHolsterGripRule(uint32_t slot, const VrVector3& hand, float& u) {
    u = 0.0f;

    if (slot >= 8 || !on(VisEnabled))
      return 0;

    if (g_slotOnShoulder[slot]) {
      say(str::format("grip closed in holster ", slot + 1, ", but its weapon is kept on a shoulder: not drawn"));
      return 3;
    }

    if (!g_slotShown[slot] || !on(VisGripToDraw))
      return 0;

    float d = vrLength(hand - g_slotGrip[slot]);
    u = d * UnitsPerMetre;

    if (u <= value(VisGripRadius)) {
      say(str::format("grip closed on holster ", slot + 1, "'s weapon grip (", units(d), " units away)"));
      return 1;
    }

    say(str::format("grip closed in holster ", slot + 1, " but ", int32_t(u + 0.5f), " units from its weapon's grip: not drawn (GripRadius ", value(VisGripRadius),
      "; holding it there 3 s still moves the holster)"));
    return 2;
  }


  int32_t vrVisHolsterGripSlot(const VrVector3& hand) {
    if (!on(VisEnabled) || !on(VisGripToDraw))
      return -1;

    int32_t best = -1;
    float nearest = value(VisGripRadius) / UnitsPerMetre;

    for (int32_t k = 0; k < 8; k++) {
      if (!g_slotShown[k])
        continue;

      float d = vrLength(hand - g_slotGrip[k]);

      if (d <= nearest) {
        nearest = d;
        best = k;
      }
    }

    return best;
  }


  bool vrVisHolsterReplacesBall(uint32_t slot) {
    return slot < 8 && on(VisEnabled) && on(VisReplaceBalls) && g_slotReplaced[slot];
  }


  // ---- the update ----------------------------------------------------------------------------------------------------------------

  VrVisHolsterOutput vrVisHolstersUpdate(const VrVisHolsterInput& in) {
    auto t0 = std::chrono::steady_clock::now();
    VrVisHolsterOutput out;
    initValues();

    if (!g_configured)
      vrVisHolstersConfigured();

    // 07/12: the selfie view first (its own switch: it works with the weapons on the body off too)
    selfieUpdate(in);

    auto finish = [&] () {
      double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      g_updateMs += ms;
      g_updateMost = std::max(g_updateMost, ms);
      g_updates++;

      if (!g_costAt)
        g_costAt = in.now;

      if (in.now - g_costAt >= 10000) {
        size_t shown;
        double placeMs, placeMost;
        uint32_t places, kept;

        {
          std::lock_guard<std::mutex> lock(g_mutex);
          shown = g_shown.size();
          placeMs = g_placeMs;
          placeMost = g_placeMost;
          places = g_places;
          kept = g_modelsKept;
          g_placeMs = g_placeMost = 0.0;
          g_places = 0;
        }

        if (on(VisEnabled) && (shown || g_updates > 0))
          say(str::format("cost in 10 s: the update ", int(g_updateMs / std::max(g_updates, 1u) * 1000.0 + 0.5) / 1000.0, " ms a frame (most ", int(g_updateMost * 1000.0 + 0.5) / 1000.0,
            " ms), placing ", int(placeMs / std::max(g_updates, 1u) * 1000.0 + 0.5) / 1000.0, " ms a frame for both eyes (", places, " placings, most ",
            int(placeMost * 1000.0 + 0.5) / 1000.0, " ms); ", shown, " weapon(s) shown, ", kept, " model(s) kept"));

        g_costAt = in.now;
        g_updateMs = g_updateMost = 0.0;
        g_updates = 0;
      }
    };

    for (uint32_t k = 0; k < 8; k++) {
      g_slotShown[k] = false;
      g_slotOnShoulder[k] = false;
      g_slotReplaced[k] = false;
    }

    if (!on(VisEnabled)) {
      clearShown();
      g_shoulderShown[0] = g_shoulderShown[1] = false;
      finish();
      return out;
    }

    // A load: everything that was going on is dropped; the shoulders are read for the save loaded once in game again
    if (in.loading) {
      vrVisHolstersLoading("the game state");
      finish();
      return out;
    }

    g_wasLoading = false;

    // The save the shoulders belong to: its name read once a second; a new name after a load = read, else = a save under that name
    if (in.now - g_saveAt >= 1000 && !in.menu) {
      g_saveAt = in.now;
      std::string name = currentSaveName();

      if (g_loadSeen) {
        g_saveName = name;
        g_loadSeen = false;
        readShoulders();
      } else if (name != g_saveName) {
        g_saveName = name;
        saveShoulders("the game saved under a new name");
      }
    }

    // Power armour moves them out (said on a change)
    if (int32_t(in.powerArmor) != g_paWas) {
      g_paWas = int32_t(in.powerArmor);
      say(in.powerArmor ? str::format("power armor on: holstered weapons shown ", int(value(VisPaOutward) * 100.0f), " cm further out, the back ones ",
                                       int(value(VisPaBehind) * 100.0f), " cm further behind")
                        : std::string("no power armor: holstered weapons at their usual spots"));
    }

    readKeys();
    const FormInfo* eInfo = in.weapon ? &formInfo(in.weapon) : nullptr;
    uint32_t eId = eInfo && eInfo->valid ? eInfo->formId : 0;

    // A weapon just equipped stays hidden a moment (the hand takes it a moment later)
    if (in.weapon != g_lastEquipped) {
      g_lastEquipped = in.weapon;

      if (eId && value(VisNewPause) > 0.0f) {
        Track& tr = g_track[eId];
        tr.hidden = std::max(tr.hidden, in.now + uint64_t(value(VisNewPause) * 1000.0f));

        if (trace())
          say(str::format("equipped '", eInfo->name, "' (", kindName(kindOf(eInfo->type)), ", type ", eInfo->type, "): hidden ", value(VisNewPause), " s (NewWeaponPauseSeconds)"));
      }
    }

    // The shoulder weapons still carried? (asked every 3 s, answered by the main loop)
    if (on(VisShoulders)) {
      for (uint32_t s = 0; s < 2; s++) {
        if (g_countReady[s].exchange(false) && g_countForm[s] == g_shoulder[s] && g_shoulder[s] && g_countValue[s] < 1) {
          const uint8_t* f = formById(g_shoulder[s]);
          say(str::format(sideName(int32_t(s)), " shoulder: '", f ? formInfo(f).name : hex8(g_shoulder[s]), "' is no longer carried: the spot is empty"));
          g_shoulder[s] = 0;
          saveShoulders("a shoulder weapon no longer carried");
        }
      }

      if ((g_shoulder[0] || g_shoulder[1]) && in.now - g_countAt >= 3000 && in.active) {
        g_countAt = in.now;
        askCounts();
      }
    }

    // Put away: where the hand that held it was decides (over a shoulder, back in its own holster)
    if (in.out && in.weapon) {
      if (!g_wasOut || g_outForm != in.weapon)
        g_outAtKnown = false;

      g_wasOut = true;
      g_outForm = in.weapon;

      if (in.holder >= 0 && in.holder < 2 && in.tracked[in.holder]) {
        g_outHand = in.holder;
        g_outAt = in.hand[in.holder].position;
        g_outAtKnown = true;
        g_lastHand = in.holder;
      }

      if (eId)
        markGone(eId, -2, eInfo->name);
    } else if (g_wasOut) {
      g_wasOut = false;

      if (in.weapon == g_outForm && g_outAtKnown && in.active)
        putAwayDone(in, g_outForm, g_outHand, g_outAt);
    }

    // ---- the grips at the shoulders ----
    for (uint32_t h = 0; h < 2; h++) {
      bool held = in.grip[h] && in.tracked[h];
      bool rise = held && !g_gripWas[h];
      g_gripWas[h] = held;

      if (g_claim[h]) {
        if (!held)
          g_claim[h] = false;
        else
          out.claim[h] = true;
      }

      if (!rise || !in.grips || !in.active || in.menu || in.busy[h] || !on(VisShoulders) || !in.backKnown || g_equipDraw.hand >= 0 || g_swap.stage >= 0)
        continue;

      if (in.out && in.holder == int32_t(h))
        continue;

      int32_t best = -1;
      float nearest = value(VisGrabRadius) / UnitsPerMetre;

      for (int32_t s = 0; s < 2; s++) {
        if (!g_shoulder[s] || !g_shoulderShown[s])
          continue;

        float d = vrLength(in.hand[h].position - g_shoulderGrip[s]);

        if (d <= nearest) {
          nearest = d;
          best = s;
        }
      }

      if (best < 0)
        continue;

      uint32_t wId = g_shoulder[best];
      const uint8_t* wForm = formById(wId);
      const FormInfo* wi = wForm ? &formInfo(wForm) : nullptr;

      if (!wi || !wi->valid) {
        say(str::format("shoulder: '", hex8(wId), "' is not a weapon here: the spot is empty"));
        g_shoulder[best] = 0;
        saveShoulders("not a weapon");
        continue;
      }

      g_claim[h] = true;
      out.claim[h] = true;
      VrHotKeyItem wKey;
      int32_t kW = hotkeyOf(wId, &wKey);

      if (!in.out) {
        if (wId == eId) {
          out.drawHand = int32_t(h);
          say(str::format("grip closed at your ", sideName(best), " shoulder (", units(nearest), " units from the spot): '", wi->name, "' is equipped: drawn into the ",
            sideName(int32_t(h)), " hand"));
        } else if (askEquip(wId)) {
          g_equipDraw = { int32_t(h), wId, in.now, best };
          say(str::format("grip closed at your ", sideName(best), " shoulder (", units(nearest), " units from the spot): '", wi->name, "' ",
            kW >= 0 ? str::format("drawn as from its holster ", kW + 1) : std::string("drawn as from behind the back"), " (equipped first)"));
        } else {
          say(str::format("grip closed at your ", sideName(best), " shoulder: '", wi->name, "' could not be equipped (no script bridge): not drawn"));
          g_claim[h] = false;
        }

        out.pulseHand = int32_t(h);
        out.pulseAmp = 0.35f;
        out.pulseSec = 0.04f;
        continue;
      }

      // A weapon in the other hand: the shoulder weapon as the second one
      if (!on(VisTwoWeapons) || !vrDualWieldEnabled() || in.holder != int32_t(1 - h)) {
        say(str::format("grip closed at your ", sideName(best), " shoulder with a weapon out: not taken (", !on(VisTwoWeapons) ? "TwoWeapons off" :
          !vrDualWieldEnabled() ? "the second gun is off" : "the weapon is not in the other hand", ")"));
        continue;
      }

      VrHotKeyItem eKey;
      int32_t kE = hotkeyOf(eId, &eKey);
      std::string eName = eInfo ? eInfo->name : std::string("?");

      if (kW >= 0) {
        std::string why;
        bool ok = vrOffhandBegin(h, kW, wKey.form, wKey.count, wi->name, true, in.holder, in.weapon, why);
        say(str::format("grip closed at your ", sideName(best), " shoulder with '", eName, "' in the other hand: '", wi->name, "' ",
          ok ? str::format("drawn as the second weapon in the ", sideName(int32_t(h)), " hand (from holster ", kW + 1, ")") : str::format("NOT drawn as the second weapon (", why, ")")));
      } else if (kE >= 0) {
        g_swap = Swap();
        g_swap.stage      = 0;
        g_swap.mainHand   = int32_t(h);
        g_swap.mainForm   = wId;
        g_swap.secondHand = int32_t(1 - h);
        g_swap.secondForm = eId;
        g_swap.secondSlot = kE;
        g_swap.since      = in.now;
        out.putAway = true;
        say(str::format("grip closed at your ", sideName(best), " shoulder with '", eName, "' in the other hand: '", wi->name, "' becomes the main weapon in the ",
          sideName(int32_t(h)), " hand, '", eName, "' the second weapon (holster ", kE + 1, ") in the ", sideName(int32_t(1 - h)), " hand"));
      } else {
        say(str::format("grip closed at your ", sideName(best), " shoulder: '", wi->name, "' has no numbered holster and neither has '", eName,
          "' in your other hand: the second gun cannot hold both, nothing drawn"));
        out.pulseHand = int32_t(h);
        out.pulseAmp = 0.15f;
        out.pulseSec = 0.02f;
      }
    }

    // A shoulder weapon being equipped: drawn into its hand once the game has it equipped and settled
    if (g_equipDraw.hand >= 0) {
      int32_t h = g_equipDraw.hand;
      const uint8_t* f = formById(g_equipDraw.formId);
      std::string name = f ? formInfo(f).name : hex8(g_equipDraw.formId);

      if (g_equipResultForm == g_equipDraw.formId && g_equipResult == 0) {
        say(str::format("shoulder: '", name, "' is not in your inventory: not equipped (the spot is empty)"));

        if (g_equipDraw.shoulder >= 0 && g_shoulder[g_equipDraw.shoulder] == g_equipDraw.formId) {
          g_shoulder[g_equipDraw.shoulder] = 0;
          saveShoulders("not in the inventory");
        }

        g_equipDraw = EquipDraw();
      } else if (!in.grip[h]) {
        say(str::format("'", name, "': the grip opened before it was equipped: not drawn"));
        g_equipDraw = EquipDraw();
      } else if (eId == g_equipDraw.formId && !in.out && in.action == -1 && !in.drawing) {
        out.drawHand = h;
        out.claim[h] = true;
        say(str::format("'", name, "' equipped from the ", sideName(g_equipDraw.shoulder), " shoulder: drawn into the ", sideName(h), " hand"));
        g_equipDraw = EquipDraw();
      } else if (in.now - g_equipDraw.since > 2500) {
        say(str::format("'", name, "' was not equipped in 2.5 s: the draw is called off"));
        g_equipDraw = EquipDraw();
      } else {
        out.claim[h] = true;
      }
    }

    // The swap of roles: the first weapon put away, the shoulder one equipped and drawn into its hand, then the first one as the second weapon
    if (g_swap.stage >= 0) {
      const uint8_t* mainF = formById(g_swap.mainForm);
      const uint8_t* secondF = formById(g_swap.secondForm);
      std::string mainName = mainF ? formInfo(mainF).name : hex8(g_swap.mainForm);
      std::string secondName = secondF ? formInfo(secondF).name : hex8(g_swap.secondForm);
      uint64_t age = in.now - g_swap.since;

      if (g_swap.stage <= 1 && g_swap.mainHand >= 0)
        out.claim[g_swap.mainHand] = in.grip[g_swap.mainHand];

      if (g_swap.stage == 0) {
        if (!in.out) {
          if (askEquip(g_swap.mainForm)) {
            g_swap.stage = 1;
            g_swap.since = in.now;
          } else {
            say("swap: gave up: the shoulder weapon could not be equipped (no script bridge)");
            g_swap = Swap();
          }
        } else if (age > 1500) {
          say(str::format("swap: gave up: '", secondName, "' was not put away in 1.5 s"));
          g_swap = Swap();
        }
      } else if (g_swap.stage == 1) {
        if (g_equipResultForm == g_swap.mainForm && g_equipResult == 0) {
          say(str::format("swap: gave up: '", mainName, "' is not in your inventory"));
          g_swap = Swap();
        } else if (eId == g_swap.mainForm && !in.out && in.action == -1 && !in.drawing) {
          out.drawHand = g_swap.mainHand;
          say(str::format("swap: '", mainName, "' equipped and drawn into the ", sideName(g_swap.mainHand), " hand"));
          g_swap.stage = 2;
          g_swap.since = in.now;
        } else if (age > 2500) {
          say(str::format("swap: gave up: '", mainName, "' was not equipped in 2.5 s"));
          g_swap = Swap();
        }
      } else if (g_swap.stage == 2) {
        if (in.out && eId == g_swap.mainForm) {
          g_swap.stage = 3;
          g_swap.since = in.now;
        } else if (age > 2500) {
          say(str::format("swap: gave up: '", mainName, "' did not come out in 2.5 s"));
          g_swap = Swap();
        }
      } else if (g_swap.stage == 3 && in.now - g_swap.lastTry >= 250) {
        g_swap.lastTry = in.now;
        VrHotKeyItem key;
        int32_t k = hotkeyOf(g_swap.secondForm, &key);
        std::string why = "it has no numbered holster any more";
        bool ok = k >= 0 && vrOffhandBegin(uint32_t(g_swap.secondHand), k, key.form, key.count, secondName, true, in.holder, in.weapon, why);

        if (ok) {
          say(str::format("swap: '", secondName, "' drawn as the second weapon in the ", sideName(g_swap.secondHand), " hand (from holster ", k + 1, ")"));
          g_swap = Swap();
        } else if (age > 3000) {
          say(str::format("swap: gave up: '", secondName, "' could not be drawn as the second weapon in time (main weapon '", mainName, "', ", why, ")"));
          g_swap = Swap();
        } else if (!g_swap.refusedSaid) {
          g_swap.refusedSaid = true;
          say(str::format("swap: the second gun does not allow '", secondName, "' yet (", why, "): trying again for 3 seconds"));
        }
      }
    }

    // ---- what is shown, where ----
    if (!in.active || !in.axesKnown) {
      // A menu with HideInMenus off: the weapons stay where they were
      if (!(in.menu && !on(VisHideInMenus)))
        clearShown();

      g_carry[0] = g_carry[1] = Carry();
      g_shoulderShown[0] = g_shoulderShown[1] = false;
      finish();
      return out;
    }

    const VrVector3 U = { 0.0f, 1.0f, 0.0f };
    const VrVector3 F = unit(in.forward, { 0.0f, 0.0f, -1.0f });
    const VrVector3 R = unit(in.right, { 1.0f, 0.0f, 0.0f });
    // Kept between frames (their room reused: nothing allocated a frame)
    static std::vector<Want> wants;
    static std::vector<Shown> shown;
    wants.clear();
    shown.clear();
    bool eOut = in.out || in.drawing;

    // The holster carries: started and let go (the angle saved)
    for (uint32_t h = 0; h < 2; h++) {
      int32_t k = in.carried[h];

      if (k != g_carry[h].slot && g_carry[h].slot >= 0) {
        int32_t was = g_carry[h].slot;

        if (g_carry[h].weapon && on(VisSetAngle) && g_lastKnown[was]) {
          Angle& a = g_angle[was];
          a.known = true;
          a.b = { vrDot(g_lastB[was], F), vrDot(g_lastB[was], R), g_lastB[was].y };
          a.t = { vrDot(g_lastT[was], F), vrDot(g_lastT[was], R), g_lastT[was].y };
          saveAngle(uint32_t(was));
          VrVector3 s = cross(a.b, a.t);
          char nine[200];
          std::snprintf(nine, sizeof(nine), "%.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f", a.b.x, a.b.y, a.b.z, a.t.x, a.t.y, a.t.z, s.x, s.y, s.z);
          say(str::format("holster ", was + 1, ": its weapon's angle set by hand and saved (barrel / top / side in forward, right, up: ", nine, ")"));
        }

        g_carry[h] = Carry();
      }

      if (k >= 0 && k < 8 && g_carry[h].slot != k) {
        g_carry[h].slot = k;
        g_carry[h].weapon = false;
        VrQuaternion inv = vrConjugate(in.hand[h].orientation);
        VrVector3 b0 = g_lastKnown[k] ? g_lastB[k] : U * -1.0f;
        VrVector3 t0 = g_lastKnown[k] ? g_lastT[k] : F;
        g_carry[h].b = vrRotate(inv, b0);
        g_carry[h].t = vrRotate(inv, t0);
        say(str::format("holster ", k + 1, " carried by the ", sideName(int32_t(h)), " hand: ", on(VisSetAngle) ? "its weapon turns with the hand" : "its weapon keeps its hang (SetAngleWhileMovingHolster off)"));
      }
    }

    // The numbered holsters
    for (int32_t k = 0; k < 8; k++) {
      const VrHotKeyItem& it = g_keysNow[k];

      if (!g_keysOk[k] || !it.form || it.formType != VrGame::FormTypeWeapon)
        continue;

      const FormInfo& fi = formInfo(it.form);
      int32_t kind = fi.valid ? kindOf(fi.type) : -1;

      if (kind < 0)
        continue;

      if (onShoulder(fi.formId) >= 0) {
        g_slotOnShoulder[k] = true;
        continue;
      }

      if (!on(VisShowNumbered) || !in.slotKnown[k] || !in.slotOn[k])
        continue;

      if ((fi.formId == eId && eOut) || (in.offhandForm && fi.formId == in.offhandForm)) {
        markGone(fi.formId, -2, fi.name);
        continue;
      }

      if (pausedNow(fi.formId, k, in.now, fi.name))
        continue;

      Want w;
      w.form = it.form;
      w.formId = fi.formId;
      w.kind = kind;
      w.spot = k;
      int32_t carrier = in.carried[0] == k ? 0 : in.carried[1] == k ? 1 : -1;
      VrVector3 rel = in.slotAt[k] - in.head.position;
      float sg = vrDot(rel, R) >= 0.0f ? 1.0f : -1.0f;
      VrVector3 O = R * sg;

      if (carrier >= 0) {
        w.at = in.slotAt[k];

        if (on(VisSetAngle)) {
          w.b = vrRotate(in.hand[carrier].orientation, g_carry[carrier].b);
          w.t = vrRotate(in.hand[carrier].orientation, g_carry[carrier].t);
        } else {
          holsterHang(uint32_t(kind), sg, F, R, U, w.b, w.t);
        }

        g_carry[carrier].weapon = true;
      } else {
        w.at = in.slotAt[k] + F * value(vrVisHang(uint32_t(kind), HangForward)) + O * value(vrVisHang(uint32_t(kind), HangOutward))
          + U * value(vrVisHang(uint32_t(kind), HangUp)) + (in.powerArmor ? O * value(VisPaOutward) : VrVector3 { });

        if (g_angle[k].known) {
          const Angle& a = g_angle[k];
          w.b = F * a.b.x + R * a.b.y + U * a.b.z;
          w.t = F * a.t.x + R * a.t.y + U * a.t.z;
        } else {
          holsterHang(uint32_t(kind), sg, F, R, U, w.b, w.t);
        }
      }

      w.b = unit(w.b, U * -1.0f);
      w.t = unit(w.t - w.b * vrDot(w.t, w.b), F);
      g_lastB[k] = w.b;
      g_lastT[k] = w.t;
      g_lastKnown[k] = true;
      g_slotShown[k] = carrier < 0;
      g_slotGrip[k] = w.at;
      g_slotReplaced[k] = true;
      wants.push_back(w);
    }

    // The equipped weapon put away with no place of its own: on the back (or the old hip spot), on the side of the hand that held it
    int32_t eSlot = eId ? hotkeyOf(eId) : -1;
    int32_t eShoulder = onShoulder(eId);
    int32_t eSide = -1;
    bool eHere = eId && eInfo && kindOf(eInfo->type) >= 0 && !eOut && eShoulder < 0
      && !(eSlot >= 0 && in.slotOn[eSlot]);

    if (eHere) {
      int32_t sideMode = std::clamp(int32_t(value(VisSide)), 0, 2);
      eSide = sideMode == 1 ? 0 : sideMode == 2 ? 1 : (g_lastHand == 0 ? 0 : 1);
    }

    int32_t putMode = std::clamp(int32_t(value(VisPutAwayAt)), 0, 2);

    // The shoulders: each one's weapon (or the put-away one with no place, which hides the one kept on its side)
    uint32_t backId[2] = { };

    for (int32_t s = 0; s < 2; s++) {
      g_shoulderShown[s] = false;

      if (eHere && putMode == 1 && eSide == s)
        backId[s] = eId;
      else if (on(VisShoulders) && g_shoulder[s] && !(g_shoulder[s] == eId && eOut) && g_shoulder[s] != in.offhandForm)
        backId[s] = g_shoulder[s];
    }

    bool both = backId[0] && backId[1];

    if (in.backKnown) {
      for (int32_t s = 0; s < 2; s++) {
        if (!backId[s])
          continue;

        const uint8_t* f = backId[s] == eId ? in.weapon : formById(backId[s]);
        const FormInfo* fi = f ? &formInfo(f) : nullptr;

        if (!fi || !fi->valid || kindOf(fi->type) < 0)
          continue;

        if (pausedNow(fi->formId, 8 + s, in.now, fi->name))
          continue;

        float sg = s ? 1.0f : -1.0f;
        Want w;
        w.form = f;
        w.formId = fi->formId;
        w.kind = kindOf(fi->type);
        w.spot = 8 + s;
        w.at = backGrip(in, s, both);
        backHang(sg, both, unit(in.backForward, F), unit(in.backRight, R), U, w.b, w.t);
        g_shoulderShown[s] = g_shoulder[s] == fi->formId;
        g_shoulderGrip[s] = w.at;
        wants.push_back(w);
      }
    }

    if (eHere && putMode == 2 && in.hipKnown && eSide >= 0 && !pausedNow(eId, 10 + eSide, in.now, eInfo->name)) {
      int32_t kind = kindOf(eInfo->type);
      float sg = eSide ? 1.0f : -1.0f;
      Want w;
      w.form = in.weapon;
      w.formId = eId;
      w.kind = kind;
      w.spot = 10 + eSide;
      w.at = in.hipAt[eSide] + F * value(vrVisHang(uint32_t(kind), HangForward)) + R * (sg * value(vrVisHang(uint32_t(kind), HangOutward)))
        + U * value(vrVisHang(uint32_t(kind), HangUp)) + (in.powerArmor ? R * (sg * value(VisPaOutward)) : VrVector3 { });
      holsterHang(uint32_t(kind), sg, F, R, U, w.b, w.t);
      wants.push_back(w);
    } else if (eId && !eOut && eShoulder < 0 && !(eSlot >= 0 && in.slotOn[eSlot]) && putMode == 0) {
      markGone(eId, -1, eInfo ? eInfo->name : std::string("?"));
    }

    // Into the game world, for the hook

    if (in.toGame) {
      for (const Want& w : wants) {
        Shown s;
        s.formId = w.formId;
        s.form   = w.form;
        s.info   = &formInfo(w.form);
        s.kind   = w.kind;
        s.spot   = w.spot;
        s.grip   = in.toGame(w.at);
        VrVector3 gb = in.toGame(w.at + w.b * 0.1f) - s.grip;
        VrVector3 gt = in.toGame(w.at + w.t * 0.1f) - s.grip;
        s.b = unit(gb, { 0.0f, 0.0f, -1.0f });
        s.t = unit(gt - s.b * vrDot(gt, s.b), { 1.0f, 0.0f, 0.0f });
        s.s = cross(s.b, s.t);
        // The model's own size in the game world (the body is in game units too, whatever the world's size option) times the setting
        s.scale = value(VisScale);
        shown.push_back(s);
      }
    }

    {
      std::lock_guard<std::mutex> lock(g_mutex);
      g_shown.swap(shown);
    }

    finish();
    return out;
  }


  // ---- the models, in the first-person update ----------------------------------------------------------------------------------

  namespace {

    using LoadFn    = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using CloneFn   = void* (__thiscall*)(void* object, void* process);
    using InitFn    = void  (__thiscall*)(void* process, float scale);
    using FreeFn    = void  (__thiscall*)(void* process);
    using AttachFn  = void  (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using DetachFn  = void  (__thiscall*)(void* node, void* child);
    using UpdateFn  = void  (__fastcall*)(void* object, void* unused, void* updateData);

    struct Xform { float r[3][3]; VrVector3 p; float scale; };

    Xform worldOf(void* node) { return field<Xform>(node, VrGame::ObjectWorldRotation); }

    struct Model {
      uint32_t    formId   = 0;
      void*       node     = nullptr;
      bool        failed   = false;
      bool        measured = false;
      bool        wanted   = false;
      uint64_t    lastShown = 0;
      std::string name;
      VrVector3   barrel   = { 0.0f, 1.0f, 0.0f };
      VrVector3   top      = { 0.0f, 0.0f, 1.0f };
      VrVector3   grip     = { };
    };

    std::vector<Model> g_models;

    void detach(void* node) {
      if (void* p = field<void*>(node, 0x18)) {
        void** vt = field<void**>(p, 0);

        if (readable(vt, sizeof(void*) * 64))
          reinterpret_cast<DetachFn>(vt[VrGame::NodeDetachChildSlot / sizeof(void*)])(p, node);
      }
    }

    void freeModel(Model& m) {
      if (m.node) {
        detach(m.node);
        vrNodeAssign(&m.node, nullptr);
      }
    }

    // The mesh's points in the model's own frame (its root's world transform taken off), at most every 3rd of a big mesh
    void collectPoints(void* node, void* rootNode, std::vector<VrVector3>& out, int depth) {
      if (!readable(node, 0xBC) || depth > 48 || out.size() > 60000)
        return;

      using TestFn = void* (__thiscall*)(void* object);
      auto test = [] (void* object, uint32_t slot) {
        void** vt = field<void**>(object, 0);
        return readable(vt, (slot + 1) * sizeof(void*)) && reinterpret_cast<TestFn>(vt[slot])(object) != nullptr;
      };

      // NiAVObject vtable +0x18 (slot 6) = as geometry (VrGame::ObjectGetAsGeometrySlot); NiGeometry +0xB8 its data: +0x08 vertex count, +0x20 vertices
      if (test(node, VrGame::ObjectGetAsGeometrySlot / sizeof(void*))) {
        void* data = field<void*>(node, VrGame::GeometryModelData);

        if (readable(data, 0x24)) {
          unsigned count = field<unsigned short>(data, 8);
          VrVector3* vertices = field<VrVector3*>(data, 0x20);

          if (count && readable(vertices, count * sizeof(VrVector3))) {
            Xform g = worldOf(node), r = worldOf(rootNode);
            float rs = std::fabs(r.scale) > 1e-4f ? r.scale : 1.0f;

            for (unsigned i = 0; i < count; i += (count > 6000 ? 3 : 1)) {
              VrVector3 v = vertices[i] * g.scale;
              VrVector3 w = { g.r[0][0] * v.x + g.r[0][1] * v.y + g.r[0][2] * v.z + g.p.x - r.p.x, g.r[1][0] * v.x + g.r[1][1] * v.y + g.r[1][2] * v.z + g.p.y - r.p.y,
                              g.r[2][0] * v.x + g.r[2][1] * v.y + g.r[2][2] * v.z + g.p.z - r.p.z };
              out.push_back({ (r.r[0][0] * w.x + r.r[1][0] * w.y + r.r[2][0] * w.z) / rs, (r.r[0][1] * w.x + r.r[1][1] * w.y + r.r[2][1] * w.z) / rs,
                              (r.r[0][2] * w.x + r.r[1][2] * w.y + r.r[2][2] * w.z) / rs });
            }
          }
        }
      }

      if (!test(node, 3))
        return;

      unsigned n = field<unsigned short>(node, VrGame::NodeChildCount);
      void** children = field<void**>(node, VrGame::NodeChildren);

      if (!children || n > 4096 || !readable(children, n * sizeof(void*)))
        return;

      for (unsigned i = 0; i < n; i++) {
        if (children[i])
          collectPoints(children[i], rootNode, out, depth + 1);
      }
    }

    VrVector3 axisOf(int32_t code) {
      int32_t a = std::abs(code) - 1;
      float sign = code < 0 ? -1.0f : 1.0f;
      VrVector3 v = { };

      if (a == 0) v.x = sign;
      if (a == 1) v.y = sign;
      if (a == 2) v.z = sign;
      return v;
    }

    std::string axisText(const VrVector3& v) {
      const char* sign = (v.x + v.y + v.z) < 0.0f ? "-" : "+";
      char letter = std::fabs(v.x) > 0.5f ? 'X' : std::fabs(v.y) > 0.5f ? 'Y' : 'Z';
      return std::string(sign) + letter;
    }

    // Which way the model points, from its shape: the barrel toward its ProjectileNode (else its longest side, the side that reaches farther from
    // its origin); the top the taller of the other two, on the muzzle's side of the middle (else the side that reaches less far: a grip hangs below);
    // the grip its origin (where the game's hand holds it) when that is inside the model, else the low part of its rear slice
    void measure(Model& m, bool gun) {
      m.measured = true;
      std::vector<VrVector3> points;
      collectPoints(m.node, m.node, points, 0);
      int32_t forcedBarrel = int32_t(value(VisBarrelAxis)), forcedTop = int32_t(value(VisTopAxis));

      if (points.size() < 8) {
        if (forcedBarrel)
          m.barrel = axisOf(forcedBarrel);
        if (forcedTop)
          m.top = axisOf(forcedTop);

        say(str::format("'", m.name, "': its shape could not be measured: barrel taken as ", axisText(m.barrel), ", top ", axisText(m.top)));
        return;
      }

      float lo[3] = { 1e9f, 1e9f, 1e9f }, hi[3] = { -1e9f, -1e9f, -1e9f };

      for (const VrVector3& p : points) {
        const float c[3] = { p.x, p.y, p.z };

        for (int i = 0; i < 3; i++) {
          lo[i] = std::min(lo[i], c[i]);
          hi[i] = std::max(hi[i], c[i]);
        }
      }

      float extent[3] = { hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2] };
      VrVector3 muzzle = { };
      bool hasMuzzle = false;

      if (void* node = reinterpret_cast<void*>(vrFindGameObject(reinterpret_cast<uintptr_t>(m.node), "ProjectileNode", 12))) {
        Xform mw = worldOf(node), r = worldOf(m.node);
        float rs = std::fabs(r.scale) > 1e-4f ? r.scale : 1.0f;
        VrVector3 w = mw.p - r.p;
        muzzle = { (r.r[0][0] * w.x + r.r[1][0] * w.y + r.r[2][0] * w.z) / rs, (r.r[0][1] * w.x + r.r[1][1] * w.y + r.r[2][1] * w.z) / rs,
                   (r.r[0][2] * w.x + r.r[1][2] * w.y + r.r[2][2] * w.z) / rs };
        hasMuzzle = vrLength(muzzle) > 3.0f;
      }

      const float mc[3] = { muzzle.x, muzzle.y, muzzle.z };
      int f;

      if (hasMuzzle)
        f = std::fabs(mc[0]) >= std::fabs(mc[1]) && std::fabs(mc[0]) >= std::fabs(mc[2]) ? 0 : (std::fabs(mc[1]) >= std::fabs(mc[2]) ? 1 : 2);
      else
        f = extent[0] > extent[1] ? (extent[0] > extent[2] ? 0 : 2) : (extent[1] > extent[2] ? 1 : 2);

      float fSign = hasMuzzle ? (mc[f] < 0.0f ? -1.0f : 1.0f) : (hi[f] >= -lo[f] ? 1.0f : -1.0f);
      int a1 = (f + 1) % 3, a2 = (f + 2) % 3;
      int u = extent[a1] >= extent[a2] ? a1 : a2;
      float uSign = hasMuzzle ? (mc[u] >= 0.5f * (lo[u] + hi[u]) ? 1.0f : -1.0f) : (hi[u] > -lo[u] ? -1.0f : 1.0f);

      auto axisVec = [] (int i, float sign) { VrVector3 v = { }; if (i == 0) v.x = sign; if (i == 1) v.y = sign; if (i == 2) v.z = sign; return v; };
      m.barrel = forcedBarrel ? axisOf(forcedBarrel) : axisVec(f, fSign);
      m.top = forcedTop ? axisOf(forcedTop) : axisVec(u, uSign);

      if (std::fabs(vrDot(m.barrel, m.top)) > 0.5f)
        m.top = std::fabs(m.barrel.z) < 0.5f ? VrVector3 { 0.0f, 0.0f, 1.0f } : VrVector3 { 0.0f, 1.0f, 0.0f };

      // The grip: the origin when it is inside the model (2 units round), else the low part of the rear slice (guns)
      bool inside = lo[0] - 2.0f <= 0.0f && hi[0] + 2.0f >= 0.0f && lo[1] - 2.0f <= 0.0f && hi[1] + 2.0f >= 0.0f && lo[2] - 2.0f <= 0.0f && hi[2] + 2.0f >= 0.0f;
      std::string gripText = "its origin (where the hand holds it)";
      m.grip = { };

      if (!inside && gun) {
        float bLo = 1e9f, bHi = -1e9f, tLo = 1e9f, tHi = -1e9f;

        for (const VrVector3& p : points) {
          bLo = std::min(bLo, vrDot(p, m.barrel)); bHi = std::max(bHi, vrDot(p, m.barrel));
          tLo = std::min(tLo, vrDot(p, m.top));    tHi = std::max(tHi, vrDot(p, m.top));
        }

        float y0 = bLo + 0.25f * (bHi - bLo), y1 = bLo + 0.62f * (bHi - bLo);
        VrVector3 sum = { };
        uint32_t used = 0;

        for (const VrVector3& p : points) {
          float pb = vrDot(p, m.barrel), pt = vrDot(p, m.top);

          if (pb >= y0 && pb <= y1 && pt <= tLo + 0.40f * (tHi - tLo)) {
            sum = sum + p;
            used++;
          }
        }

        if (used) {
          m.grip = sum * (1.0f / float(used));
          gripText = str::format("measured at ", m.grip.x, " ", m.grip.y, " ", m.grip.z, " (its origin is outside it)");
        }
      } else if (!inside) {
        m.grip = { 0.5f * (lo[0] + hi[0]), 0.5f * (lo[1] + hi[1]), 0.5f * (lo[2] + hi[2]) };
        m.grip = m.grip - m.barrel * (vrDot(m.grip, m.barrel) - std::min(vrDot(VrVector3 { lo[0], lo[1], lo[2] }, m.barrel), vrDot(VrVector3 { hi[0], hi[1], hi[2] }, m.barrel)));
        gripText = "the end opposite its barrel / blade (its origin is outside it)";
      }

      char size[160];
      std::snprintf(size, sizeof(size), "size x %.1f..%.1f, y %.1f..%.1f, z %.1f..%.1f", lo[0], hi[0], lo[1], hi[1], lo[2], hi[2]);
      say(str::format("'", m.name, "': ", size, " -> barrel ", axisText(m.barrel), forcedBarrel ? " (ModelBarrelAxis)" : hasMuzzle ? " (toward its ProjectileNode)" : " (its longest side)",
        ", top ", axisText(m.top), forcedTop ? " (ModelTopAxis)" : "", "; grip ", gripText, "; ", points.size(), " mesh points"));
    }

    Model* modelFor(const Shown& s, uint64_t now) {
      for (Model& m : g_models) {
        if (m.formId == s.formId)
          return &m;
      }

      // Room for it: the oldest one not shown now let go
      if (g_models.size() >= MaxModels) {
        size_t oldest = g_models.size();

        for (size_t i = 0; i < g_models.size(); i++) {
          if (!g_models[i].wanted && (oldest == g_models.size() || g_models[i].lastShown < g_models[oldest].lastShown))
            oldest = i;
        }

        if (oldest == g_models.size())
          return nullptr;

        freeModel(g_models[oldest]);
        g_models.erase(g_models.begin() + ptrdiff_t(oldest));
      }

      if (!s.info)
        return nullptr;

      g_models.reserve(MaxModels + 1);
      Model m;
      m.formId = s.formId;
      const FormInfo& fi = *s.info;
      m.name = fi.name;
      std::string path = fi.path;

      if (!fi.valid || path.empty()) {
        m.failed = true;
        say(str::format("'", m.name, "' (", hex8(s.formId), "): it has no model: not shown"));
        g_models.push_back(m);
        return &g_models.back();
      }

      {
        std::string lower = path;
        std::transform(lower.begin(), lower.end(), lower.begin(), [] (unsigned char c) { return char(std::tolower(c)); });

        if (lower.rfind("meshes\\", 0) != 0)
          path = "Meshes\\" + path;
      }

      auto t0 = std::chrono::steady_clock::now();
      void* loader = *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton);
      void* cached = loader ? reinterpret_cast<LoadFn>(VrGame::ModelLoaderLoadFile)(loader, path.c_str(), 0, 1, 0, 0, 0) : nullptr;
      void* copy = nullptr;

      if (cached) {
        alignas(4) uint8_t process[VrGame::CloningProcessSize];
        reinterpret_cast<InitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
        copy = reinterpret_cast<CloneFn>(VrGame::ObjectClone)(cached, process);
        g_vhClones += copy ? 1 : 0;
        reinterpret_cast<FreeFn>(VrGame::CloningProcessDestruct)(process);
      }

      double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

      if (!copy) {
        m.failed = true;
        say(str::format("'", m.name, "' (", hex8(s.formId), "): its model '", path, "' could not be loaded: not shown"));
        g_models.push_back(m);
        return &g_models.back();
      }

      // Drawn only: no collision of its own
      vrVisitGameObjects(reinterpret_cast<uintptr_t>(copy), 24, [] (uintptr_t object, uint32_t) {
        *reinterpret_cast<uintptr_t*>(object + VrGame::ObjectCollision) = 0;
      });

      vrNodeAssign(&m.node, copy);
      say(str::format("'", m.name, "' (", hex8(s.formId), ", ", kindName(s.kind), "): its model '", path, "' loaded and copied in ", int(ms * 100.0 + 0.5) / 100.0, " ms"));
      g_models.push_back(m);
      return &g_models.back();
    }

  }


  void vrVisHolstersPlace(uint8_t* root, void* updateData) {
    auto t0 = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(g_mutex);

    if (g_models.empty() && g_shown.empty())
      return;

    VrVector3 shift;
    bool ready = root && vrFirstPersonDrawShift(shift);
    uint64_t now = GetTickCount64();

    for (Model& m : g_models)
      m.wanted = false;

    if (ready) {
      Xform rw = worldOf(root);
      float rs = std::fabs(rw.scale) > 1e-4f ? rw.scale : 1.0f;

      for (const Shown& s : g_shown) {
        Model* m = modelFor(s, now);

        if (!m || m->failed || !m->node)
          continue;

        m->wanted = true;
        m->lastShown = now;

        if (field<void*>(m->node, 0x18) != root) {
          detach(m->node);
          reinterpret_cast<AttachFn>(field<void**>(root, 0)[VrGame::NodeAttachChildSlot / sizeof(void*)])(root, m->node, 1);

          if (field<void*>(m->node, 0x18) != root)
            continue;
        }

        // Its turn in the world: the measured barrel / top / side of the model onto the wanted ones
        VrVector3 bm = m->barrel, tm = m->top, sm = cross(bm, tm);
        const float bmv[3] = { bm.x, bm.y, bm.z }, tmv[3] = { tm.x, tm.y, tm.z }, smv[3] = { sm.x, sm.y, sm.z };
        VrVector3 col[3];

        for (int c = 0; c < 3; c++)
          col[c] = s.b * bmv[c] + s.t * tmv[c] + s.s * smv[c];

        VrVector3 gripRot = col[0] * m->grip.x + col[1] * m->grip.y + col[2] * m->grip.z;
        VrVector3 origin = s.grip - gripRot * s.scale;
        VrVector3 d = origin - shift - rw.p;
        Xform t;

        for (int r = 0; r < 3; r++) {
          for (int c = 0; c < 3; c++) {
            const float cv[3] = { col[c].x, col[c].y, col[c].z };
            t.r[r][c] = rw.r[0][r] * cv[0] + rw.r[1][r] * cv[1] + rw.r[2][r] * cv[2];
          }
        }

        t.p = { (rw.r[0][0] * d.x + rw.r[1][0] * d.y + rw.r[2][0] * d.z) / rs, (rw.r[0][1] * d.x + rw.r[1][1] * d.y + rw.r[2][1] * d.z) / rs,
                (rw.r[0][2] * d.x + rw.r[1][2] * d.y + rw.r[2][2] * d.z) / rs };
        t.scale = s.scale / rs;
        field<Xform>(m->node, VrGame::ObjectLocalRotation) = t;
        field<uint32_t>(m->node, VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;
        reinterpret_cast<UpdateFn>(VrGame::ObjectUpdate)(m->node, nullptr, updateData);

        // Once, with its world transforms made: which way it points and where its grip is (placed with them from the next eye on)
        if (!m->measured)
          measure(*m, s.info && s.info->valid && s.info->type >= 3 && s.info->type <= 9);
      }
    }

    uint32_t kept = 0;

    for (Model& m : g_models) {
      if (m.node && !m.wanted)
        field<uint32_t>(m.node, VrGame::ObjectFlags) |= VrGame::ObjectFlagAppCulled;

      kept += m.node ? 1 : 0;
    }

    g_modelsKept = kept;
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    g_placeMs += ms;
    g_placeMost = std::max(g_placeMost, ms);
    g_places++;
  }



  // ---- the selfie view: a copy of the body in front of you ---------------------------------------------------------------------
  //
  // 07/12 (user: the add-on's selfie view, its INI [Selfie]; only its behaviour, none of its code): a hand held over the head (SelfieRaise
  // units over its top, open, for SelfieHold s) calls a copy of the body SelfieDistance units in front of you, facing you. The copy is the
  // player's third-person 3D cloned ONCE (its animation controllers and physics links left out while it is cloned), hung under the world
  // scene graph and lit by the world's shadow scene node; each frame, after VrPlayerBody::update posed the body for the eyes, every node's
  // local transform is copied onto the copy's (a part shrunk away there, the head and an arm drawn by the first-person model, keeps its own
  // size on the copy), its arms bent so that its hands reach the hands you hold and its head turned as the headset (07/12 b), and the copy's root is put at its spot turned to face you.
  // The holstered weapons and the second gun are drawn on it too (copies of their models placed the same way). While the hand that called it
  // stays up, turning it turns the copy; held up again it goes. A game menu, a load, a change of cell and the switch let go of it at once (a
  // load: hidden at once, let go of once in game again). Logs "VR: VisHolster: selfie view ...".

  uintptr_t vrBodyShownRoot();   // vr_body.cpp: the body's root posed for this frame's eyes (0: not shown)
  bool vrBodySelfieHead(VrGameRotation& head, VrVector3& look);   // vr_body.cpp: the head bone's world turn as the headset this frame

  namespace {

    constexpr float     SelfieHeadTop   = 0.10f;   // the top of the head over the headset (m)
    constexpr float     SelfieDownBy    = 0.04f;   // the hand is down again this far under the line (m)
    constexpr uint32_t  SelfieMaxPairs  = 768;
    constexpr float     SelfieElbowOut  = 0.35f;   // the elbow's pole out and back (the body's own, vr_body.cpp ElbowOut / ElbowBack)
    constexpr float     SelfieElbowBack = 0.25f;
    constexpr uint32_t  SelfieMaxGuns   = 12;
    constexpr uint64_t  SelfieSettleMs  = 1000;    // an outfit change copied again once its parts stay the same this long
    // NiObjectNET::m_spControllers (+0x0C: NiObjectNET::GetController 0x00A5C570 reads [ecx+0Ch], VrGame::ObjectGetControllerPrologue)
    constexpr uintptr_t ObjectControllers = 0x0C;
    // TESObjectREFR's render state and its root (vr_body.cpp RefRenderState / RenderStateRoot, the body's own reading)
    constexpr uintptr_t SelfieRefRenderState  = 0x64;
    constexpr uintptr_t SelfieRenderStateRoot = 0x14;
    // BSFadeNode's fade (vr_body.cpp vrBodyPartsWatch: FadeLast / FadeCurrent) and NiAVObject::UpdateProperties (vr_body.cpp, checked the same way)
    constexpr uintptr_t SelfieFadeLast = 0xB4, SelfieFadeCurrent = 0xB8;
    constexpr uintptr_t SelfieUpdateProperties = 0x00A5A040;
    constexpr uint8_t   SelfieUpdatePropertiesPrologue[] = { 0x51, 0x56, 0x8B, 0xF1, 0x6A, 0x00, 0xB9, 0xA0, 0x42, 0x1F, 0x01 };

    using SelfieCellFn  = uint8_t* (__fastcall*)(uint8_t* object, void* unused);   // TESObjectREFR::GetParentCell (vr_hand_body.cpp)
    using SelfieSceneFn = void (__thiscall*)(void* shadowSceneNode, void* object);  // ShadowSceneNode Add / RemoveObject (vr_self_hit.cpp)

    // A node of the body and its copy's; the copy's own scale when cloned (kept where the body's is shrunk away)
    struct SelfiePair {
      void*    src   = nullptr;   // a reference held
      uint8_t* dst   = nullptr;
      float    scale = 1.0f;
      VrVector3 at   = { };       // the copy's own local translation when cloned
    };

    // A weapon drawn on the copy (a copy of the model shown on you): on a holster, the second gun, the weapon in your hand (07/12 c)
    enum : uint8_t { SelfieHolstered = 0, SelfieSecond = 1, SelfieMain = 2 };

    struct SelfieGun {
      uint32_t formId  = 0;
      uint8_t  kind    = SelfieHolstered;
      void*    node    = nullptr;
      bool     lit     = false;
      bool     used    = false;
      // its root's own local transform in its model (the weapon in the hand is placed by its "Weapon" node, the model's root under it)
      VrGameRotation ownR;
      VrVector3      ownP = { };
      float          ownS = 1.0f;
    };

    struct SelfieState {
      // The gesture: since when each hand is up (0 not), whether it came down since it last called / sent the copy, the hand turning the copy
      uint64_t     upSince[2] = { };
      bool         armed[2]   = { true, true };
      int32_t      turning    = -1;
      VrQuaternion turnWas;
      float        turnedNow  = 0.0f;
      // The copy's turn about the vertical (degrees: 180 = facing you as called), where it stands from (game world) and the way to it (level)
      float        yaw   = 180.0f;
      VrVector3    from  = { };
      VrVector3    ahead = { 0.0f, 1.0f, 0.0f };
      // The copy
      void*        root     = nullptr;   // a reference held
      bool         lit      = false;
      bool         shown    = false;
      uintptr_t    source   = 0;         // the body's root copied (pairs[0].src)
      uintptr_t    first    = 0;         // the first-person model (only to know it changed)
      std::vector<SelfiePair> pairs;
      int32_t      upperAt[2] = { -1, -1 }, foreAt[2] = { -1, -1 }, handAt[2] = { -1, -1 };   // the pairs of the upper arms, forearms, hands
      int32_t      pelvisAt = -1, neckAt = -1, headAt = -1;                                  // and of the pelvis, the neck, the head
      uint8_t*     weapon   = nullptr;   // the copy's "Weapon" node
      uint32_t     mainFormId = 0;       // 07/12 c: the equipped weapon and its model's path (for the copy's hand)
      std::string  mainPath;
      void*        weaponSrc = nullptr;  // the body's (a reference held), for the outfit's signature
      uint32_t     signature = 0;        // the parts as copied
      uint32_t     pendingSig = 0;       // the parts as they changed to
      uint64_t     changedAt = 0;
      uint8_t*     cell     = nullptr;
      // A load: hidden at once, let go of once in game again
      bool         dropLater = false;
      std::string  dropWhy;
      std::vector<SelfieGun> guns;
      std::string  notShownWhy;
      // The cost
      double       ms = 0.0, most = 0.0;
      uint32_t     frames = 0;
      uint64_t     costAt = 0;
      float        handGap[2] = { }, handGapMost = 0.0f;
      uint32_t     handGapN[2] = { };
      // The frame rate (the update's own clock, smoothed)
      std::chrono::steady_clock::time_point frameAt;
      bool         frameKnown = false;
      double       frameMs = 0.0;
    };

    SelfieState g_selfie;

    VrGameRotation turnZ(float degrees) {
      float c = std::cos(degrees * Deg), s = std::sin(degrees * Deg);
      VrGameRotation r;
      r.m[0][0] = c;  r.m[0][1] = -s; r.m[0][2] = 0.0f;
      r.m[1][0] = s;  r.m[1][1] = c;  r.m[1][2] = 0.0f;
      r.m[2][0] = 0.0f; r.m[2][1] = 0.0f; r.m[2][2] = 1.0f;
      return r;
    }

    // 07/12 b: the smallest turn taking the way \p from to \p to (world); none when either is too short
    VrGameRotation selfieBetween(const VrVector3& from, const VrVector3& to) {
      VrGameRotation r;
      VrVector3 f = unit(from, VrVector3 { }), t = unit(to, VrVector3 { });

      if (vrLength(f) < 0.5f || vrLength(t) < 0.5f)
        return r;

      VrVector3 k = cross(f, t);
      float sn = vrLength(k), cs = std::clamp(vrDot(f, t), -1.0f, 1.0f);

      if (sn < 1e-6f) {
        if (cs > 0.0f)
          return r;

        k = unit(cross(f, std::fabs(f.x) < 0.9f ? VrVector3 { 1.0f, 0.0f, 0.0f } : VrVector3 { 0.0f, 1.0f, 0.0f }), VrVector3 { 0.0f, 0.0f, 1.0f });
        sn = 0.0f;
      } else {
        k = k * (1.0f / sn);
      }

      float c1 = 1.0f - cs;
      r.m[0][0] = cs + k.x * k.x * c1;       r.m[0][1] = k.x * k.y * c1 - k.z * sn; r.m[0][2] = k.x * k.z * c1 + k.y * sn;
      r.m[1][0] = k.y * k.x * c1 + k.z * sn; r.m[1][1] = cs + k.y * k.y * c1;       r.m[1][2] = k.y * k.z * c1 - k.x * sn;
      r.m[2][0] = k.z * k.x * c1 - k.y * sn; r.m[2][1] = k.z * k.y * c1 + k.x * sn; r.m[2][2] = cs + k.z * k.z * c1;
      return r;
    }

    // The angle of a turn (degrees)
    float selfieAngle(const VrGameRotation& r) {
      float c = std::clamp((r.m[0][0] + r.m[1][1] + r.m[2][2] - 1.0f) * 0.5f, -1.0f, 1.0f);
      return std::acos(c) / Deg;
    }

    // A point in game units as "x y z" cm
    std::string selfieCm(const VrVector3& v) {
      const float k = 100.0f / UnitsPerMetre;
      return str::format(int(std::lround(v.x * k)), " ", int(std::lround(v.y * k)), " ", int(std::lround(v.z * k)));
    }

    VrGameRotation rotationOf(const Xform& x) {
      VrGameRotation r;
      std::memcpy(r.m, x.r, sizeof(r.m));
      return r;
    }

    void setCulled(void* node, bool culled) {
      uint32_t& flags = field<uint32_t>(node, VrGame::ObjectFlags);
      flags = culled ? (flags | VrGame::ObjectFlagAppCulled) : (flags & ~VrGame::ObjectFlagAppCulled);
    }

    void updateNode(void* node) {
      uint8_t data[VrGame::UpdateDataSize + 12] = { };
      reinterpret_cast<UpdateFn>(VrGame::ObjectUpdate)(node, nullptr, data);
    }

    // The node's local transform for a world one, under its parent now
    void setWorldUnder(void* node, const VrGameRotation& rot, const VrVector3& at, float scale) {
      void* parent = field<void*>(node, VrGame::ObjectParent);
      Xform t;

      if (!parent) {
        std::memcpy(t.r, rot.m, sizeof(t.r));
        t.p = at;
        t.scale = scale;
      } else {
        Xform pw = worldOf(parent);
        float ps = std::fabs(pw.scale) > 1e-4f ? pw.scale : 1.0f;
        VrGameRotation back = vrTranspose(rotationOf(pw));
        VrGameRotation local = back * rot;
        std::memcpy(t.r, local.m, sizeof(t.r));
        t.p = (back * (at - pw.p)) * (1.0f / ps);
        t.scale = scale / ps;
      }

      field<Xform>(node, VrGame::ObjectLocalRotation) = t;
    }

    void* shadowScene() {
      static int8_t ok = -1;

      if (ok < 0) {
        ok = VrGameMemory::matches(VrGame::ShadowSceneNodeAddObject, VrGame::ShadowSceneNodeAddObjectPrologue, sizeof(VrGame::ShadowSceneNodeAddObjectPrologue))
          && VrGameMemory::matches(VrGame::ShadowSceneNodeRemoveObject, VrGame::ShadowSceneNodeRemoveObjectPrologue, sizeof(VrGame::ShadowSceneNodeRemoveObjectPrologue))
          && VrGameMemory::readable(VrGame::ShadowSceneNodes, sizeof(uintptr_t)) ? 1 : 0;

        if (!ok)
          say("selfie view: the world's shadow scene node is not where expected: the copy is not lit by the world");
      }

      return ok ? reinterpret_cast<void* const*>(VrGame::ShadowSceneNodes)[0] : nullptr;
    }

    // Lit by the world (as the game does for a reference's 3D its cell takes: ShadowSceneNode AddObject; it skips a culled object)
    void lightUp(void* node, bool& lit) {
      void* scene = shadowScene();

      if (!scene || lit)
        return;

      bool culled = (field<uint32_t>(node, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled) != 0;
      setCulled(node, false);
      reinterpret_cast<SelfieSceneFn>(VrGame::ShadowSceneNodeAddObject)(scene, node);
      setCulled(node, culled);
      lit = true;
    }

    void letGo(void*& node, bool& lit) {
      if (!node)
        return;

      if (lit) {
        if (void* scene = shadowScene())
          reinterpret_cast<SelfieSceneFn>(VrGame::ShadowSceneNodeRemoveObject)(scene, node);

        lit = false;
      }

      setCulled(node, true);
      detach(node);
      vrNodeAssign(&node, nullptr);
    }

    void* worldGraph() {
      return VrGameMemory::readable(VrGame::WorldSceneGraph, sizeof(uintptr_t)) ? *reinterpret_cast<void* const*>(VrGame::WorldSceneGraph) : nullptr;
    }

    bool hang(void* node) {
      void* graph = worldGraph();

      if (!graph)
        return false;

      if (field<void*>(node, VrGame::ObjectParent) != graph) {
        detach(node);
        reinterpret_cast<AttachFn>(field<void**>(graph, 0)[VrGame::NodeAttachChildSlot / sizeof(void*)])(graph, node, 1);
      }

      return field<void*>(node, VrGame::ObjectParent) == graph;
    }

    uint8_t* playerRef() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<uint8_t* const*>(VrGame::Player) : nullptr;
    }

    // The player's third-person root and first-person root now
    void playerRoots(uintptr_t& third, uintptr_t& first) {
      third = first = 0;
      uint8_t* player = playerRef();

      if (!player || !readable(player, VrGame::PlayerFirstPersonRoot + 4))
        return;

      uintptr_t state = field<uintptr_t>(player, SelfieRefRenderState);
      third = state && VrGameMemory::readable(state + SelfieRenderStateRoot, 4) ? *reinterpret_cast<const uintptr_t*>(state + SelfieRenderStateRoot) : 0;
      first = field<uintptr_t>(player, VrGame::PlayerFirstPersonRoot);
    }

    uint8_t* playerCell() {
      uint8_t* player = playerRef();
      return player ? reinterpret_cast<SelfieCellFn>(VrGame::RefGetParentCell)(player, nullptr) : nullptr;
    }

    // The body's parts as they stand (its root, its children, the weapon's, the first-person model): changes when the outfit or the weapon does
    uint32_t selfieSignature(uintptr_t third, uintptr_t first) {
      const SelfieState& s = g_selfie;
      uint32_t h = (2166136261u ^ uint32_t(third)) * 16777619u;
      h = (h ^ uint32_t(first)) * 16777619u;

      auto children = [&] (const void* node) {
        if (!node)
          return;

        const uint32_t* list = field<const uint32_t*>(const_cast<void*>(node), VrGame::NodeChildren);
        uint32_t count = std::min<uint32_t>(field<uint16_t>(const_cast<void*>(node), VrGame::NodeChildCount), 64u);

        for (uint32_t i = 0; list && i < count; i++)
          h = (h ^ list[i]) * 16777619u;
      };

      // Only the nodes we hold a reference on are read (never freed under us)
      if (third && third == s.source)
        children(reinterpret_cast<void*>(third));

      children(s.weaponSrc);
      return h;
    }

    bool nameIs(const void* object, const char* name) {
      const char* label = field<const char*>(const_cast<void*>(object), VrGame::ObjectName);
      return label && readable(label, 1) && name && !std::strcmp(label, name);
    }

    const char* nameOf(const void* object) {
      const char* label = field<const char*>(const_cast<void*>(object), VrGame::ObjectName);
      return label && readable(label, 1) ? label : nullptr;
    }

    // The copy's node for each of the body's (the same tree: the same children in the same order; by name when not)
    void pairUp(uintptr_t src, uintptr_t dst, uint32_t depth, uint32_t& meshes) {
      SelfieState& s = g_selfie;

      if (s.pairs.size() >= SelfieMaxPairs || depth > 64 || !readable(reinterpret_cast<void*>(src), 0xAC) || !readable(reinterpret_cast<void*>(dst), 0xAC))
        return;

      uintptr_t srcNode = vrGameAsNode(src), dstNode = vrGameAsNode(dst);

      if (!srcNode || !dstNode) {
        meshes++;
        return;
      }

      SelfiePair p;
      vrNodeAssign(&p.src, reinterpret_cast<void*>(src));
      p.dst = reinterpret_cast<uint8_t*>(dst);
      p.scale = field<float>(p.dst, VrGame::ObjectLocalScale);
      p.at    = field<VrVector3>(p.dst, VrGame::ObjectLocalTranslation);
      s.pairs.push_back(p);

      const uintptr_t* sc = field<const uintptr_t*>(reinterpret_cast<void*>(srcNode), VrGame::NodeChildren);
      const uintptr_t* dc = field<const uintptr_t*>(reinterpret_cast<void*>(dstNode), VrGame::NodeChildren);
      uint32_t sn = std::min<uint32_t>(field<uint16_t>(reinterpret_cast<void*>(srcNode), VrGame::NodeChildCount), 256u);
      uint32_t dn = std::min<uint32_t>(field<uint16_t>(reinterpret_cast<void*>(dstNode), VrGame::NodeChildCount), 256u);

      if (!sc || !dc || !readable(sc, sn * sizeof(uintptr_t)) || !readable(dc, dn * sizeof(uintptr_t)))
        return;

      for (uint32_t i = 0; i < sn; i++) {
        uintptr_t a = sc[i];
        uintptr_t b = i < dn ? dc[i] : 0;

        if (!a || !readable(reinterpret_cast<void*>(a), 0x40))
          continue;

        const char* an = nameOf(reinterpret_cast<void*>(a));

        if (!b || !readable(reinterpret_cast<void*>(b), 0x40) || (an && !nameIs(reinterpret_cast<void*>(b), an))) {
          b = 0;

          for (uint32_t k = 0; an && k < dn && !b; k++) {
            if (dc[k] && readable(reinterpret_cast<void*>(dc[k]), 0x40) && nameIs(reinterpret_cast<void*>(dc[k]), an))
              b = dc[k];
          }
        }

        if (b)
          pairUp(a, b, depth + 1, meshes);
      }
    }

    void selfieGunsLetGo() {
      for (SelfieGun& g : g_selfie.guns)
        letGo(g.node, g.lit);

      g_selfie.guns.clear();
    }

    // The copy let go of (\p why logged; null: quietly, to copy it again)
    void selfieRelease(const char* why) {
      SelfieState& s = g_selfie;
      bool had = s.root != nullptr;
      selfieGunsLetGo();
      letGo(s.root, s.lit);

      for (SelfiePair& p : s.pairs)
        vrNodeAssign(&p.src, nullptr);

      for (uint32_t i = 0; i < 2; i++)
        s.upperAt[i] = s.foreAt[i] = s.handAt[i] = -1;

      s.pelvisAt = s.neckAt = s.headAt = -1;

      vrNodeAssign(&s.weaponSrc, nullptr);
      s.pairs.clear();
      s.weapon = nullptr;
      s.source = s.first = 0;
      s.shown = false;
      s.changedAt = 0;
      s.dropLater = false;
      s.notShownWhy.clear();

      if (had && why)
        say(str::format("selfie view: off (", why, ")"));

      if (why) {
        s.turning = -1;
        s.yaw = 180.0f;
      }
    }

    // The body copied and hung in front of you (\p again: the outfit changed, its place and turn kept)
    bool selfieMake(const VrVisHolsterInput& in, bool again) {
      SelfieState& s = g_selfie;
      auto t0 = std::chrono::steady_clock::now();
      static const bool canClone = VrGameMemory::matches(VrGame::ObjectClone, VrGame::ObjectClonePrologue, sizeof(VrGame::ObjectClonePrologue))
        && VrGameMemory::matches(VrGame::CloningProcessConstruct, VrGame::CloningProcessConstructPrologue, sizeof(VrGame::CloningProcessConstructPrologue))
        && VrGameMemory::matches(VrGame::CloningProcessDestruct, VrGame::CloningProcessDestructPrologue, sizeof(VrGame::CloningProcessDestructPrologue));
      static const bool canProps = VrGameMemory::matches(SelfieUpdateProperties, SelfieUpdatePropertiesPrologue, sizeof(SelfieUpdatePropertiesPrologue));
      uintptr_t third = 0, first = 0;
      playerRoots(third, first);
      void* graph = worldGraph();

      if (!canClone || !third || !graph || !readable(reinterpret_cast<void*>(third), 0xAC)) {
        say(str::format("selfie view: your body could not be copied (", !canClone ? "the game's clone is not where expected" : !graph ? "no world to stand in"
          : "no third-person body", ")"));
        return false;
      }

      // Its animation controllers and physics links are not copied: let go of while it is cloned, given back right after (the main thread)
      struct Link { uintptr_t at; uintptr_t value; };
      std::vector<Link> links;
      links.reserve(256);

      vrVisitGameObjects(third, 64, [&] (uintptr_t object, uint32_t) {
        for (uintptr_t offset : { ObjectControllers, uintptr_t(VrGame::ObjectCollision) }) {
          uintptr_t& slot = *reinterpret_cast<uintptr_t*>(object + offset);

          if (slot) {
            links.push_back({ object + offset, slot });
            slot = 0;
          }
        }
      });

      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<InitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = reinterpret_cast<CloneFn>(VrGame::ObjectClone)(reinterpret_cast<void*>(third), process);
      g_vhClones += copy ? 1 : 0;
      reinterpret_cast<FreeFn>(VrGame::CloningProcessDestruct)(process);

      for (const Link& l : links)
        *reinterpret_cast<uintptr_t*>(l.at) = l.value;

      if (!copy) {
        say("selfie view: your body could not be copied (the game's clone gave nothing)");
        return false;
      }

      vrNodeAssign(&s.root, copy);
      s.source = third;
      s.first = first;
      uint32_t meshes = 0;
      pairUp(third, reinterpret_cast<uintptr_t>(copy), 0, meshes);

      if (s.pairs.empty() || s.pairs[0].dst != copy) {
        say("selfie view: your body could not be copied (its parts could not be matched)");
        selfieRelease(nullptr);
        return false;
      }

      // The arms', the trunk's, the head's and the weapon's nodes
      static const char* const Uppers[2] = { "Bip01 L UpperArm", "Bip01 R UpperArm" };
      static const char* const Fores[2]  = { "Bip01 L Forearm", "Bip01 R Forearm" };
      static const char* const Hands[2]  = { "Bip01 L Hand", "Bip01 R Hand" };

      for (size_t i = 0; i < s.pairs.size(); i++) {
        for (uint32_t side = 0; side < 2; side++) {
          if (s.upperAt[side] < 0 && nameIs(s.pairs[i].dst, Uppers[side]))
            s.upperAt[side] = int32_t(i);

          if (s.foreAt[side] < 0 && nameIs(s.pairs[i].dst, Fores[side]))
            s.foreAt[side] = int32_t(i);

          if (s.handAt[side] < 0 && nameIs(s.pairs[i].dst, Hands[side]))
            s.handAt[side] = int32_t(i);
        }

        if (s.pelvisAt < 0 && nameIs(s.pairs[i].dst, "Bip01 Pelvis"))
          s.pelvisAt = int32_t(i);

        if (s.neckAt < 0 && nameIs(s.pairs[i].dst, "Bip01 Neck1"))
          s.neckAt = int32_t(i);

        if (s.headAt < 0 && nameIs(s.pairs[i].dst, "Bip01 Head"))
          s.headAt = int32_t(i);

        if (!s.weapon && nameIs(s.pairs[i].dst, "Weapon")) {
          s.weapon = s.pairs[i].dst;
          vrNodeAssign(&s.weaponSrc, s.pairs[i].src);
        }
      }

      // Seen whole: the faded parts at their full fade, the root shown (the game culls it in first person)
      uint32_t faded = 0;

      for (const SelfiePair& p : s.pairs) {
        void** vt = field<void**>(p.dst, 0);
        using RttiFn = const char* const* (__thiscall*)(void*);

        if (!readable(vt, 3 * sizeof(void*)))
          continue;

        const char* const* rtti = reinterpret_cast<RttiFn>(vt[2])(p.dst);
        const char* label = rtti && readable(rtti, 4) ? *rtti : nullptr;

        if (label && readable(label, 11) && !std::strcmp(label, "BSFadeNode") && readable(p.dst, SelfieFadeCurrent + 4)) {
          field<float>(p.dst, SelfieFadeLast) = 1.0f;
          field<float>(p.dst, SelfieFadeCurrent) = 1.0f;
          faded++;
        }
      }

      setCulled(copy, false);

      if (!hang(copy)) {
        say("selfie view: your body could not be copied (no world to stand in)");
        selfieRelease(nullptr);
        return false;
      }

      lightUp(copy, s.lit);

      if (canProps)
        reinterpret_cast<void (__fastcall*)(void*, void*)>(SelfieUpdateProperties)(copy, nullptr);

      updateNode(copy);
      setCulled(copy, true);   // shown once the frame poses it (vrVisHolstersSelfieFrame)
      s.signature = selfieSignature(third, first);
      s.changedAt = 0;
      s.cell = playerCell();

      if (!again) {
        // Where it stands: SelfieDistance ahead of the body's root along where the head looks (level)
        VrVector3 look = in.toGame ? in.toGame(in.head.position + vrRotate(in.head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f })) - in.toGame(in.head.position)
                                   : VrVector3 { 0.0f, 1.0f, 0.0f };
        look.z = 0.0f;
        s.ahead = unit(look, { 0.0f, 1.0f, 0.0f });
        s.from = field<VrVector3>(reinterpret_cast<void*>(third), VrGame::ObjectWorldTranslation);
        s.yaw = 180.0f;
      }

      double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      double fps = s.frameMs > 0.1 ? 1000.0 / s.frameMs : 0.0;

      if (again) {
        say(str::format("selfie view: your outfit or body changed: copied again (", s.pairs.size(), " parts, ", meshes, " meshes, in ", int(ms * 100.0 + 0.5) / 100.0, " ms)"));
      } else {
        say(str::format("selfie view: on (", s.pairs.size(), " parts copied, ", meshes, " meshes, ", int(value(VisSelfieDistance) + 0.5f), " units in front of you; copied in ",
          int(ms * 100.0 + 0.5) / 100.0, " ms; ", links.size(), " animation or physics links left out of the copy; ", faded, " fade node(s) at full fade; bones found: arms L ",
          (s.upperAt[0] >= 0 && s.foreAt[0] >= 0 && s.handAt[0] >= 0) ? "yes" : "NO", " R ", (s.upperAt[1] >= 0 && s.foreAt[1] >= 0 && s.handAt[1] >= 0) ? "yes" : "NO",
          ", pelvis ", s.pelvisAt >= 0 ? "yes" : "NO", ", neck ", s.neckAt >= 0 ? "yes" : "NO", ", head ", s.headAt >= 0 ? "yes" : "NO", s.lit ? "; lit by the world" : "; NOT lit", "); before it: ", int(fps + 0.5), " frames a second"));
      }

      s.costAt = in.now;
      s.ms = s.most = 0.0;
      s.frames = 0;
      return true;
    }

    float yawOfLevel(const VrVector3& v) {
      return std::atan2(-v.z, v.x) / Deg;
    }

    // How far the hand turned about the vertical since \p was (tracking space, degrees, counter-clockwise from above): along its axis
    // that lies the most level now
    float handTurn(const VrQuaternion& was, const VrQuaternion& now) {
      const VrVector3 axes[3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
      int best = 0;
      float most = -1.0f;

      for (int k = 0; k < 3; k++) {
        VrVector3 a = vrRotate(now, axes[k]);
        float level = a.x * a.x + a.z * a.z;

        if (level > most) {
          most = level;
          best = k;
        }
      }

      VrVector3 a = vrRotate(now, axes[best]), b = vrRotate(was, axes[best]);

      if (most < 0.04f || b.x * b.x + b.z * b.z < 0.04f)
        return 0.0f;

      float d = yawOfLevel(a) - yawOfLevel(b);

      while (d > 180.0f) d -= 360.0f;
      while (d < -180.0f) d += 360.0f;

      return d;
    }

    void selfieLoading(const char* why) {
      SelfieState& s = g_selfie;

      s.upSince[0] = s.upSince[1] = 0;
      s.turning = -1;

      if (!s.root || s.dropLater)
        return;

      // The world may be being taken apart: only hidden now (a flag), let go of once in game again
      setCulled(s.root, true);

      for (SelfieGun& g : s.guns)
        if (g.node)
          setCulled(g.node, true);

      s.dropLater = true;
      s.dropWhy = str::format("a game was loaded (", why, ")");
      say(str::format("selfie view: hidden (", why, "): let go of once in game again"));
    }

    void selfieUpdate(const VrVisHolsterInput& in) {
      SelfieState& s = g_selfie;

      // The frame rate, for the logs
      auto now = std::chrono::steady_clock::now();

      if (s.frameKnown) {
        double ms = std::chrono::duration<double, std::milli>(now - s.frameAt).count();

        if (ms > 0.0 && ms < 500.0)
          s.frameMs = s.frameMs > 0.0 ? s.frameMs + (ms - s.frameMs) * 0.02 : ms;
      }

      s.frameAt = now;
      s.frameKnown = true;

      if (in.loading) {
        selfieLoading("the game state");
        return;
      }

      if (s.dropLater) {
        std::string why = s.dropWhy;
        selfieRelease(why.c_str());
      }

      // 07/12 c: the equipped weapon's model path, for the copy's hand (read here, with the forms)
      {
        uint32_t id = 0;

        if (in.weapon) {
          const FormInfo& fi = formInfo(in.weapon);

          if (fi.valid) {
            id = fi.formId;

            if (id != s.mainFormId)
              s.mainPath = fi.path;
          }
        }

        s.mainFormId = id;
      }

      if (!on(VisSelfie) || in.sceneMenu) {
        if (s.root)
          selfieRelease(!on(VisSelfie) ? "switched off (d3d9.vrVisHolsterSelfie / the VR menu)" : "a game menu opened");

        s.upSince[0] = s.upSince[1] = 0;
        s.turning = -1;
        return;
      }

      // A change of cell, the copy let go of by the world
      if (s.root) {
        if (playerCell() != s.cell)
          selfieRelease("the cell changed");
        else if (!field<void*>(s.root, VrGame::ObjectParent))
          selfieRelease("the world let go of it");
      }

      // The gesture: a hand (open, free) over the head's top for SelfieHold s calls the copy or sends it away; it must come down before it counts again
      bool gestures = in.active;
      float line = in.head.position.y + SelfieHeadTop + value(VisSelfieRaise) / UnitsPerMetre;

      for (uint32_t h = 0; h < 2; h++) {
        bool tracked = gestures && in.tracked[h];
        float y = in.hand[h].position.y;
        bool up = tracked && y > line;
        bool down = !tracked || y < line - SelfieDownBy;

        if (down) {
          s.upSince[h] = 0;
          s.armed[h] = true;

          if (s.turning == int32_t(h)) {
            s.turning = -1;

            if (s.root)
              say(str::format("selfie view: the copy is turned ", int(std::lround(s.yaw - 180.0f)), " degrees (the hand came down; turned ", int(std::lround(s.turnedNow)),
                " degrees by it)"));
          }

          continue;
        }

        if (!up || !s.armed[h] || in.grip[h] || in.busy[h]) {
          if (in.grip[h] || in.busy[h])
            s.upSince[h] = 0;

          continue;
        }

        if (!s.upSince[h])
          s.upSince[h] = std::max<uint64_t>(in.now, 1);

        if (in.now - s.upSince[h] < uint64_t(value(VisSelfieHold) * 1000.0f))
          continue;

        s.upSince[h] = 0;
        s.armed[h] = false;

        if (s.root) {
          selfieRelease(str::format("the ", sideName(int32_t(h)), " hand held up again").c_str());
        } else if (selfieMake(in, false)) {
          s.turning = int32_t(h);
          s.turnWas = in.hand[h].orientation;
          s.turnedNow = 0.0f;
          say(str::format("selfie view: called by the ", sideName(int32_t(h)), " hand (", int(std::lround((y - in.head.position.y - SelfieHeadTop) * UnitsPerMetre)),
            " units over the head's top, held ", value(VisSelfieHold), " s); turn that hand while it is up to turn the copy"));
        }
      }

      // Turning the hand that called it, while it is up
      if (s.root && s.turning >= 0 && in.tracked[s.turning]) {
        float d = handTurn(s.turnWas, in.hand[s.turning].orientation);
        s.turnWas = in.hand[s.turning].orientation;
        s.yaw += d;
        s.turnedNow += d;

        while (s.yaw > 360.0f) s.yaw -= 360.0f;
        while (s.yaw < 0.0f) s.yaw += 360.0f;
      }

      // The outfit or the weapon changed: copied again once its parts stay the same for a second (never while the game swaps them)
      if (s.root) {
        uintptr_t third = 0, first = 0;
        playerRoots(third, first);
        uint32_t sig = selfieSignature(third, first);

        if (sig == s.signature) {
          s.changedAt = 0;
        } else if (!s.changedAt || sig != s.pendingSig) {
          // hidden while they change (vrVisHolstersSelfieFrame), the time counted again from each change
          s.changedAt = std::max<uint64_t>(in.now, 1);
          s.pendingSig = sig;
        } else if (in.now - s.changedAt >= SelfieSettleMs && third) {
          selfieRelease(nullptr);

          if (!selfieMake(in, true))
            selfieRelease("it could not be copied again");
        }
      }
    }

    // A weapon's copy on the copy of the body (made once from the model shown on you)
    SelfieGun* selfieGun(uint32_t formId, uint8_t kind, void* model) {
      SelfieState& s = g_selfie;

      for (SelfieGun& g : s.guns) {
        if (g.formId == formId && g.kind == kind)
          return g.node ? &g : nullptr;
      }

      if (s.guns.size() >= SelfieMaxGuns) {
        auto unused = std::find_if(s.guns.begin(), s.guns.end(), [] (const SelfieGun& g) { return !g.used; });

        if (unused == s.guns.end())
          return nullptr;

        letGo(unused->node, unused->lit);
        s.guns.erase(unused);
      }

      SelfieGun g;
      g.formId = formId;
      g.kind = kind;
      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<InitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = model ? reinterpret_cast<CloneFn>(VrGame::ObjectClone)(model, process) : nullptr;
      g_vhClones += copy ? 1 : 0;
      reinterpret_cast<FreeFn>(VrGame::CloningProcessDestruct)(process);

      if (copy) {
        vrVisitGameObjects(reinterpret_cast<uintptr_t>(copy), 24, [] (uintptr_t object, uint32_t) {
          *reinterpret_cast<uintptr_t*>(object + VrGame::ObjectCollision) = 0;
        });

        vrNodeAssign(&g.node, copy);
        setCulled(copy, false);
        Xform own = field<Xform>(copy, VrGame::ObjectLocalRotation);
        g.ownR = rotationOf(own);
        g.ownP = own.p;
        g.ownS = std::isfinite(own.scale) && own.scale > 0.05f ? own.scale : 1.0f;

        if (hang(copy)) {
          lightUp(copy, g.lit);
        } else {
          vrNodeAssign(&g.node, nullptr);
        }
      }

      const uint8_t* form = formById(formId);
      say(str::format("selfie view: ", kind == SelfieSecond ? "second gun" : kind == SelfieMain ? "the weapon in your hand" : "holstered weapon", " '", form ? formInfo(form).name : hex8(formId), "' ",
        g.node ? "shown on the copy" : "NOT shown on the copy (its model could not be copied)"));
      s.guns.push_back(g);
      return s.guns.back().node ? &s.guns.back() : nullptr;
    }

    // 07/12 c: the copy of the equipped weapon's model for the copy's hand (loaded once by its path; a failure said once, kept)
    SelfieGun* selfieMainGun() {
      SelfieState& s = g_selfie;

      if (!s.mainFormId || s.mainPath.empty())
        return nullptr;

      for (SelfieGun& g : s.guns) {
        if (g.formId == s.mainFormId && g.kind == SelfieMain)
          return g.node ? &g : nullptr;
      }

      std::string path = s.mainPath;
      std::string lower = path;
      std::transform(lower.begin(), lower.end(), lower.begin(), [] (unsigned char c) { return char(std::tolower(c)); });

      if (lower.rfind("meshes\\", 0) != 0)
        path = "Meshes\\" + path;

      void* loader = *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton);
      void* cached = loader ? reinterpret_cast<LoadFn>(VrGame::ModelLoaderLoadFile)(loader, path.c_str(), 0, 1, 0, 0, 0) : nullptr;
      return selfieGun(s.mainFormId, SelfieMain, cached);
    }

    // 07/12 c: whether a node is drawn (it and every parent up not culled, its size not shrunk away), for the log
    const char* selfieShown(void* node) {
      if (!node)
        return "none";

      void* n = node;

      for (uint32_t d = 0; n && d < 64; d++) {
        if (field<uint32_t>(n, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled)
          return n == node ? "HIDDEN (culled)" : "HIDDEN (a parent culled)";

        n = field<void*>(n, VrGame::ObjectParent);
      }

      float sc = worldOf(node).scale;
      return !(sc >= 0.05f) ? "HIDDEN (shrunk)" : "shown";
    }

  }


  void vrVisHolstersSelfieFrame(const VrSelfieHands& hands) {
    SelfieState& s = g_selfie;

    if (!s.root || s.dropLater)
      return;

    auto t0 = std::chrono::steady_clock::now();
    uintptr_t shownRoot = vrBodyShownRoot();
    const char* why = !shownRoot ? "your body is not drawn now (third person, a vehicle, a seat)" : shownRoot != s.source ? "your body is another now" : nullptr;

    if (!why && s.changedAt)
      why = "its parts are changing";

    if (why) {
      setCulled(s.root, true);

      for (SelfieGun& g : s.guns)
        if (g.node)
          setCulled(g.node, true);

      if (s.notShownWhy != why) {
        s.notShownWhy = why;
        say(str::format("selfie view: the copy hidden for now: ", why));
      }

      s.shown = false;
      return;
    }

    if (!s.shown && !s.notShownWhy.empty()) {
      say("selfie view: the copy shown again");
      s.notShownWhy.clear();
    }

    // The pose: each node's local transform as the body has it now (a part shrunk away there, or blown up under a shrunk one as the
    // head under a hat, keeps the copy's own size and place under its parent)
    for (size_t i = 1; i < s.pairs.size(); i++) {
      const SelfiePair& p = s.pairs[i];
      Xform x = field<Xform>(p.src, VrGame::ObjectLocalRotation);

      if (!(x.scale >= 0.05f && x.scale <= 20.0f)) {
        x.scale = p.scale;
        x.p     = p.at;
      }

      field<Xform>(p.dst, VrGame::ObjectLocalRotation) = x;
    }

    if (s.weapon)
      setCulled(s.weapon, !VrWeaponDrawn::weaponOut());

    // Where it stands: the body's root moved to its spot and turned (yaw) about the vertical; it stands on the body's own height
    Xform rw = worldOf(reinterpret_cast<void*>(s.source));
    const VrGameRotation turn = turnZ(s.yaw);
    VrVector3 at = s.from + s.ahead * value(VisSelfieDistance);
    at.z = rw.p.z;
    setWorldUnder(s.root, turn * rotationOf(rw), at, rw.scale);
    setCulled(s.root, false);
    updateNode(s.root);

    // A point of the body's world on the copy's
    auto onCopy = [&] (const VrVector3& p) { return at + turn * (p - rw.p); };

    // 07/12 b (user in the headset: the copy's head hung down, its arms twisted back, "it does not make the real gestures with the hands and
    // arms"; the log: its hands 1550 m from the first-person ones brought onto it = the player's distance from the world's origin): the
    // first-person model's bones read here are in its own drawing space and in the game's own arm pose, and the body's head is never posed
    // (shrunk with the neck, the animation's), so neither is copied. The copy's arms are bent (two bones, as the body's: the elbow's pole down,
    // out and back) so that each hand reaches the hand you hold (VrWeaponHand::bodyHandTarget: where and turned as the layer puts the hand
    // about the controller) brought onto the copy; the head bone turned as the headset (as the body turns it under a hat)
    const VrGameRotation bodyTurn = rotationOf(rw);
    const VrGameRotation copyTurn = turn * bodyTurn;
    const VrVector3 bodyRight = { bodyTurn.m[0][0], bodyTurn.m[1][0], bodyTurn.m[2][0] };
    const VrVector3 bodyFwd   = { bodyTurn.m[0][1], bodyTurn.m[1][1], bodyTurn.m[2][1] };
    const VrVector3 bodyUp    = { bodyTurn.m[0][2], bodyTurn.m[1][2], bodyTurn.m[2][2] };
    auto pairNode = [&] (int32_t at) { return at >= 0 && size_t(at) < s.pairs.size() ? s.pairs[size_t(at)].dst : nullptr; };
    auto aimNode = [&] (uint8_t* node, const VrVector3& from, const VrVector3& to) {
      Xform w = worldOf(node);
      setWorldUnder(node, selfieBetween(from, to) * rotationOf(w), w.p, w.scale);
      updateNode(node);
    };

    const uint64_t sayAt = GetTickCount64();
    const bool sayNow = s.costAt && sayAt - s.costAt >= 10000;
    std::string armText[2], headText = "not turned (the headset's turn not known this frame)", poseText;

    for (uint32_t side = 0; side < 2; side++) {
      uint8_t* upper = pairNode(s.upperAt[side]);
      uint8_t* fore  = pairNode(s.foreAt[side]);
      uint8_t* hand  = pairNode(s.handAt[side]);

      if (!hands.has[side] || !upper || !fore || !hand) {
        armText[side] = hands.has[side] ? "its bones not found" : "no hand held (the animation's arm)";
        continue;
      }

      VrVector3 target = onCopy(hands.hand[side].translate);
      VrVector3 pole   = turn * (VrVector3 { 0.0f, 0.0f, -1.0f } + bodyRight * ((side ? 1.0f : -1.0f) * SelfieElbowOut) - bodyFwd * SelfieElbowBack);
      VrVector3 a = worldOf(upper).p, b = worldOf(fore).p, c = worldOf(hand).p;
      float l1 = vrLength(b - a), l2 = vrLength(c - b);

      if (l1 >= 1.0f && l2 >= 1.0f && std::isfinite(target.x + target.y + target.z)) {
        VrVector3 way = target - a;
        float d = std::clamp(vrLength(way), std::fabs(l1 - l2) + 0.5f, l1 + l2 - 0.05f);
        VrVector3 dir  = unit(way, unit(c - a, VrVector3 { 0.0f, 0.0f, -1.0f }));
        VrVector3 bend = unit(pole - dir * vrDot(pole, dir), unit(b - a - dir * vrDot(b - a, dir), VrVector3 { 0.0f, 1.0f, 0.0f }));
        float cosine = std::clamp((l1 * l1 + d * d - l2 * l2) / (2.0f * l1 * d), -1.0f, 1.0f);
        VrVector3 joint = a + dir * (l1 * cosine) + bend * (l1 * std::sqrt(1.0f - cosine * cosine));
        aimNode(upper, b - a, joint - a);
        VrVector3 b2 = worldOf(fore).p, c2 = worldOf(hand).p;
        aimNode(fore, c2 - b2, (a + dir * d) - b2);
      }

      // the hand turned as yours, turned with the copy
      Xform hw = worldOf(hand);
      setWorldUnder(hand, turn * hands.hand[side].rotate, hw.p, hw.scale);
      updateNode(hand);

      float gap = vrLength(worldOf(hand).p - target) / UnitsPerMetre * 100.0f;

      if (std::isfinite(gap)) {
        s.handGap[side] += gap;
        s.handGapN[side]++;
        s.handGapMost = std::max(s.handGapMost, gap);
      }

      if (sayNow) {
        VrVector3 mine = vrTranspose(bodyTurn) * (hands.hand[side].translate - rw.p);
        VrVector3 its  = vrTranspose(copyTurn) * (worldOf(hand).p - at);
        armText[side] = str::format("yours ", selfieCm(mine), ", the copy's ", selfieCm(its), " (", int(gap + 0.5f), " cm apart)");
      }
    }

    // The head: turned as the headset (world), turned with the copy; it stays where its neck holds it
    if (uint8_t* head = pairNode(s.headAt)) {
      VrGameRotation want;
      VrVector3 look;

      if (vrBodySelfieHead(want, look)) {
        Xform was = worldOf(head);
        setWorldUnder(head, turn * want, was.p, was.scale);
        updateNode(head);

        if (sayNow) {
          VrGameRotation off = vrTranspose(turn * want) * rotationOf(worldOf(head));
          VrGameRotation moved = vrTranspose(rotationOf(was)) * rotationOf(worldOf(head));
          headText = str::format("turned as the headset (", int(selfieAngle(off) + 0.5f), " deg off it; ", int(selfieAngle(moved) + 0.5f),
            " deg from the animation's head; the headset's pitch ", int(std::lround(std::asin(std::clamp(look.z / std::max(vrLength(look), 1e-6f), -1.0f, 1.0f)) / Deg)), " deg)");
        }
      }
    }

    // The log's check of the pose, every 10 s: the pelvis, the neck and the hands from the root, the body's and the copy's (each in its own
    // root's axes, cm: the same numbers when the copy stands as you), the trunk's lean (pelvis to neck, from the root's up)
    if (sayNow) {
      auto rel = [&] (int32_t at, bool copy) -> std::string {
        if (at < 0 || size_t(at) >= s.pairs.size())
          return "-";

        return copy ? selfieCm(vrTranspose(copyTurn) * (worldOf(s.pairs[size_t(at)].dst).p - worldOf(s.root).p))
                    : selfieCm(vrTranspose(bodyTurn) * (worldOf(s.pairs[size_t(at)].src).p - rw.p));
      };
      auto lean = [&] (bool copy) -> std::string {
        if (s.pelvisAt < 0 || s.neckAt < 0)
          return "-";

        void* pelvis = copy ? static_cast<void*>(s.pairs[size_t(s.pelvisAt)].dst) : s.pairs[size_t(s.pelvisAt)].src;
        void* neck   = copy ? static_cast<void*>(s.pairs[size_t(s.neckAt)].dst) : s.pairs[size_t(s.neckAt)].src;
        VrVector3 up = copy ? turn * bodyUp : bodyUp;
        VrVector3 spine = unit(worldOf(neck).p - worldOf(pelvis).p, up);
        return str::format(int(std::lround(std::acos(std::clamp(vrDot(spine, up), -1.0f, 1.0f)) / Deg)), " deg");
      };
      poseText = str::format("selfie view: pose check (cm from the root, x right y ahead z up): pelvis body ", rel(s.pelvisAt, false), " copy ", rel(s.pelvisAt, true),
        "; neck body ", rel(s.neckAt, false), " copy ", rel(s.neckAt, true), "; trunk's lean body ", lean(false), " copy ", lean(true),
        "; hand L ", armText[0], "; hand R ", armText[1], "; head ", headText);
    }

    // The weapons shown on you, on the copy too
    for (SelfieGun& g : s.guns)
      g.used = false;

    {
      std::lock_guard<std::mutex> lock(g_mutex);

      for (const Shown& sh : g_shown) {
        const Model* m = nullptr;

        for (const Model& mm : g_models)
          if (mm.formId == sh.formId)
            m = &mm;

        if (!m || m->failed || !m->node || !m->measured)
          continue;

        SelfieGun* g = selfieGun(sh.formId, SelfieHolstered, m->node);

        if (!g)
          continue;

        VrVector3 bm = m->barrel, tm = m->top, sm = cross(bm, tm);
        const float bmv[3] = { bm.x, bm.y, bm.z }, tmv[3] = { tm.x, tm.y, tm.z }, smv[3] = { sm.x, sm.y, sm.z };
        VrVector3 col[3];

        for (int c = 0; c < 3; c++)
          col[c] = sh.b * bmv[c] + sh.t * tmv[c] + sh.s * smv[c];

        VrGameRotation w;

        for (int r = 0; r < 3; r++) {
          for (int c = 0; c < 3; c++) {
            const float cv[3] = { col[c].x, col[c].y, col[c].z };
            w.m[r][c] = cv[r];
          }
        }

        VrVector3 origin = sh.grip - (col[0] * m->grip.x + col[1] * m->grip.y + col[2] * m->grip.z) * sh.scale;
        setWorldUnder(g->node, turn * w, onCopy(origin), sh.scale);
        setCulled(g->node, false);
        updateNode(g->node);
        g->used = true;
      }
    }

    // A point of yours in your hand's axes / one of the copy's in its hand's (cm, x y z of the hand bone): the same numbers when it holds as you
    auto inHand = [&] (uint32_t h, const VrVector3& p, bool copy) -> std::string {
      if (copy) {
        uint8_t* hn = pairNode(s.handAt[h]);

        if (!hn)
          return "-";

        Xform hw = worldOf(hn);
        return selfieCm(vrTranspose(rotationOf(hw)) * (p - hw.p));
      }

      return hands.has[h] ? selfieCm(vrTranspose(hands.hand[h].rotate) * (p - hands.hand[h].translate)) : std::string("-");
    };
    std::string gunText = " | weapons:";

    void* offModel = nullptr;
    uint32_t offForm = 0, offHand = 0;
    VrGameRotation offRot;
    VrVector3 offAt;

    if (vrOffhandSelfieModel(offModel, offForm, offRot, offAt, offHand) && offForm && offHand < 2) {
      SelfieGun* g = selfieGun(offForm, SelfieSecond, offModel);

      if (g) {
        setWorldUnder(g->node, turn * offRot, onCopy(offAt), 1.0f);
        setCulled(g->node, false);
        updateNode(g->node);
        g->used = true;
      }

      if (sayNow)
        gunText += str::format(" second gun (", offHand ? "R" : "L", " hand) yours ", inHand(offHand, offAt, false), ", the copy's ",
          g ? inHand(offHand, worldOf(g->node).p, true) : std::string("-"), " ", g ? selfieShown(g->node) : "NOT made", ";");
    } else if (sayNow) {
      gunText += " no second gun;";
    }

    // 07/12 c (user: "the selfie does not show me holding the second gun"; his print: one gun on the copy, the other hand empty): the weapon in your hand
    // on the copy is a copy of its model put where you see it in your hand (VrWeaponHand::selfieWeapon) brought onto the copy, held as you hold it;
    // the body's own copied "Weapon" node (the game's third-person gun, in the animation's grip, its model as the game left it when copied) hidden then
    bool mainPlaced = false;
    SelfieGun* mainGun = nullptr;

    if (hands.weaponHas && hands.weaponHand < 2 && VrWeaponDrawn::weaponOut()) {
      mainGun = selfieMainGun();

      if (mainGun) {
        VrGameRotation w = turn * hands.weapon.rotate;
        float sc = hands.weaponScale;
        setWorldUnder(mainGun->node, w * mainGun->ownR, onCopy(hands.weapon.translate) + w * (mainGun->ownP * sc), sc * mainGun->ownS);
        setCulled(mainGun->node, false);
        updateNode(mainGun->node);
        mainGun->used = true;
        mainPlaced = true;
      }
    }

    if (s.weapon && mainPlaced)
      setCulled(s.weapon, true);

    if (sayNow) {
      if (hands.weaponHas && hands.weaponHand < 2) {
        uint32_t h = hands.weaponHand;
        VrVector3 yours = hands.weapon.translate + hands.weapon.rotate * ((mainGun ? mainGun->ownP : VrVector3 { }) * hands.weaponScale);
        gunText += str::format(" in your hand (", h ? "R" : "L", ") yours ", inHand(h, yours, false), ", the copy's ",
          mainGun ? inHand(h, worldOf(mainGun->node).p, true) : std::string("-"), " ", mainGun ? selfieShown(mainGun->node) : (s.mainPath.empty() ? "NOT made (no model path)" : "NOT made"), ";");
      } else {
        gunText += str::format(" none in your hand seen (", VrWeaponDrawn::weaponOut() ? "out" : "not out", ");");
      }

      // the body's own copied "Weapon" node: what it holds and whether it was drawn
      if (s.weapon) {
        const uint32_t* list = field<const uint32_t*>(s.weapon, VrGame::NodeChildren);
        uint32_t count = std::min<uint32_t>(field<uint16_t>(s.weapon, VrGame::NodeChildCount), 64u), parts = 0, culled = 0;

        for (uint32_t i = 0; list && i < count; i++) {
          if (!list[i])
            continue;

          parts++;
          culled += (field<uint32_t>(reinterpret_cast<void*>(uintptr_t(list[i])), VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled) ? 1 : 0;
        }

        gunText += str::format(" the body's copied Weapon node ", mainPlaced ? "hidden (ours shown)" : selfieShown(s.weapon), " with ", parts, " part(s) under it, ", culled, " of them culled");
      } else {
        gunText += " the body's copied Weapon node: none";
      }
    }

    for (SelfieGun& g : s.guns)
      if (g.node && !g.used)
        setCulled(g.node, true);

    s.shown = true;

    if (sayNow && !poseText.empty())
      say(poseText + gunText);

    // The cost, every 10 s while it is on
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    s.ms += ms;
    s.most = std::max(s.most, ms);
    s.frames++;
    uint64_t now = GetTickCount64();

    if (!s.costAt)
      s.costAt = now;

    if (now - s.costAt >= 10000 && s.frames) {
      double fps = s.frameMs > 0.1 ? 1000.0 / s.frameMs : 0.0;
      auto gapText = [&] (uint32_t side) {
        return s.handGapN[side] ? str::format(int(s.handGap[side] / float(s.handGapN[side]) + 0.5f), " cm") : std::string("-");
      };
      uint32_t guns = 0;

      for (const SelfieGun& g : s.guns)
        guns += g.used ? 1 : 0;

      say(str::format("selfie view: cost in 10 s: ", int(s.ms / s.frames * 1000.0 + 0.5) / 1000.0, " ms a frame (most ", int(s.most * 1000.0 + 0.5) / 1000.0, " ms) for ",
        s.pairs.size(), " parts and ", guns, " weapon(s); ", int(fps + 0.5), " frames a second; turned ", int(std::lround(s.yaw - 180.0f)),
        " degrees; the copy's hands from the hands you hold brought onto it L ", gapText(0), " R ", gapText(1), " (most ", int(s.handGapMost + 0.5f), " cm; '-' = no hand held)"));
      s.costAt = now;
      s.ms = s.most = 0.0;
      s.frames = 0;
      s.handGap[0] = s.handGap[1] = 0.0f;
      s.handGapN[0] = s.handGapN[1] = 0;
      s.handGapMost = 0.0f;
    }
  }


  // 07/12 (perf0712b, d3d9.vrGrowthOurs; the panel: free memory -303 MB / 10 min): our copies alive now, for the 'VR: Growth' line: holster models
  // kept (a node each), the selfie's body copy (0/1) and its guns, and the session's clones made (each released copy goes to the node graveyard)
  void vrVisHolstersLiveCounts(uint32_t& models, uint32_t& selfie, uint32_t& selfieGuns, uint32_t& clonesMade) {
    std::lock_guard<std::mutex> lock(g_mutex);
    models = 0;

    for (const Model& m : g_models)
      models += m.node ? 1 : 0;

    selfie = g_selfie.root ? 1 : 0;
    selfieGuns = 0;

    for (const SelfieGun& g : g_selfie.guns)
      selfieGuns += g.node ? 1 : 0;

    clonesMade = g_vhClones;
  }


  // 07/12 (armasolta0712): a arma solta que voltou ao coldre some no quadro em que a última atualização a mostra no corpo
  bool vrVisHolsterShowsForm(uint32_t formId) {
    std::lock_guard<std::mutex> lock(g_mutex);

    for (const Shown& sh : g_shown) {
      if (formId && sh.formId == formId)
        return true;
    }

    return false;
  }

}
