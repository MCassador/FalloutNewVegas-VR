#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_settings.h"
#include "vr_game_ini.h"
#include "vr_game_memory.h"
#include "vr_game_state.h"

// 05/12: see the header. The MODWVR profile's values are MODWVR 1.2's (its table at 0x10c83eec in its plugin, read in
// fnv-re\modwvr-imagem-desempenho.md section 4): only what it forces, nothing invented.

namespace dxvk {

  int32_t vrOptionsModwvrGameChoice(uint32_t item);   // vr_options_menu.cpp (-1 = not chosen in the menu)

  namespace {

    enum class Kind : uint8_t { Byte, Int, Float, Table };

    struct Slot {
      VrGameSetting setting;
      uintptr_t     at;            // the Setting object (Kind::Table: unused)
      const char*   name;          // its name before ':' (the INI key)
      Kind          kind;
      uint16_t      tableMask;     // Kind::Table: the fade table's indices
      bool          live;          // the game proven to read it while it runs (else: certain from the next start)
    };

    constexpr uintptr_t FadeTable = 0x011AD7B8;   // float[11]: 0, 1, 4, 5, 8, 10 objects, 2 items, 3 actors

    // Names checked in the running game's image (fnv-re\FalloutNV.mem, 05/12): each holds "name:section" at +8
    constexpr Slot Slots[] = {
      { VrGameSetting::DrawShadows,         0x011C74D4, "bDrawShadows",                    Kind::Byte,  0, false },
      { VrGameSetting::ShadowMapResolution, 0x011C7520, "iShadowMapResolution",            Kind::Int,   0, false },
      { VrGameSetting::ShadowFilter,        0x011C76CC, "iShadowFilter",                   Kind::Int,   0, false },
      // live (06/12 round 15, fnv-decomp Main::DrawWorld_UpdateOffscreenBuffers @0x00871290 reads them each frame as the actors' shadow count)
      { VrGameSetting::ActorShadowsInt,     0x011C72D8, "iActorShadowCountInt",            Kind::Int,   0, true  },
      { VrGameSetting::ActorShadowsExt,     0x011C72E4, "iActorShadowCountExt",            Kind::Int,   0, true  },
      // live: the console's ToggleWaterSystem reflect flips it (vr_ride_comfort.cpp, the vehicle mode's level 3 since 04/12)
      { VrGameSetting::WaterReflections,    0x011C7B6C, "bUseWaterReflections",            Kind::Byte,  0, true  },
      { VrGameSetting::WaterReflectWidth,   0x011C7784, "iWaterReflectWidth",              Kind::Int,   0, false },
      { VrGameSetting::WaterReflectHeight,  0x011C7680, "iWaterReflectHeight",             Kind::Int,   0, false },
      { VrGameSetting::WaterReflectionBlur, 0x011C7C48, "bUseWaterReflectionBlur",         Kind::Byte,  0, false },
      { VrGameSetting::WaterHighDetail,     0x011C7C00, "bForceHighDetailReflections",     Kind::Byte,  0, false },
      { VrGameSetting::WaterSilhouette,     0x011C7A90, "bAutoWaterSilhouetteReflections", Kind::Byte,  0, false },
      { VrGameSetting::WaterDisplacements,  0x011C7AC4, "bUseWaterDisplacements",          Kind::Byte,  0, false },
      { VrGameSetting::WaterDepth,          0x011C7BBC, "bUseWaterDepth",                  Kind::Byte,  0, false },
      { VrGameSetting::MaxDecals,           0x011C5890, "iMaxDecalsPerFrame",              Kind::Int,   0, false },
      { VrGameSetting::LodObjects,          0x011C3D78, "fLODFadeOutMultObjects",          Kind::Float, 0, false },
      { VrGameSetting::LodActors,           0x011C3EC0, "fLODFadeOutMultActors",           Kind::Float, 0, false },
      { VrGameSetting::LodItems,            0x011C3D0C, "fLODFadeOutMultItems",            Kind::Float, 0, false },
      // live: BSFadeNode::OnVisible reads the table every frame (vr_ride_comfort.cpp)
      { VrGameSetting::FadeObjects,         0,          "fade table: objects",             Kind::Table, (1u << 0) | (1u << 1) | (1u << 4) | (1u << 5) | (1u << 8) | (1u << 10), true },
      { VrGameSetting::FadeItems,           0,          "fade table: items",               Kind::Table, 1u << 2, true },
      { VrGameSetting::FadeActors,          0,          "fade table: actors",              Kind::Table, 1u << 3, true },
      // live: TESTerrainLODManager::UpdateGrass reads it each update (vr_ride_comfort.cpp)
      { VrGameSetting::GrassFade,           0x011CA450, "fGrassStartFadeDistance",         Kind::Float, 0, true  },
      { VrGameSetting::SpecularFade,        0x011C7598, "fSpecularLODStartFade",           Kind::Float, 0, false },
      { VrGameSetting::LightFade,           0x011C7740, "fLightLODStartFade",              Kind::Float, 0, false },
      { VrGameSetting::ShadowFade,          0x011C7568, "fShadowLODStartFade",             Kind::Float, 0, false },
      { VrGameSetting::TreeLoad,            0x011D8788, "fTreeLoadDistance",               Kind::Float, 0, false },
      { VrGameSetting::BlockLoad,           0x011D8724, "fBlockLoadDistanceLow",           Kind::Float, 0, false },
      { VrGameSetting::SplitMult,           0x011D86E0, "fSplitDistanceMult",              Kind::Float, 0, false },
      // live: MODWVR writes it while the game runs (its fn 0x10497af0); IOManager reads the object each frame
      { VrGameSetting::PostProcessMs,       0x01202DA8, "iPostProcessMilliseconds",        Kind::Int,   0, true  },
      // 10/12 (iniparity1012): checked by name in fnv-re\FalloutNV.mem (fBlockLoadDistance:TerrainManager, the Renderer collection's vtable 0x010184FC)
      { VrGameSetting::BlockLoadHigh,       0x011D877C, "fBlockLoadDistance",              Kind::Float, 0, false },
    };

