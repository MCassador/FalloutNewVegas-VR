#pragma once

#include <cstdint>

#include "vr_types.h"

namespace dxvk {

  /**
   * 12/11 (user: "the BT is late and teleports"; "it has bones like our body"): our BT's skeleton (198 nodes) is posed
   * only by Titanfall's clip bank (Data\meshes\fnvvr\bt_anims.btbk), the same file in both games. Its bank state (the
   * clip playing and where in it, the clip it fades from, the flinch over it, the aim's mix) poses every bone exactly
   * as the owner's game has them, in 84 bytes instead of 2.7 KB of bones: sent with our BT's place (vr_net.cpp,
   * TitanAnimPacket) and played on the other game's copy of it on his clock.
   */
  struct VrTitanNetAnim {
    uint16_t bankNodes  = 0;   ///< the sender's bank: its node and clip counts (another bank: not used)
    uint16_t bankClips  = 0;
    int16_t  curClip    = -1;
    int16_t  prevClip   = -1;
    int16_t  flinchClip = -1;
    uint8_t  mode       = 0;   ///< 0 standing, 1 starting, 2 moving, 3 stopping, 4 turning, 5 looking around
    uint8_t  loops      = 0;   ///< bit 0 the clip loops, bit 1 the one faded from loops
    float    curTime    = 0.0f;
    float    curRate    = 1.0f;
    float    prevTime   = 0.0f;
    float    prevRate   = 1.0f;
    float    fade       = 1.0f;
    float    turnTime   = 0.0f;
    float    flinchTime = 0.0f;
    float    aimWeight  = 0.0f;
    float    aimYaw     = 0.0f;
    float    aimPitch   = 0.0f;
  };

  /// Our BT \p actor's bank state now (false: the bank is not posing it: piloted, an embark, no bank)
  bool vrTitanNetAnim(uintptr_t actor, VrTitanNetAnim& out);

  /// The other player's BT drawn here (\p key as vrTitanRemoteSet): his bank state for this frame, already advanced to
  /// the instant drawn (nullptr: none, it is posed from how it moves)
  void vrTitanRemoteAnim(uint64_t key, const VrTitanNetAnim* anim);

  /// The co-op's copy of his BT here (a guest's game, the host's BT): hidden while his picture is drawn (0: none)
  void vrTitanRemoteCopy(uint64_t key, uintptr_t copyActor);

  /**
   * 13/11 (user online: "do the correct sync of the BT ... jumping is kind of buggy"): our layer's jump and fall of the BT
   * we pilot (updateTitanJump: SetPos Z along a curve, no clip of the game's), for the other game (vr_net.cpp FNB3): the
   * phase now (rising from the jump's start, or falling from its top / a fall), how long it has run, its height and
   * upward speed when it began (RefLocation, game units), the gravity; and how long ago it landed.
   */
  struct VrTitanNetJump {
    bool  airborne  = false;
    bool  falling   = false;
    float age       = 0.0f;   ///< s since this phase began
    float z0        = 0.0f;   ///< game units (RefLocation's height) when it began
    float vz0       = 0.0f;   ///< game units a second, up
    float gravity   = 0.0f;   ///< game units a second a second
    float landedAgo = -1.0f;  ///< s since it landed (< 0: not in the last 2 s)
  };

  /// Our layer's jump state of our BT \p actor (false: none: the game's AI or the pilot's walk move it)
  bool vrTitanNetJump(uintptr_t actor, VrTitanNetJump& out);

  /// The other player's BT drawn here (\p key as vrTitanRemoteSet) is in his jump's air now: its legs held, not walked
  void vrTitanRemoteAir(uint64_t key, bool airborne);

  /// 13/11: the ground under \p feet (a ray from 2 m over them, 40 m down), past our player and \p skip's collision
  /// (\p skip: a BT; with \p skipAboveFeet also anything above \p feet + 0.5 m: its own body); false: none found
  bool vrTitanGroundUnder(const VrVector3& feet, uintptr_t skip, bool skipAboveFeet, float& groundZ);

  /// 13/11 (online BT-7274): our BT \p actor drawn by the game as BT-7274: its 3D root (0: not so: bt_world, another base)
  uintptr_t vrTitanNetNativeRoot(uintptr_t actor);

  /// 13/11: this game draws TitanFallout's BT as BT-7274 (BT7274Summon.esp loaded, d3d9.vrTitanUseBt7274Model's swap done)
  bool vrTitanBt7274Ready();

  /**
   * 15/11 (user online: "calling the BT with the Drop Marker: the beam, then BT falling from the sky onto the ground, is not
   * synchronized"; the log: the other game saw only his BT's stream jump 39 m to the new BT): d3d9.vrNetTitanDropSync.
   * Our TitanFallout drop's two objects (TitanDropMarker 0x1389, the Helios beam that follows the aim for 3.3 s; and
   * TitanFallingEffects 0x10A3, the orbital strike's streak, whose explosion places the new CrTitan after 3.333 s) are sent
   * ten times a second while they exist (FND1, 36 bytes; an older FNVVR drops it unread, NetVersion kept). The other game
   * draws their models itself (no reference, no script, no explosion: no CrTitan, no damage) and takes the new BT's stream
   * at once at the landing point.
   */
  constexpr uint32_t VrTitanDropMagic = 0x31444E46;   // "FND1"

  /// An FND1 heard from \p peer (vr_net.cpp)
  void vrTitanDropHeard(uint64_t peer, const uint8_t* data, uint32_t size);

  /// A drop of \p peer's landed (or falls) within \p metres of \p at in the last 20 s: his new BT's stream taken at once
  bool vrTitanDropLandingNear(uint64_t peer, const VrVector3& at, float metres);

}
