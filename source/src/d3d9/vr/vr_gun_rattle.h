#pragma once

#include <cstdint>

#include "vr_game_space.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 06/12 (user: "adicione isso ao nosso mod" - MODWVR's Gun Rattle add-on 1.0.1, its behaviour written again here; its
   *        scripts and sounds are not ours and not in this tree): a firearm in the hand, shaken, rattles. A stroke is one fast
   *        swing of the gun that ends in a change of direction; each stroke fast enough plays one short sound at that moment
   *        (light / medium / hard by its speed), sounds may overlap. Gentle movement, walking and turning do nothing. The
   *        muzzle as drawn (vrWeaponHandAimRay, after our placement, two hands included), relative to the player and with the
   *        player's turn taken out. The sound files are the user's own copy (Data\Sound\fx\FNVVR\GunRattle\light|medium|hard\*.wav),
   *        played on our voices of the game's DirectSound object (vrAudioOncePanned), panned to the gun's side of the head.
   *        See C:\src\fnv-re\gunrattle-ref\NOTAS.md
   */
  struct VrGunRattleConfig {
    bool     enabled      = true;    // d3d9.vrGunRattle (the VR menu's row wins once chosen: GunRattle= in vr_options.ini)
    float    minMs        = 2.1f;    // d3d9.vrGunRattleMinMs: slowest stroke that sounds (MODWVR's fMinPeak 150 units/s)
    float    mediumMs     = 3.0f;    // d3d9.vrGunRattleMediumMs: medium from this speed (fMedium 210)
    float    hardMs       = 4.0f;    // d3d9.vrGunRattleHardMs: hard from this speed (fHard 280)
    uint32_t need         = 1;       // d3d9.vrGunRattleNeed: fast strokes in a row before sounds start (fNeed)
    float    decayPerS    = 2.0f;    // the stroke count's drain per second when need >= 2 (fDecay)
    float    cooldownS    = 0.06f;   // d3d9.vrGunRattleCooldownS: shortest gap between two sounds (fCooldown)
    float    turnSkipDeg  = 20.0f;   // d3d9.vrGunRattleTurnSkipDeg: a turn this large in one sample is a snap-turn, ignored (fTurnSkip)
    float    quietShotS   = 0.3f;    // d3d9.vrGunRattleQuietShotS: quiet this long after a shot (the gun's kick); 0 = never quiet
    float    volumeDb     = 0.0f;    // d3d9.vrGunRattleVolumeDb: added to the levels' own (-17.6 / -16.7 / -15.9 dB, as MODWVR's sound forms)
    float    panDb        = 6.0f;    // d3d9.vrGunRattlePanDb: the far ear this much quieter with the gun fully to one side; 0 = centred
    bool     logStrokes   = true;    // d3d9.vrGunRattleLog: one line a stroke (at most 300 a session)
  };

  void vrGunRattleConfigure(const VrGunRattleConfig& config);

  /// The VR menu's row (Armas > "Barulho da arma ao sacudir")
  void vrSetGunRattleOn(bool on, const char* why);
  bool vrGunRattleOn();

  /**
   * \brief Once a frame: \p playing in game with the VR menu shut, \p onFoot not in a seat of ours (vehicles, aircraft, BT),
   *        \p head the head in the game's world (for the side the sound is heard from), null when not known
   */
  void vrGunRattleFrame(bool playing, bool onFoot, const VrGameCameraPose* head);

}
