#pragma once

#include <memory>

#include "vr_game_space.h"
#include "vr_sneak_rules.h"

namespace dxvk {

  /**
   * \brief How the player sneaks
   */
  struct VrSneakConfig {
    /// Sneak by crouching instead of with the sneak button
    bool           physical = false;
    /// 28/10: played seated (as LIME's): the right stick held down crouches, the head's height does not
    bool           seated   = false;
    /// 28/10: seated and crouched, the view this much lower than the game's sneaking (m)
    float          seatedDepth = 0.0f;
    VrCrouchConfig crouch;
  };

  /**
   * \brief Makes the player sneak by crouching
   *
   * With the sneak button (the default), the button toggles the game's
   * sneaking and the game lowers its camera, as with a gamepad: nothing is
   * done here.
   *
   * With the physical crouch, the button no longer sneaks. The game sneaks
   * while the head is held low (VrPhysicalCrouch), through the game's own
   * sneak control (VrSneakToggle), so that the game's checks, sounds and
   * HUD apply as for the button. The view already follows the head down,
   * so the camera is kept at the standing height while the game sneaks
   * (VrSneakCamera). See findings/sneak.md.
   *
   * Only used on the game's main thread.
   */
  class VrSneak {

  public:

    /**
     * \brief Checks the game's code
     * \returns \c nullptr if the executable is not the supported version
     */
    static std::unique_ptr<VrSneak> install();

    void setConfig(const VrSneakConfig& config);

    /**
     * \brief Whether the player sneaks by crouching
     */
    bool physical() const {
      return m_config.physical || m_config.seated;
    }

    /**
     * \brief Takes the head's height for a frame
     *
     * Called once per frame, before the next player update.
     *
     * \param [in] headHeight Height of the head in tracking space in
     *    metres, or \c nullptr when the head is not tracked
     * \param [in] inGame The game is played, with no menu open
     * \param [in] dt Duration of a frame in seconds
     */
    void update(const float* headHeight, bool inGame, float dt, bool stickDown = false);

    /**
     * \brief Whether the game's sneak control is held for the next player update
     */
    /// 07/11: lying down asked (the right stick pushed down twice): the view goes down near the floor
    void setLie(bool lie) {
      m_lie = lie;
    }

    /// 10/11: standing with the real crouch (the view lowered by the stick)
    bool standingCrouch() const {
      return m_config.physical && !m_config.seated;
    }

    /// 10/11: played seated (the right stick held down crouches)
    bool seatedPlay() const {
      return m_config.seated;
    }

    /// 10/11: the eyes over the player's feet this frame (m, the game's world), for lying down in any crouch mode
    void setEyesAbove(float metres) {
      m_eyesAbove    = metres;
      m_hasEyesAbove = std::isfinite(metres);
    }

    /// 10/11 (user: dying crouched or lying, born again inside the floor): the view's lowering taken back at once
    void resetLow() {
      m_lieDrop   = 0.0f;
      m_stickDrop = 0.0f;
    }

    bool holdsSneakControl() const {
      return m_holdsControl;
    }

    /// 09/12 (andar0912, d3d9.vrPhysicalSneakModwvr): MODWVR's physical sneak ran this frame (standing play, on foot): the
    /// button still sneaks (not swallowed), the head's height taps it
    bool modwvrActive() const {
      return m_modwvr;
    }

    /**
     * \brief Takes the camera the game computed for this frame
     *
     * Called once per frame, before adjustCamera.
     *
     * \param [in] pose The camera, or \c nullptr when it does not follow
     *    the player's head, such as in V.A.T.S. or on furniture
     * \param [in] dt Duration of a frame in seconds
     */
    void measureCamera(const VrGameCameraPose* pose, float dt);

    /**
     * \brief Raises a camera pose by what the game's sneaking lowered
     *
     * \param [in,out] pose Camera pose the game computed this frame
     */
    void adjustCamera(VrGameCameraPose& pose) const;

  private:

    VrSneak();

    VrSneakConfig    m_config;
    VrPhysicalCrouch m_crouch;
    VrSneakToggle    m_toggle;
    VrSneakCamera    m_camera;

    bool             m_holdsControl = false;
    bool             m_wasCrouched  = false;
    float            m_seatedDrop   = 0.0f;
    /// 07/11: standing, the right stick held down lowers the head (and the view) by this much (m)
    float            m_stickDrop    = 0.0f;
    bool             m_lie          = false;
    /// 10/11: lying, the view lowered by this much (m), in any crouch mode, to LieEyesAbove over the feet
    float            m_lieDrop      = 0.0f;
    float            m_eyesAbove    = 0.0f;
    /// 09/12 (andar0912): MODWVR's path this frame, and its button-sneak view lowering (m)
    bool             m_modwvr       = false;
    float            m_capDrop      = 0.0f;
    bool             m_hasEyesAbove = false;
    bool             m_loggedRaise  = false;

    static bool isSneaking(uintptr_t player);

  };

}
