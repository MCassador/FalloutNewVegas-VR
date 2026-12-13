#pragma once

#include <cstdint>
#include <string>

namespace dxvk {

  enum class VrGameStateKind;

  /**
   * \brief 05/12: one owner for the game's INI settings that FNVVR changes while the game runs
   *
   * Two systems change the same settings: the vehicle performance mode (vr_ride_comfort.cpp, d3d9.vrRidePerf: grass fade, LOD
   * fade multipliers, water reflections while in a vehicle) and the MODWVR game profile (below, on foot too). Both ask here; each
   * setting keeps the game's own value once (its "base"), the requests are combined (an absolute value from the profile, then the
   * vehicle mode's factor; for an on/off setting any "off" wins), the result is written, and the base is put back when nobody asks
   * any more - only if the setting still holds what was written (the game's options menu may have set another value: that one
   * stays, and becomes the new base). Every write and every put-back is logged with the value before and after.
   *
   * The settings are the game's Setting objects (the value at +4, "name:section" at +8, the name checked before any use; the 27
   * addresses checked by name in fnv-re\FalloutNV.mem on 05/12) and the BSFadeNode fade-out table 0x011AD7B8 (float[11], read every
   * frame by BSFadeNode::OnVisible; TES::InitFadeOutMultipliers 0x004506B0 copies the three LOD settings into it at start).
   *
   * Only used on the game's main thread.
   */
  enum class VrGameSettingsOwner : uint32_t {
    VehiclePerf   = 0,   // d3d9.vrRidePerf (vr_ride_comfort.cpp)
    ModwvrProfile = 1,   // d3d9.vrModwvr* / the VR menu's "Jogo MODWVR" rows
    ShadowRow     = 2,   // 06/12 round 15 (perf-0512): the VR menu's "Sombras de personagens" (a lower actor shadow count)
    ModwvrParity  = 3,   // 10/12 (iniparity1012): d3d9.vrModwvrIniParity's Renderer keys (vr_game_ini.h), held in play, put back in menus
    Count
  };

  /// The settings the owner can change (VrGameSetting::FadeObjects / FadeItems / FadeActors are the fade table's slots)
  enum class VrGameSetting : uint32_t {
    DrawShadows, ShadowMapResolution, ShadowFilter, ActorShadowsInt, ActorShadowsExt,
    WaterReflections, WaterReflectWidth, WaterReflectHeight, WaterReflectionBlur, WaterHighDetail, WaterSilhouette,
    WaterDisplacements, WaterDepth,
    MaxDecals,
    LodObjects, LodActors, LodItems, FadeObjects, FadeItems, FadeActors,
    GrassFade, SpecularFade, LightFade, ShadowFade, TreeLoad, BlockLoad, SplitMult,
    PostProcessMs,
    BlockLoadHigh,   // 10/12 (iniparity1012): fBlockLoadDistance (the terrain's near blocks; BlockLoad is fBlockLoadDistanceLow)
    Count
  };

  /// The MODWVR profile's items (what MODWVR 1.2 forces with [Stereo] bForceGameSettings, its table at 0x10c83eec)
  enum class VrModwvrGameItem : uint32_t { Shadows = 0, Water = 1, Decals = 2, LodFades = 3, PostProcess = 4, Count = 5 };

  /// A setting found by its name (checked once); false: never written
  bool vrGameSettingFound(VrGameSetting setting);

  /// The value the game holds now (0 if not found)
  float vrGameSettingNow(VrGameSetting setting);

  /// Asks for an absolute value (the strongest asker wins: an "off" over an "on")
  void vrGameSettingsAskValue(VrGameSettingsOwner owner, VrGameSetting setting, float value);

  /// Asks for the value times \p factor (factors of several owners multiply)
  void vrGameSettingsAskFactor(VrGameSettingsOwner owner, VrGameSetting setting, float factor);

  /// Takes back what \p owner asked for \p setting
  void vrGameSettingsDrop(VrGameSettingsOwner owner, VrGameSetting setting);

  /// Takes back everything \p owner asked for
  void vrGameSettingsDropAll(VrGameSettingsOwner owner);

  /// Writes what is asked now and puts back what nobody asks; returns "name before -> after, ..." of what changed (for the callers'
  /// lines). \p quiet: no line per setting (the profile's put-back for a menu and its taking again after it: one summary line)
  std::string vrGameSettingsCommit(const char* who, bool quiet = false);

  /// The MODWVR profile from dxvk.conf (d3d9.vrModwvrShadows / Water / Decals / LodFades / PostProcess); the VR menu's choice wins
  void vrModwvrGameConfigure(const bool items[uint32_t(VrModwvrGameItem::Count)]);

  /// The VR menu's row changed an item (this session and saved by the menu)
  void vrModwvrGameChanged(VrModwvrGameItem item, bool on, const char* who);

  /// An item as it is now (the menu's choice, else dxvk.conf's)
  bool vrModwvrGameItemOn(VrModwvrGameItem item);

  /// 06/12 round 16 (perf-0512): the game draws no actor shadows (bDrawShadows 0 or both actor counts 0)
  bool vrGameShadowsOff();

  /**
   * \brief Every frame from the renderer, next to vrRidePerfFrame: the profile's items held in play (and with the Pip-Boy open),
   * put back in menus, loads and the main menu (the game's options menu writes its INI files from these objects), asked again after
   */
  void vrModwvrGameFrame(VrGameStateKind state, float dt);

  /// The game's own value of a key as its INI files gave it (vr_game_ini.cpp answers the profile's keys at start; nullptr: not answered)
  const char* vrGameIniFileValue(const char* key);

}