    constexpr uint32_t SlotCount = uint32_t(VrGameSetting::Count);
    constexpr uint32_t Owners    = uint32_t(VrGameSettingsOwner::Count);
    static_assert(sizeof(Slots) / sizeof(Slots[0]) == SlotCount, "one slot per setting");

    struct Ask {
      bool  hasValue  = false, hasFactor = false;
      float value     = 0.0f,  factor    = 1.0f;
    };

    struct State {
      bool  checked = false, found = false;
      bool  held = false;
      float base[11] = { }, written[11] = { };   // Kind::Table: per index; else [0]
      Ask   asks[Owners];
    };

    State g_slots[SlotCount];
    bool  g_tableOk = false, g_tableChecked = false;

    const Slot& slotOf(VrGameSetting s) { return Slots[uint32_t(s)]; }
    State& stateOf(VrGameSetting s) { return g_slots[uint32_t(s)]; }
    float* table() { return reinterpret_cast<float*>(FadeTable); }

    bool named(uintptr_t at, const char* name) {
      if (!VrGameMemory::readable(at, 12))
        return false;

      const char* text = *reinterpret_cast<const char* const*>(at + 8);
      size_t n = std::strlen(name);

      if (!text || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(text), n + 1))
        return false;

      return !std::strncmp(text, name, n) && (text[n] == ':' || text[n] == 0);
    }

    float settingValue(const Slot& s) {
      switch (s.kind) {
        case Kind::Byte:  return float(*reinterpret_cast<const uint8_t*>(s.at + 4));
        case Kind::Int:   return float(*reinterpret_cast<const int32_t*>(s.at + 4));
        case Kind::Float: return *reinterpret_cast<const float*>(s.at + 4);
        default:          return 0.0f;
      }
    }

