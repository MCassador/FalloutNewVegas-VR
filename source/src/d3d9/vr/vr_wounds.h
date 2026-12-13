#pragma once

#include <d3d9.h>

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 28/10 (user: wounds that are not flat textures, as another modder's: holes and cuts with depth)
   *
   * A wound is kept on the bone it was made in (its place, the way into the body and the way a cut runs, in the
   * bone's axes), the actor's model held alive while it has one. After the game draws the world for an eye, each
   * wound is drawn as a portal: its mouth (a flat oval just out of the skin, there or nowhere in front of it) marks
   * the stencil buffer's top bit, then its inside (a hollow of flesh under the skin, deeper in the middle) is drawn
   * where that bit is set and the hollow lies behind what was drawn there (the skin): the skin looks opened. The bit
   * is cleared after each wound.
   */
  void vrWoundsSetDevice(IDirect3DDevice9* device);

  /**
   * \brief A wound in an actor's bone
   *
   * \param [in] actor The actor (his model is found from him)
   * \param [in] bone The bone's node
   * \param [in] point Where, in the game's world
   * \param [in] into The way into the body there
   * \param [in] along The way a cut runs (any way across \c into for a hole)
   * \param [in] radius Its half width (m)
   * \param [in] stretch How many times longer than wide (1 for a hole)
   */
  uint32_t vrWoundAdd(uintptr_t actor, uintptr_t bone, const VrVector3& point, const VrVector3& into,
    const VrVector3& along, float radius, float stretch);

  /**
   * \brief 03/11 (user: shot again and again at one place, the flesh torn away piece by piece): a hole (stretch 1) made
   *    where one already is (the same bone, within its size) widens and deepens that one instead
   * \returns How many holes that place has taken (1 for a new one; 0 for none made)
   */

  /**
   * \brief 03/11 (user: bruises from the punches): a bruise on an actor's bone: the skin there darkened purple and red,
   *    no opening; a blow near one already there (same bone, within its size) darkens and widens it
   *
   * \param [in] strength How dark this blow makes it (0 to 1), added to what is there
   */
  void vrBruiseAdd(uintptr_t actor, uintptr_t bone, const VrVector3& point, const VrVector3& into, float radius,
    float strength);

  /**
   * \brief Draws the wounds into the eye just drawn, from the game's world camera (its NiCamera's world rotation,
   *    translation and frustum: left, right, top, bottom, near, far)
   */
  void vrWoundsDraw(const float rotation[9], const float translation[3], const float frustum[6]);

  /**
   * \brief 01/11: markers drawn with the wounds, over everything: a ring (kind 0, the limb aimed at) or a filled dot
   *    (kind 1, a limb marked), in the game's world, as V.A.T.S. shows its limbs; given again each frame
   */
  void vrWoundsSetMarkers(const VrVector3* points, const uint32_t* kinds, uint32_t count);

  /// 01/11: a piece of a limb glowing as V.A.T.S. shows it: from a to b, this thick (game units); kind 0 the limb
  /// aimed at (pulsing), 1 a limb marked
  struct VrLimbGlow {
    VrVector3 a;
    VrVector3 b;
    float     radius;
    uint32_t  kind;
  };

  /// 01/11: the limbs glowing, given again each frame
  void vrWoundsSetLimbGlows(const VrLimbGlow* glows, uint32_t count);

  /// 28/10: d3d9.vrWounds
  void vrWoundsConfigure(bool enabled);
  /// 05/12: d3d9.vrNpcBruises (default False): the bruises drawn on the people hit
  void vrWoundsBruises(bool on);

  /// 28/10: d3d9.vrWoundsDebug: the mouths drawn green over everything
  void vrWoundsDebug(bool debug);

  /// 13/11: wounds kept now (each holds its actor's model alive), for the 'VR: Growth:' line
  uint32_t vrWoundsLive();

}
