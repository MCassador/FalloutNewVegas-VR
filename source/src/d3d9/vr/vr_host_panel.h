#pragma once

#include <functional>

#include "vr_backend.h"
#include "vr_game_images.h"
#include "vr_game_state.h"
#include "vr_painter.h"

namespace dxvk {

  /**
   * 12/11 (user: a host / session panel like MODWVR's): the co-op session's panel, a RobCo terminal in green in front of the
   * head (VrPanelId::HostPanel), pointed at with the controllers' lasers (the rooms' screen's way), through our New Vegas
   * Co-op fork's bridge (API 5, fnvvr21: GetPanel, Kick, GoTo, SetMic/GetMic, StopHosting, Leave; vr_nvcoop_bridge.h).
   *
   * - Status: "HOSPEDANDO - N DE 5 JOGADORES" (host) or "NA SALA DE <host> - N DE 5" (guest); the list in two columns (name,
   *   ping, "VOCE" on our own row), per other player IR ATE (go to him) and, for the host, EXPULSAR (kick, a second press
   *   within 3 s confirms); MIC (our voice: the co-op's through SetMic and FNVVR's own through vrVoiceSetMuted) and
   *   ENCERRAR SALA (host) / SAIR DA SALA (guest), both confirmed by a second press within 3 s. Refreshed 2 times a second.
   * - Opened by the VR menu's Online tab ("Painel da sala", listed only in a co-op session); B or X closes it. It does not
   *   pause the game; while it is open every control is its own (as the chat screen's).
   * - An NVCoop.dll older than fnvvr21 (no API 5): the panel says "atualize o co-op", the other online entries keep working.
   *
   * Portuguese or English as the VR menu's. Every step logged ("VR: Host panel: ...").
   */

  /// Asks the panel to open next frame; \p from said in the log
  void vrHostPanelRequest(const char* from);
  /// 13/11: the same, opened on the give page (one other player: his; more: pick him with DAR ITEM; vr_net_give.cpp)
  void vrHostPanelRequestGive(const char* from);

  /// The panel is open (its lasers are the controllers')
  bool vrHostPanelOpen();

  /// The VR menu's row is worth showing: we are in a co-op session (hosting or joined)
  bool vrHostPanelAvailable();

  /**
   * \brief Once a frame, on the frame's thread, before the game's controls read \p input
   *
   * Takes the request (\p closeOthers closes the VR menu and the rooms' screen first), runs the panel with the lasers
   * (eating every control while open), refreshes its list twice a second.
   */
  void vrHostPanelFrame(VrPainter& painter, IVRBackend& backend, VrGameImages& images, VrInputState& input,
    VrGameStateKind state, const std::function<void()>& closeOthers);

}