    void settingWrite(const Slot& s, float v) {
      switch (s.kind) {
        case Kind::Byte:  *reinterpret_cast<uint8_t*>(s.at + 4) = v != 0.0f ? 1 : 0; break;
        case Kind::Int:   *reinterpret_cast<int32_t*>(s.at + 4) = int32_t(std::lround(v)); break;
        case Kind::Float: *reinterpret_cast<float*>(s.at + 4) = v; break;
        default: break;
      }
    }

    bool same(float a, float b) {
      return std::fabs(a - b) <= 0.001f * std::max(1.0f, std::max(std::fabs(a), std::fabs(b)));
    }

    std::string show(const Slot& s, float v) {
      if (s.kind == Kind::Byte)
        return v != 0.0f ? "on" : "off";

      if (s.kind == Kind::Int)
        return std::to_string(std::lround(v));

      return str::format(v);
    }

    void checkTable() {
      if (g_tableChecked)
        return;

      g_tableChecked = true;
      const Slot& objects = slotOf(VrGameSetting::LodObjects);
      const Slot& items   = slotOf(VrGameSetting::LodItems);
      // the table must hold the settings' values (else it is not the table BSFadeNode reads; as the vehicle mode checked it, 04/12)
      g_tableOk = named(objects.at, objects.name) && named(items.at, items.name) && VrGameMemory::readable(FadeTable, 11 * sizeof(float))
               && table()[0] > 0.0f && same(table()[0], settingValue(objects)) && same(table()[2], settingValue(items));
      Logger::info(str::format("VR: Game settings: the LOD fade table ", g_tableOk
        ? str::format("found (objects ", table()[0], ", items ", table()[2], ", actors ", table()[3], ")")
        : std::string("NOT USED (it does not hold the settings' values)")));
    }

    bool check(VrGameSetting setting) {
      State& st = stateOf(setting);

      if (st.checked)
        return st.found;

      st.checked = true;
      const Slot& s = slotOf(setting);

      if (s.kind == Kind::Table) {
        checkTable();
        st.found = g_tableOk;
      } else {
        st.found = named(s.at, s.name);
      }

      if (!st.found) {
        char at[16];
        std::snprintf(at, sizeof(at), "%08X", unsigned(s.at));
        Logger::warn(str::format("VR: Game settings: ", s.name, " NOT FOUND at ", at, ": never written"));
      }

      return st.found;
    }

    // The game's own value when first asked: what its INI files said if vr_game_ini.cpp answered the key at start, else what it holds
    void takeBase(const Slot& s, State& st) {
      if (s.kind == Kind::Table) {
        for (uint32_t i = 0; i < 11; i++)
          st.base[i] = table()[i];

        return;
      }

      st.base[0] = settingValue(s);

      if (const char* file = vrGameIniFileValue(s.name)) {
        float v = float(std::atof(file));

        if (!same(v, st.base[0]))
          Logger::info(str::format("VR: Game settings: ", s.name, " holds ", show(s, st.base[0]), " (answered at start); the INI files' own ",
            show(s, v), " is what goes back"));

        st.base[0] = v;
      }
    }

    float wanted(const Slot& s, const State& st, float base) {
      float value = base;
      bool  has   = false;

      for (uint32_t o = 0; o < Owners; o++) {
        const Ask& a = st.asks[o];

        if (!a.hasValue)
          continue;

        // an on/off setting: any "off" wins; else the later owner (the profile) over the earlier one
        value = (s.kind == Kind::Byte && has) ? std::min(value, a.value) : a.value;
        has = true;
      }

      for (uint32_t o = 0; o < Owners; o++) {
        if (st.asks[o].hasFactor)
          value *= st.asks[o].factor;
      }

      return value;
    }

