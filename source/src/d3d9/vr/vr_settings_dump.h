#pragma once

#include <cstdint>

#include <d3d9.h>

namespace dxvk {

  /**
   * \brief 10/12 (settingsdump1012; user: "the MODWVR game is much smoother in the car: shaders, textures or settings?"): the game's settings IN MEMORY, the renderer's
   * state and the loaded modules written to the log, to compare with the MODWVR's own game (the add-on's FNVVR_Veiculos_MODWVR.log has the same lines)
   *
   * The MODWVR forces values while the game runs (bForceGameSettings: no radial blur / depth of field / blur shader, MSAA 0, shadows and water off,
   * decals 10 ...), so the file's values mean nothing: this reads the game's Setting objects of the INI, INI pref, renderer and registry collections
   * and the render / performance game settings (fnv-decomp: SettingCollectionList +0x10C, the GMST hash map), the BSFadeNode fade table, the
   * ImageSpaceManager's effects, the D3D9 device's back buffer / render target / MSAA / samplers, DXVK's own counters, and every loaded module.
   * Dumps: 20 s and 60 s of play after the game is entered, and 3 s into each ride in a vehicle (at most 12). The lines start with
   * 'SETTINGS-DUMP BEGIN', 'SETTING <collection> <name>=<value>', 'RENDER ...', 'EFFECT ...', 'PROC ...', 'MODULE ...', 'GAMEFILE ...', 'SETTINGS-DUMP END'.
   * d3d9.vrSettingsDump (True). Compared by C:\src\fnv-re\comparar-settings.py
   */
  void vrSettingsDumpConfigure(bool enabled);

  /// Once per main frame on the game's thread: inWorld false in the main menu; inGame the world runs; inVehicle seated in one
  void vrSettingsDumpFrame(IDirect3DDevice9* device, bool inWorld, bool inGame, bool inVehicle, float dt);

}
