#pragma once

#include <cstdint>

#include <windows.h>
#include <d3d9.h>

#include "vr_game_camera.h"

namespace dxvk {

  /**
   * \brief 04/12 later (user: "people and creatures must glow: copy it completely"): the thermal view's heat mask, each eye
   *
   * New Vegas Drivables (proved from its DLL, fnv-re\tmp-drivables\minigun-termica\dis_captureheat.txt): its ThermalView::CompositeHook
   * replaces the call at 0x008760A9 in Main::DrawWorld_ImageSpace (0x00875FD0: the V.A.T.S. effect's PrepareEffect) and, with the view on,
   * its PostFx::CaptureHeat StretchRects that call's 2nd argument's texture (the V.A.T.S. highlight target g_011deb38, drawn by
   * Main::DrawWorld_VATS 0x00874AC0 from the V.A.T.S. effect's targets) into its HeatTex; Thermal.fx blurs it (5 x 5) and lights the warm
   * bodies; ThermalView keeps warm / hot / cooling counts (dead bodies cooling). That needs the game's V.A.T.S. effect turned on (its
   * controller sequence and target list, and its image-space tint) for each eye: not provable offline, so here the same mask is made
   * our way: each live actor of the high process list projected into each eye with the eye's own camera, its 'Bip01' skeleton as
   * soft capsules (its world bound when it has none), drawn right after the eye's first-person pass with the scene's depth bound (the
   * hardware depth test: walls hide them; vr_body_map.cpp's way), the dead cooling from 1 to 0 over CoolSeconds. The mask goes to FSR 1's
   * last pass (vrFsrSetThermalHeat), blurred and lit there with the mod's ThermalLevel. Logs 'VR: Thermal heat:'.
   */
  void vrThermalHeatConfigure(bool enabled, float coolSeconds);
  void vrThermalHeatSetDevice(IDirect3DDevice9* device);

  /// Every frame (vr_thermal.cpp): \p on = the view is on and drawn; a new frame for the actors' gathering
  void vrThermalHeatFrame(bool on);

  /// The eye's mask drawn now (vr_render_passes.cpp, right after the eye's first-person pass: the scene's depth bound)
  void vrThermalHeatPass(uint32_t eye, const VrGameCameraState& camera);

  /// The eye's mask of this frame, or null (none drawn this frame)
  IDirect3DTexture9* vrThermalHeatTexture(uint32_t eye);

  /// Once every 5 s with the view on (vr_thermal.cpp's line): actors, hot / cooling, the mask, the GPU's time
  void vrThermalHeatLog();

  /**
   * \brief 05/12 (user: "the NIGHT VISION in the mod's airplane that marks NPCs or cars in GREEN"): the mask's other warm things, as the mod's
   *
   * PROVED (fnv-re\tmp-drivables\dis, the mod's DLL + PDB names): its ThermalView::Update puts into the game's V.A.T.S. highlight list
   * (0x00800D50, at most 31) the live actors of the high process list (not its parked vehicle forms, not combat surrogates), the cooling dead,
   * the vehicles of its AI sessions (Drivables::s_aiSessions: driven vehicles, not the player's own) and, by ThermalView::ScanCellHeat, the
   * loaded cells' fires (a 3D root named fire / flame / burn / torch / brazier / furnace / forge / lava / ember / campfire / pyre, within
   * 9000 units) and projectiles. Here (no access to its sessions): New Vegas Drivables' vehicles (the CONT references of its INI's sForm and
   * sLiveryIDs, the loaded cells scanned every 0.5 s) and our own cars (vrOwnCarPickHide) hot while moving and cooling once stopped (the
   * dead's CoolSeconds), the player's own ride left out (the player inside its bound, as the mod leaves out the ride it is in), and the fires
   * of the same names. Each vehicle is one capsule along its longest axis (its nodes' spread in its own frame). Keys
   * d3d9.vrThermalVehicles / d3d9.vrThermalFires (True; only while a thermal view or a scope's marking is on)
   */
  void vrThermalHeatConfigureMore(bool vehicles, bool fires);

  /**
   * \brief 05/12 (user: "can this night-vision marking be an option for SNIPER scopes?"): the scope's marking (the VR menu's Visual row
   *    'Luneta: marcaÃ§Ã£o'), drawn on the scope's glass only: 0 off (default), 1 the green marks (the Drivables look: the picture grey,
   *    the warm bodies and vehicles in the HUD's green), 2 thermal white hot with the marks
   */
  void vrThermalScopeSetMode(uint32_t mode, const char* by);
  /// The marking of the glass shown now: the binoculars' (vrThermalBinocularSetMode) while their glass is up, else the scopes'
  uint32_t vrThermalScopeMode();
  /// 05/12 (user: the binoculars with the night vision): their own marking (the VR menu's 'Binóculo: visão noturna / marcação'), as the scopes'
  void vrThermalBinocularSetMode(uint32_t mode, const char* by);

  /// In the scope's own view pass (vr_render_passes.cpp), right after its picture was kept (vrScopeViewTake, \p source the target's square
  /// it copied): the actors and vehicles INSIDE the scope's view projected with its camera, depth-tested against its depth, the square kept
  void vrThermalScopePass(const VrGameCameraState& camera, const RECT& source);

  /// Laying the scope's glass (vr_scope.cpp): the marking's pixel shader bound in place of the tint (s0 the picture as bound, s1 the mask when
  /// \p own: the scope's own view, the mask's square matches it); false = off or not made (draw as before). \p alpha the picture's fade
  bool vrThermalScopeBegin(bool own, float alpha);
  void vrThermalScopeEnd();

}
