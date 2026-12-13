#pragma once

#include <functional>

#include "vr_backend.h"
#include "vr_game_images.h"
#include "vr_game_state.h"
#include "vr_painter.h"

namespace dxvk {

  /**
   * 12/11 (user: "the Pip-Boys must not be listed apart in Apparel: can't it be done as the Select Pip-Boy did?"): the VR
   * panel of the Pip-Boys carried (VrPanelId::PipBoySelect), opened when "[ Trocar Pip-Boy ]" is equipped from Apparel
   * (vr_pipboy_kit.cpp takes it off again at once and asks it here).
   *
   * In front of the head, pointed at with the lasers and the trigger as the chat's and the rooms' screens: one row per
   * Pip-Boy carried (its name in the game, the one worn marked), and FECHAR. A row chosen puts that Pip-Boy on (the VR
   * menu's switcher, vr_weapon_hand.cpp) and closes the panel; with the Pip-Boy open it closes first and the new one is
   * put on once it has closed. B closes the panel. While it is open every control is its own.
   * Portuguese or English as the VR menu's. Every step logged ("VR: Pip-Boy select: ...").
   */

  /// Asks the panel to open next frame; \p from said in the log
  void vrPipBoySelectRequest(const char* from);

  /// The panel is open (its lasers are the controllers')
  bool vrPipBoySelectOpen();

  /// A Pip-Boy was chosen with the Pip-Boy open: it is to close (the renderer's gaze closes it)
  bool vrPipBoySelectWantsClose();

  /**
   * \brief Once a frame, on the frame's thread, before the game's controls read \p input
   *
   * Takes the request (\p closeOthers closes the VR menu and the other screens first), runs the panel with the lasers
   * (eating every control while open), and puts on a Pip-Boy chosen with the Pip-Boy open once it has closed.
   */
  void vrPipBoySelectFrame(VrPainter& painter, IVRBackend& backend, VrGameImages& images, VrInputState& input,
    VrGameStateKind state, const std::function<void()>& closeOthers);

}