    bool asked(const State& st) {
      for (const Ask& a : st.asks) {
        if (a.hasValue || a.hasFactor)
          return true;
      }

      return false;
    }

  }


  bool vrGameSettingFound(VrGameSetting setting) {
    return setting < VrGameSetting::Count && check(setting);
  }


  float vrGameSettingNow(VrGameSetting setting) {
    if (!vrGameSettingFound(setting))
      return 0.0f;

    const Slot& s = slotOf(setting);
    return s.kind == Kind::Table ? table()[__builtin_ctz(s.tableMask)] : settingValue(s);
  }


  void vrGameSettingsAskValue(VrGameSettingsOwner owner, VrGameSetting setting, float value) {
    Ask& a = stateOf(setting).asks[uint32_t(owner)];
    a.hasValue = true;
    a.value    = value;
  }


  void vrGameSettingsAskFactor(VrGameSettingsOwner owner, VrGameSetting setting, float factor) {
    Ask& a = stateOf(setting).asks[uint32_t(owner)];
    a.hasFactor = true;
    a.factor    = factor;
  }


  void vrGameSettingsDrop(VrGameSettingsOwner owner, VrGameSetting setting) {
    stateOf(setting).asks[uint32_t(owner)] = Ask();
  }


  void vrGameSettingsDropAll(VrGameSettingsOwner owner) {
    for (uint32_t i = 0; i < SlotCount; i++)
      g_slots[i].asks[uint32_t(owner)] = Ask();
  }


  std::string vrGameSettingsCommit(const char* who, bool quiet) {
    std::string what;
    uint32_t changed = 0;

    for (uint32_t i = 0; i < SlotCount; i++) {
      VrGameSetting setting = VrGameSetting(i);
      State& st = g_slots[i];
      const Slot& s = Slots[i];
      bool want = asked(st);

      if (!want && !st.held)
        continue;

      if (!check(setting))
        continue;

      uint32_t last = s.kind == Kind::Table ? 10 : 0;
      bool baseTaken = false;

      for (uint32_t k = 0; k <= last; k++) {
        if (s.kind == Kind::Table && !(s.tableMask & (1u << k)))
          continue;

        float current = s.kind == Kind::Table ? table()[k] : settingValue(s);
        std::string label = s.kind == Kind::Table ? str::format(s.name, "[", k, "]") : std::string(s.name);

        if (want) {
          if (!st.held) {
            if (!baseTaken)
              takeBase(s, st);   // (the table: every index at once)

            baseTaken = true;
          } else if (!same(current, st.written[k])) {
            // the game (its options menu) set another value meanwhile: that one is its own now
            if (!quiet)
              Logger::info(str::format("VR: Game settings: ", label, " set to ", show(s, current), " by the game while held: its own value now (", who, ")"));

            st.base[s.kind == Kind::Table ? k : 0] = current;
          }

          float target = wanted(s, st, st.base[s.kind == Kind::Table ? k : 0]);

          if (!same(current, target)) {
            if (s.kind == Kind::Table)
              table()[k] = target;
            else
              settingWrite(s, target);

            changed++;
            what += str::format(what.empty() ? "" : ", ", label, " ", show(s, current), " -> ", show(s, target));

            if (!quiet)
              Logger::info(str::format("VR: Game settings: ", label, " ", show(s, current), " -> ", show(s, target), " (", who,
                s.live ? ")" : "; certain only from the next start of the game)"));
          }

          st.written[k] = target;
        } else {
          float base = st.base[s.kind == Kind::Table ? k : 0];

          if (same(current, st.written[k])) {
            if (!same(current, base)) {
              if (s.kind == Kind::Table)
                table()[k] = base;
              else
                settingWrite(s, base);

              changed++;
              what += str::format(what.empty() ? "" : ", ", label, " ", show(s, current), " -> ", show(s, base), " (its own)");

              if (!quiet)
                Logger::info(str::format("VR: Game settings: ", label, " put back ", show(s, current), " -> ", show(s, base), " (its own; ", who, ")"));
            }
          } else if (!quiet) {
            Logger::info(str::format("VR: Game settings: ", label, " holds ", show(s, current), " set by the game meanwhile: left as it is (", who, ")"));
          }
        }
      }

      st.held = want;
    }

    if (quiet && changed)
      Logger::info(str::format("VR: Game settings: ", changed, " values changed (", who, ")"));

    return what;
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // The MODWVR profile
  namespace {

    struct ItemValue { VrGameSetting setting; float value; };

    // MODWVR 1.2's values (its table 0x10c83eec); bUseWaterRefractions (it sets 1) and the rest of its table (MSAA, HDR, bloom...) left out
    constexpr ItemValue ShadowValues[] = {
      { VrGameSetting::DrawShadows, 0.0f }, { VrGameSetting::ShadowMapResolution, 256.0f }, { VrGameSetting::ShadowFilter, 0.0f },
      { VrGameSetting::ActorShadowsInt, 0.0f }, { VrGameSetting::ActorShadowsExt, 0.0f },
    };
    constexpr ItemValue WaterValues[] = {
      { VrGameSetting::WaterReflections, 0.0f }, { VrGameSetting::WaterReflectWidth, 256.0f }, { VrGameSetting::WaterReflectHeight, 256.0f },
      { VrGameSetting::WaterReflectionBlur, 1.0f }, { VrGameSetting::WaterHighDetail, 0.0f }, { VrGameSetting::WaterSilhouette, 0.0f },
      { VrGameSetting::WaterDisplacements, 0.0f }, { VrGameSetting::WaterDepth, 0.0f },
    };
    constexpr ItemValue DecalValues[] = { { VrGameSetting::MaxDecals, 10.0f } };
    constexpr ItemValue LodValues[] = {
      { VrGameSetting::LodObjects, 15.0f }, { VrGameSetting::LodActors, 15.0f }, { VrGameSetting::LodItems, 15.0f },
      { VrGameSetting::FadeObjects, 15.0f }, { VrGameSetting::FadeItems, 15.0f }, { VrGameSetting::FadeActors, 15.0f },
      { VrGameSetting::GrassFade, 11200.0f }, { VrGameSetting::SpecularFade, 1500.0f }, { VrGameSetting::LightFade, 3500.0f },
      { VrGameSetting::ShadowFade, 1000.0f }, { VrGameSetting::TreeLoad, 40000.0f }, { VrGameSetting::BlockLoad, 50000.0f },
      { VrGameSetting::SplitMult, 1.5f },
    };
    constexpr ItemValue PostValues[] = { { VrGameSetting::PostProcessMs, 1.0f } };

    struct Item { const char* name; const char* key; const ItemValue* values; uint32_t count; };

    constexpr Item Items[] = {
      { "shadows",          "d3d9.vrModwvrShadows",     ShadowValues, uint32_t(std::size(ShadowValues)) },
      { "water reflections","d3d9.vrModwvrWater",       WaterValues,  uint32_t(std::size(WaterValues)) },
      { "decals",           "d3d9.vrModwvrDecals",      DecalValues,  uint32_t(std::size(DecalValues)) },
      { "LOD distances",    "d3d9.vrModwvrLodFades",    LodValues,    uint32_t(std::size(LodValues)) },
      { "loading 1 ms",     "d3d9.vrModwvrPostProcess", PostValues,   uint32_t(std::size(PostValues)) },
    };

    // 10/12 (iniparity1012): d3d9.vrModwvrIniParity's keys of the Renderer collection (FalloutPrefs.ini: the game's options menu writes it from
    // these objects), MODWVR's values in the dump of 10/12 (comparacao-vehicle.txt); its other keys are INI-collection ones (Fallout.ini,
    // never written back), answered at the read only (vr_game_ini.cpp) and by vr_decals.cpp
    constexpr ItemValue ParityValues[] = {
      { VrGameSetting::ShadowMapResolution, 256.0f }, { VrGameSetting::ShadowFilter, 0.0f },
      { VrGameSetting::LodObjects, 15.0f }, { VrGameSetting::LodActors, 15.0f },
      { VrGameSetting::TreeLoad, 40000.0f }, { VrGameSetting::BlockLoad, 50000.0f }, { VrGameSetting::BlockLoadHigh, 75000.0f },
    };
    bool g_parityApplied = false;

    constexpr uint32_t ItemCount = uint32_t(VrModwvrGameItem::Count);

    bool  g_conf[ItemCount]    = { };
    bool  g_applied[ItemCount] = { };
    bool  g_holding = false, g_loggedStart = false;

    void askItem(uint32_t i, bool on) {
      for (uint32_t k = 0; k < Items[i].count; k++) {
        if (on)
          vrGameSettingsAskValue(VrGameSettingsOwner::ModwvrProfile, Items[i].values[k].setting, Items[i].values[k].value);
        else
          vrGameSettingsDrop(VrGameSettingsOwner::ModwvrProfile, Items[i].values[k].setting);
      }
    }

  }


  void vrModwvrGameConfigure(const bool items[uint32_t(VrModwvrGameItem::Count)]) {
    std::string text;

    for (uint32_t i = 0; i < ItemCount; i++) {
      g_conf[i] = items[i];
      int32_t menu = vrOptionsModwvrGameChoice(i);
      text += str::format(i ? "; " : "", Items[i].name, " ", vrModwvrGameItemOn(VrModwvrGameItem(i)) ? "ON" : "off",
        menu >= 0 ? " (the VR menu)" : str::format(" (", Items[i].key, ")"));
    }

    Logger::info(str::format("VR: MODWVR game profile (each item alone; MODWVR 1.2's values; held in play and with the Pip-Boy, put back",
      " in menus and loads): ", text));
  }


  bool vrModwvrGameItemOn(VrModwvrGameItem item) {
    uint32_t i = uint32_t(item);

    if (i >= ItemCount)
      return false;

    int32_t menu = vrOptionsModwvrGameChoice(i);
    return menu >= 0 ? menu != 0 : g_conf[i];
  }


  void vrModwvrGameChanged(VrModwvrGameItem item, bool on, const char* who) {
    uint32_t i = uint32_t(item);

    if (i >= ItemCount)
      return;

    Logger::info(str::format("VR: MODWVR game profile: ", Items[i].name, " ", on ? "ON" : "off", " (", who, ")",
      on ? "; the parts the game reads only at start are certain from the next start" : "; its settings go back to the game's own values now"));
    // applied at the next frame by vrModwvrGameFrame (the game state known there)
  }


  // 06/12 round 15 (perf-0512): the VR menu's 'Sombras de personagens' (0 the game's, 1 12, 2 8, 3 4, 4 2, 5 none), applied live, never above
  // the game's own value; the game's shadow settings said once
  int32_t vrOptionsActorShadows();   // vr_options_menu.cpp

  // 06/12 round 16 (perf-0512): the game draws no actor shadows (bDrawShadows 0, or both actor counts 0): the row has nothing to lower
  bool vrGameShadowsOff() {
    State& ext = g_slots[uint32_t(VrGameSetting::ActorShadowsExt)];
    State& in  = g_slots[uint32_t(VrGameSetting::ActorShadowsInt)];
    float baseExt = ext.held ? ext.base[0] : vrGameSettingNow(VrGameSetting::ActorShadowsExt);
    float baseInt = in.held ? in.base[0] : vrGameSettingNow(VrGameSetting::ActorShadowsInt);
    return vrGameSettingFound(VrGameSetting::DrawShadows) && (vrGameSettingNow(VrGameSetting::DrawShadows) == 0.0f || (baseExt <= 0.0f && baseInt <= 0.0f));
  }


  void vrActorShadowsFrame() {
    static bool said = false;
    static int32_t applied = 0;

    if (!said && check(VrGameSetting::ActorShadowsExt)) {
      said = true;
      Logger::info(str::format("VR: Shadows: the game's settings: bDrawShadows ", vrGameSettingNow(VrGameSetting::DrawShadows), ", iShadowMapResolution ",
        vrGameSettingNow(VrGameSetting::ShadowMapResolution), ", iShadowFilter ", vrGameSettingNow(VrGameSetting::ShadowFilter), ", iActorShadowCountInt ",
        vrGameSettingNow(VrGameSetting::ActorShadowsInt), ", iActorShadowCountExt ", vrGameSettingNow(VrGameSetting::ActorShadowsExt), ", fShadowLODStartFade ",
        vrGameSettingNow(VrGameSetting::ShadowFade),
        vrGameShadowsOff() ? " - the game's shadows are OFF: the VR menu's 'Sombras de personagens' has no effect in this configuration"
                           : " (the actors' shadow count is read each frame: the VR menu's 'Sombras de personagens' lowers it live)"));
    }

    int32_t choice = std::clamp(vrOptionsActorShadows(), 0, 5);

    if (choice == applied)
      return;

    applied = choice;
    static const float Counts[6] = { -1.0f, 12.0f, 8.0f, 4.0f, 2.0f, 0.0f };

    if (choice == 0) {
      vrGameSettingsDrop(VrGameSettingsOwner::ShadowRow, VrGameSetting::ActorShadowsExt);
      vrGameSettingsDrop(VrGameSettingsOwner::ShadowRow, VrGameSetting::ActorShadowsInt);
    } else {
      // never above the game's own (its shadow-map pool is made at start for that many)
      State& ext = g_slots[uint32_t(VrGameSetting::ActorShadowsExt)];
      State& in  = g_slots[uint32_t(VrGameSetting::ActorShadowsInt)];
      float baseExt = ext.held ? ext.base[0] : vrGameSettingNow(VrGameSetting::ActorShadowsExt);
      float baseInt = in.held ? in.base[0] : vrGameSettingNow(VrGameSetting::ActorShadowsInt);
      vrGameSettingsAskValue(VrGameSettingsOwner::ShadowRow, VrGameSetting::ActorShadowsExt, std::min(Counts[choice], baseExt));
      vrGameSettingsAskValue(VrGameSettingsOwner::ShadowRow, VrGameSetting::ActorShadowsInt, std::min(Counts[choice], baseInt));
    }

    std::string what = vrGameSettingsCommit("the VR menu's 'Sombras de personagens'");
    Logger::info(str::format("VR: Shadows: actors' shadows ", choice == 0 ? std::string("the game's own") : str::format("at most ", Counts[choice]), ": ", what));
  }


  void vrModwvrGameFrame(VrGameStateKind state, float dt) {
    (void) dt;
    vrActorShadowsFrame();   // 06/12 round 15 (perf-0512)
    bool hold = state == VrGameStateKind::InGame || state == VrGameStateKind::PipBoy;
    bool any = false, changed = false, onlyHolding = hold != g_holding;

    // 10/12 (iniparity1012): the parity key's Renderer values, held in play and with the Pip-Boy, put back in menus and loads (as the items)
    {
      bool parityWant = hold && vrGameIniParityOn(0);
      any = vrGameIniParityOn(0);

      if (parityWant != g_parityApplied) {
        for (const ItemValue& v : ParityValues) {
          if (parityWant)
            vrGameSettingsAskValue(VrGameSettingsOwner::ModwvrParity, v.setting, v.value);
          else
            vrGameSettingsDrop(VrGameSettingsOwner::ModwvrParity, v.setting);
        }

        g_parityApplied = parityWant;
        changed = true;
      }
    }

    for (uint32_t i = 0; i < ItemCount; i++) {
      bool want = hold && vrModwvrGameItemOn(VrModwvrGameItem(i));
      any = any || vrModwvrGameItemOn(VrModwvrGameItem(i));

      if (want != g_applied[i]) {
        askItem(i, want);
        g_applied[i] = want;
        changed = true;
      }
    }

    if (!changed) {
      g_holding = hold;
      return;
    }

    // the user's rows: a line per setting; a menu / load coming or going: one summary line
    bool quiet = onlyHolding && g_loggedStart;
    std::string what = vrGameSettingsCommit(hold ? "the MODWVR game profile" : "the MODWVR game profile, put back for a menu or a load", quiet);

    if (!g_loggedStart && any && hold) {
      g_loggedStart = true;
      Logger::info(str::format("VR: MODWVR game profile: first held in play: ", what.empty() ? std::string("nothing to change") : what));
    }

    g_holding = hold;
  }

}
