#pragma once

#include <functional>

#include "vr_backend.h"
#include "vr_game_images.h"
#include "vr_game_state.h"
#include "vr_painter.h"

namespace dxvk {

  /**
   * 12/11 (user: a text chat in VR for the co-op, and "paste text typed on the PC"): the co-op's text chat through our New
   * Vegas Co-op fork's bridge (API 4: SendChat / ReadChat, vr_nvcoop_bridge.h).
   *
   * - The chat screen (VrPanelId::NetChat), opened by the VR menu's Online tab ("Chat de texto: Abrir"): nine quick phrases
   *   picked with the lasers and the trigger (sent at once, the screen closes), DIGITAR opens a keyboard on the same screen
   *   (ENVIAR sends, COLAR pastes the Windows clipboard, typed on the PC), COLAR on the phrases opens the keyboard with the
   *   clipboard's text in it; B goes back / closes. While it is open every control is its own (as the rooms' screen).
   * - The lines heard (and ours) shown ~8 s in front of the view, low (VrPanelId::NetChatFeed), the last 3, fading.
   *
   * Portuguese or English as the VR menu's. An NVCoop.dll older than fnvvr17 (no API 4): the screen says so, nothing sent.
   * Every step logged ("VR: Net: Chat: ...").
   */

  /// Asks the chat screen to open next frame; \p from said in the log
  void vrNetChatRequest(const char* from);

  /// The chat screen is open (its lasers are the controllers')
  bool vrNetChatScreenOpen();

  /**
   * \brief Once a frame, on the frame's thread, before the game's controls read \p input
   *
   * Takes the screen's request (\p closeOthers closes the VR menu and the rooms' screen first), runs the screen with the
   * lasers (eating every control while open), reads the lines heard from the bridge and shows the newest.
   */
  void vrNetChatFrame(VrPainter& painter, IVRBackend& backend, VrGameImages& images, VrInputState& input,
    VrGameStateKind state, const std::function<void()>& closeOthers);

}
