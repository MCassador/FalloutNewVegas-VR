#pragma once

#include <cstdint>
#include <string>

#include "vr_types.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  /**
   * \brief 12/11 (user, co-op: "the place I set, for my friend too"): our Pip-Boy as the others' games are to draw it on
   *    our character: worn on the wrist with our own place (the Pip-Boy editor's), held in the left hand, or on the hip
   *
   * Sent in each pose (vr_net.cpp, PosePacket::pip*); drawn on his character by vrRemoteBodyPose (vr_body.cpp) when
   * the Pip-Boy he wears there is the same model (its key's hash).
   */
  struct VrPipBoyShare {
    /// 0 not known (not sent), 1 on the wrist, 2 in the left hand, 3 on the left hip
    uint8_t        mode     = 0;
    /// On the wrist: moved or turned by the user (the editor's place)
    bool           adjusted = false;
    /// The model's key (the armour's model path, lower case) hashed (FNV-1a), 0 unknown
    uint32_t       key      = 0;
    /// On the wrist: the user's move (game units, in the left forearm's twist bone's frame) and turn (about the model's
    /// origin, in that frame); in the hand: the model's root in the left hand bone's frame; on the hip: in the eyes' level
    /// frame (its right, its forward, up; the body's heading)
    VrVector3      at       = { };
    VrGameRotation turn;
    /// 13/11 (the friend's view: our held Pip-Boy up at the face): in the hand, its root in the world as drawn this frame
    /// (vr_net.cpp sends it in the frame of the hand pose it sends, not of the first-person hand bone)
    bool           hasWorld = false;
    VrVector3      worldAt  = { };
    VrGameRotation worldTurn;
  };

  /// Our Pip-Boy as last drawn (vr_weapon_hand.cpp); false when none was drawn yet
  bool vrPipBoyShareOwn(VrPipBoyShare& out);

  /// A Pip-Boy model's key hashed as sent (FNV-1a of the lower case text), 0 for an empty key
  uint32_t vrPipBoyKeyHash(const std::string& key);

  /// The key's hash of an armour's model (as our own Pip-Boy's key is made), 0 if it has none
  uint32_t vrPipBoyModelKeyHash(uint32_t armourFormId);

  /// The key's hash of the Pip-Boy a character wears (its Pip-Boy slot), looked at again every 2 s (vr_pipboy_kit.cpp); 0
  /// none known
  uint32_t vrPipBoyWornKeyHash(uintptr_t actor);

  /// The eyes' level frame's offsets of the held Pip-Boy's hip (as vr_stereo_renderer.cpp's HeldHip*: m ahead, aside to
  /// the left, under the eyes)
  constexpr float VrPipBoyHipAhead = 0.05f;
  constexpr float VrPipBoyHipSide  = 0.18f;
  constexpr float VrPipBoyHipDown  = 0.68f;

}
