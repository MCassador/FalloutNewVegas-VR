#pragma once

#include <cstdint>

#include "vr_game_space.h"
#include "vr_game_state.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 06/12 (user: "the original mod", his pictures 57-59): the inside of a power armour helmet, around the eyes, in the world with
   *        depth, as the power-armour helmet add-on of MODWVR shows it. Its behaviour reimplemented here; its meshes and textures are NOT
   *        ours (personal, his PC only: Data\Meshes\MODWVR_PAHelmet\<model>.nif and Data\Textures\MODWVR_PAHelmet\..., never packaged).
   *
   * Placement (the add-on's AttachTo=6): a node of ours under the world scene graph, placed before the eyes are drawn each frame, centred
   * between the eyes, turned with the head within look limits from the body (down / up / sideways, eased) and a small inertia, scaled and
   * offset by the add-on's numbers (Scale 2, OffsetForward -8, OffsetUp 1.5, Pitch -7). Every shape is the add-on's unlit shader
   * (BSShaderNoLightingProperty): not lit by the world. Driven: the needles HP / AP / RAD / CND (CND = the helmet's condition), the warning
   * lamps under 25 %, the limb screen (the Pip-Boy's Vault Boy pieces, 5 bars per limb, a crippled limb dashed and blinking, the face by
   * health), the compass (letters and ticks on the strip, from the head's heading). Shown only with a power armour helmet worn, in the first
   * person, on foot. Logs "VR: PA helmet: ..."
   */
  void vrPaHelmetConfigure(bool on, bool glass, float scale, float offsetRight, float offsetForward, float offsetUp, float pitch, float yaw,
    float roll, bool limits, float downDegrees, float upDegrees, float sideDegrees, bool inertia, float lagSeconds, float inertiaDegrees,
    float compassHalfDegrees, bool compassFollowsHead, int forceModel, bool enclaveClean);

  /// vr_options.ini's rows (-1 = not chosen in the menu: the d3d9 keys): on, glass, size step 0..4 (1.6-2.4), forward step 0..4 (-4..+4 u),
  /// up step 0..4 (-3..+3 u), look limits, inertia
  void vrPaHelmetMenu(int32_t on, int32_t glass, int32_t sizeStep, int32_t forwardStep, int32_t upStep, int32_t limits, int32_t inertia);

  /// The effective value of a row (0 on, 1 glass, 2 size step, 3 forward step, 4 up step, 5 limits, 6 inertia)
  uint32_t vrPaHelmetSetting(uint32_t which);

  /// 06/12 (user: "it seems to have more models, did you bring all or only one?"): the VR menu's "Capacete: modelo": 0 by the helmet,
  /// 1 t51b, 2 t45d, 3 enclave, 4 enclave_clean, 5 t60, 6 raider, 7 overboss; -1 not chosen (d3d9.vrPaHelmetForceModel rules). Live: the
  /// next frame hangs the new one. The add-on's per-helmet placement sections are all the general one (commented out in its INI), so every
  /// model takes the same numbers
  void vrPaHelmetModelMenu(int32_t id);
  /// The model ids whose file is in Data\Meshes\MODWVR_PAHelmet (0 first, always); how many
  uint32_t vrPaHelmetModelChoices(uint32_t ids[8]);
  /// The menu's choice in use (0 = by the helmet)
  int32_t vrPaHelmetModelChosen();

  /// 06/12 (perf): on the main menu, the chosen model read ahead and held (its first wear read it in the frame: 320 ms)
  void vrPaHelmetMenuPreload();

  /// The game's main loop (vr_power_armor.cpp's): the helmet worn and the gauges' data
  void vrPaHelmetMainLoop();

  /// The renderer, once a frame before the eyes are drawn (the game's thread)
  void vrPaHelmetFrame(VrGameStateKind state, const VrPose& head, bool headKnown, const VrPose& reference, bool referenceKnown,
    const VrGameCameraPose& gameCamera);

}
