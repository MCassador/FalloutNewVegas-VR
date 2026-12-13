#pragma once

// 07/12 (npcfrente0712; user: "os npcs também não lutam de frente correto, eles ficam indo para o lado"): the NPCs' melee AI
// against the player measured, and an optional switch that takes the sideways dodges out of their choice.
//
// The game (decomp, CombatProcedureAttackMelee, vtable 0x01090C04): its move state at +0x10 (0 ENGAGE, 1 IDLE, 2 DODGE, 3 CLOSE,
// 4 ADVANCE, the strings at 0x011A5AA4), its attack state at +0x14 (0 ATTACK, 1 BLOCK, 2 HOLD, 3 DONE), its reach at +0x58 and
// its distance at +0x5C (cached). ManeuverDecision (0x009CD5E0, called by HandleEngage 0x009CD430 within reach and by HandleIdle
// 0x009CDE10 while the target attacks) rolls CombatFormulas::ChooseDodge (0x00644990, the combat style's dodge chance) and, when
// it passes, asks CombatFormulas::SelectDodgeDirection (0x00644A70, called at 0x009CD77B) for forward 1 / back 2 / left 4 /
// right 8; left and right come from the combat style's "Dodge L/R chance" (byte +0x59). A dodge forces the actor's movement
// flags to that way (ForceMoveMode, 0x100 | way) for the style's dodge timer.

#include <cstdint>

namespace dxvk {

  struct VrMeleeAiConfig {
    bool     diag     = true;    ///< d3d9.vrMeleeAiDiag: the 'VR: Melee AI state' / 'dodge' / 'over 10 s' lines
    bool     faceOn   = true;    ///< d3d9.vrMeleeAiFaceOn: a melee NPC fighting the player: no dodge left / right, no BACK for "under half the reach"
    float    everyS   = 0.25f;   ///< d3d9.vrMeleeAiDiagEvery: the NPCs near the player looked at this often (s, real)
    float    summaryS = 10.0f;   ///< d3d9.vrMeleeAiDiagSummary: one summary line per NPC this often (s, real)
    uint32_t maxLines = 400;     ///< d3d9.vrMeleeAiDiagLines: the state / dodge lines at most in a session (summaries apart)
  };

  /// From VrSystem::install: the settings, and the call at 0x009CD77B redirected (once)
  void vrMeleeAiConfigure(const VrMeleeAiConfig& config);

  /// The VR menu's "NPCs lutam de frente" (Armas)
  bool vrMeleeAiFaceOn();
  void vrMeleeAiSetFaceOn(bool on, const char* source);

  /// From the game's main loop (vr_climb.cpp): the measurement
  void vrMeleeAiOnMainLoop();

}
