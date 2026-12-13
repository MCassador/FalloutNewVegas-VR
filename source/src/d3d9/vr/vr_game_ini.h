#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * \brief 10/12 (iniparity1012; user: "the game's settings at runtime identical to MODWVR's"): d3d9.vrModwvrIniParity = True in dxvk.conf
   * gives the game MODWVR's values (read in its dump of 10/12) for the keys the MODWVR game profile does not cover: part 0 (the
   * parity key itself) the terrain/tree load distances, LOD fade multipliers, shadow map size and filter, decal occlusion query, near
   * distance; part 1 (d3d9.vrModwvrIniThreads, default = the parity key) bUseThreadedMorpher / bUseThreadedParticleSystem 0; part 2
   * (d3d9.vrModwvrIniDecals, default = the parity key) the decal distances / lifetime / counts (vr_decals.cpp's values give way).
   * Answered at the INI read like the profile's keys (vr_game_ini.cpp); part 0's Renderer keys are held in play and put back in menus
   * (vr_game_settings.cpp). Skipped as UI-only: blur radius / intensity of the menus, HUD and Pip-Boy, menu background, iLocation,
   * auto vanity, screen splatter, Pip-Boy flicker; bDoMotionBlur left off (see vr_comfort_settings.cpp)
   */
  bool vrGameIniParityOn(int part);

  /// The value (as text) given for a parity key whose part is on ("name" or "name:section"); nullptr if the key is not one or its part is off
  const char* vrGameIniParityGiven(const char* name);

  /**
   * \brief 27/10: the game's threads switched on whatever its INI files say
   *
   * The user's Fallout.ini kept being put back (the launcher copies Fallout_default.ini over it, Vortex bakes it from
   * its own copies on each deployment), with the game's threads off. The game reads its settings with
   * GetPrivateProfileStringA and GetPrivateProfileIntA through its imports, before it makes its renderer: they are
   * answered for these keys (bUseThreadedAI kept off: it crashed in a fight; bUseThreadedMorpher, bUseThreadedBlood, bUseThreadedParticleSystem,
   * bMultiThreadAudio, iNumHavokThreads 2, bUseBackgroundFileLoader, bBackgroundLoadLipFiles) from when d3d9.dll is
   * loaded, in FalloutNV.exe only. d3d9.vrGameThreads = False in dxvk.conf leaves them to the files.
   */
  void vrLogGameIni();

  /// 19/11: FSR 3.1 asked for in dxvk.conf (d3d9.vrFsr3 = True; off by default): the VR menu shows its rows, else FSR 1's
  bool vrGameIniFsr3();

  /// 05/12 (fsr-certo-0512): d3d9.vrImageMode / the VR menu's ImageMode at start: 0 FSR 1 + MSAA, 1 FSR 3.1 temporal the MODWVR way
  int vrGameIniImageMode();
  /// 05/12 build A: d3d9.vrImageModeAllow (FSR 3.1 temporal's rows and ImageMode 1; off: FSR 1 + MSAA whatever vr_options.ini says)
  bool vrGameIniImageModeAllowed();

  /// 05/12: d3d9.vrImageQuality / ImageQuality at start: 0 Quality 1.5, 1 Balanced 1.7, 2 Performance 2.0
  int vrGameIniImageQuality();

  /// 05/12 stage 1: the VR menu's "Upscaler externo (teste)" (vr_options.ini UpscalerHost: 0 off, 1 FSR 4 (AMD), 2 DLSS (NVIDIA)),
  /// its quality (0 Quality 1.5, 1 Balanced 1.7, 2 Performance 2.0) and output (0 automatic cap, 1 the eye's size, 2 the menu's Resolution)
  int vrGameIniUpscalerHost();
  int vrGameIniUpscalerHostQuality();
  int vrGameIniUpscalerHostOutput();

  /// 08/12 (fsr4-0812; user: "exactly as MODWVR's FSR 4"): the VR menu's "Imagem: como o MODWVR (FSR 4)" (vr_options.ini ModwvrImage=1):
  /// the external FSR 4, MSAA 0, MODWVR's resolution (% a side, ModwvrImageRes, 150 default) and ratio (ModwvrImageQuality 0 Quality 1.5,
  /// 1 Balanced 1.7, 2 Performance 2.0 default); it sets UpscalerHost 1 / its quality / output 2 at start whatever their own rows say
  bool vrGameIniModwvrImage();
  int  vrGameIniModwvrImageRes();
  int  vrGameIniModwvrImageQuality();

  /// 11/12 (fsr31nativo-1112): d3d9.vrFsr31Native (default False): MODWVR's native FSR 3.1.4 in the game (his Upscaler=FSR) - sets the
  /// MODWVR image's sizes (d3d9.vrFsr31NativeRes 160, d3d9.vrFsr31NativeQuality 2) with no external host, whatever the menu's rows say
  bool vrGameIniFsr31Native();

}
