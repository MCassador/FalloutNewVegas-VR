#pragma once

#include <functional>

#include "vr_backend.h"
#include "vr_game_images.h"
#include "vr_game_state.h"
#include "vr_painter.h"

namespace dxvk {

  /**
   * 30/11 (user: a separate floating menu to call the helicopters, planes and cars, in the style of a VR game's vehicle list; "clicking
   * it, it appears right in front of me"): the vehicle menu (VrPanelId::VehicleMenu + VehicleCard).
   *
   * Two panels in front of the head, where it opened (tracking space), turned towards the eyes: on the left a column of round
   * category buttons (X close, Carros, Helicopteros, Avioes) and the list (VEICULOS: icon + name, the row pointed at or chosen in
   * orange); on the right the chosen vehicle's card (its name, its picture Data\Textures\FNVVR\Menu\veic_*.dds, its state and
   * the big CHAMAR VEICULO button). Pointed at with either hand's laser, the trigger presses. B or Y+A again closes it; while it is
   * open every control is its own (as the Pip-Boy switch panel, vr_pipboy_select.cpp).
   *
   * Opened by Y+A on foot (d3d9.vrVehicleMenuChord) or by the VR menu's row Veiculos > "Chamar veiculo (menu)".
   *
   * What CHAMAR does (each one the way its mod already moves it; every step logged "VR: Vehicle menu: ..."):
   *  - Warthog / Carro da Barbie / Buggy (Halo4Warthog.esp's car, drawn as our model row 0/1/2): the model row set; the mod's own
   *    airlift readiness checks, then its touchdown placement done at once on a spot our ray found a few metres ahead (Disable with
   *    _H4WAirHealth kept, MoveTo player, SetAngle, SetPos, _H4WAlignAfterLift, Enable, as H4WAir/Dispatch + H4WAir/Tick do).
   *  - Vertibird models (XRocket.esp): the model row set; FNVVR's flare call (vrVertibirdCallShot) with no descent (it lands at once).
   *  - BT (TitanFallout's, ours, nobody in it): moved ahead of the player by the BT follow's own safety move (MoveTo with offsets).
   *  - Avioes (P51FlightNV.esp, drawn as our plane row): the plane row set; the mod's own recall, P51Flight/Summon.gek (its '[' key).
   */

  /// The VR menu's row: the menu asked (opened next frame, the VR menu closed first)
  void vrVehicleMenuRequest(const char* from);

  /// The menu is open (its lasers are the controllers')
  bool vrVehicleMenuOpen();

  /// d3d9.vrVehicleMenu (on), d3d9.vrVehicleMenuChord (Y+A opens it), d3d9.vrVehicleMenuAhead (m: how far ahead the car is put)
  void vrVehicleMenuConfigure(bool on, bool chord, float ahead);

  /**
   * 04/12 (user: "like New Vegas Drivables' F10 menu" and a tab that shows the controls): d3d9.vrVehicleMenuStyle. True: one panel in a
   * Pip-Boy green terminal look (vr_term_style.cpp): tabs VEICULOS (sub-tabs Carros / Aereos / Outros, the same calls as before) and
   * CONTROLES (a page per vehicle, vr_vehicle_controls.cpp, the Touch drawn with the page's buttons lit); the trigger chooses, A calls
   * (on its release, never with Y), the sticks step rows (up / down) and tabs (sides), B closes. False: the old two panels.
   * Set before the first frame (the panels are made then).
   */
  void vrVehicleMenuSetStyle(bool terminal);

  /**
   * \brief Once a frame, on the frame's thread, before the game's controls and the VR menu's Y+B read \p input
   *
   * Takes Y+A and the request (\p closeOthers closes the VR menu and the other screens first), runs the panels with the lasers
   * (eating every control while open), and the calls given (the car's steps over a second).
   */
  void vrVehicleMenuFrame(VrPainter& painter, IVRBackend& backend, VrGameImages& images, VrInputState& input,
    VrGameStateKind state, const std::function<void()>& closeOthers);

}
