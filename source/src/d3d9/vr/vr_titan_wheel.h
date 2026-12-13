#pragma once

#include <cstdint>
#include <string>

#include "vr_game_state.h"

namespace dxvk {

  /**
   * \brief 13/11 (user: "give our BT (TitanFallout's) the companion command wheel, like the new BT-7274 has"; then "just copy and
   *        paste it to the new one"): the game's own Companion Commands wheel for TitanFallout's BT
   *
   * The wheel opens for any player teammate the player activates (TESNPC/creature Activate: IsPlayerTeammate and the player
   * activating -> menu 8, CompanionWheelMenu 1075), which is how BT7274Summon's BT-7274 gets it (SetPlayerTeammate 1, no
   * OnActivate). TitanFallout's BT is a teammate too (its script: health over 100), but its OnActivate block boards it, so
   * activating it never reaches the wheel. FNVVR runs "rBT.Activate player 0" on it: the Activate command with the flag 0
   * (0x005B59F0) sets the reference's action flag that makes TESObjectREFR::Activate (0x00573170) skip the OnActivate block,
   * so the game's default activation opens the wheel. Boarding (activating BT in the world) is untouched.
   *
   * The wheel's buttons run the result scripts of FalloutNV.esm's FollowersWait / FollowersLetsGo / FollowersTacticsCombat* /
   * FollowersTrade INFO matching its companion: "FNVVR - BT Comandos.esp" (our own plugin, master TitanFallout.esp) adds BT's,
   * which set the global FNVVRBTPedido (or open its inventory); this file reads it and gives the order (the VR menu's own BT
   * orders, vrTitanOrder). The wheel's state is read from the companion's script variables (Waiting, FollowerSwitchAggressive),
   * which TitanFallout's script lacks: right after it opens its bytes and tiles are set from BT's real state.
   *
   * 14/11 (user: "I want that clicking B near it opens the wheel"): opened by B on foot near our BT (vrTitanWheelButton); the VR
   * menu's row (Y+B, tab Veiculos, "BT: Comandos (roda)") only with d3d9.vrTitanWheelMenuRow. Keys d3d9.vrTitanWheel (True),
   * d3d9.vrTitanWheelRange (m, 60, the menu row's reach). Logs "VR: Titan wheel:".
   */
  void vrTitanWheelConfigure(bool on, float range);

  /**
   * \brief 14/11: B near our BT. \p button: B opens it (d3d9.vrTitanWheelButton), \p range: how near (m, d3d9.vrTitanWheelButtonRange),
   *        \p hint: "B) Comandos do BT" at the right hand while near (d3d9.vrTitanWheelHint), \p menuRow: the VR menu's old row shown
   *        (d3d9.vrTitanWheelMenuRow, False)
   */
  void vrTitanWheelConfigureButton(bool button, float range, bool hint, bool menuRow);

  /** \brief Whether the VR menu lists the row "BT: Comandos (roda)" */
  bool vrTitanWheelMenuRow();

  /**
   * \brief Every frame, before B reaches anything else (renderFrame, right after the VR menu's Y+B): \p b the B button (the Jump
   *        action), \p y the Y button (Y+B is the VR menu), \p onFoot in game on foot (no aircraft, no parachute, no VR menu),
   *        \p piloting in the Titan. A new press of B with our unpiloted TitanFallout BT near asks for the wheel; returns true while
   *        that press is held: B is then kept from the game (no jump) and from the rest of our input. Anywhere else B is untouched.
   *        No press counts for 2 s after getting out of the Titan (getting out is B held), nor one already held when it got out
   */
  bool vrTitanWheelButton(bool b, bool y, bool onFoot, bool piloting, float dt);

  /** \brief The hint shown at the right hand while B would open the wheel ("" none) */
  std::string vrTitanWheelHint();

  /** \brief The VR menu's row: the wheel asked (opened once the VR menu is closed and the trigger let go) */
  void vrTitanWheelRequest(const char* from);

  /**
   * \brief Every frame (renderFrame, the game's main thread). \p buttonsHeld: a trigger or activate held. Returns true when the
   *        VR menu has to be closed (a wheel was just asked from it)
   */
  bool vrTitanWheelTick(VrGameStateKind state, float dt, bool buttonsHeld);

}
