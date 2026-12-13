#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * \brief 06/12 (user, plays SEATED: "when I stood up my character got higher off the ground"; log 061341-sessao: the eyes 1.6-1.8 m
   *        over the character's root seated, 1.93-2.16 m for the minutes he stood, MARK #1 headset 140 cm against 116 cm seated).
   *        Without a usable calibration (his saved eyes 1.27 m are a seated take, ignored) the reference's height is the head's at
   *        the recentre, so the eyes are the game's camera + (the head now - the head then): standing up added his whole rise.
   *        Now the reference is moved (never the body): the real head over his seated baseline by vrSeatedStandRiseCm (20 cm) for
   *        1.5 s = standing, the reference raised by his standing head's height over the seated one (the view at the character's
   *        standing eyes, as seated); back within 10 cm of the seated baseline for 2 s (or under it + 10 cm for 8 s) = seated
   *        again; both eased over ~0.5 s. A real crouch while standing still crouches (the lift is held, not following the head).
   *        Only on foot in the game with no calibration in use; in vehicles, menus or lying it is held as it is.
   *        d3d9.vrSeatedStandAuto (True); VR menu > Corpo > "Jogar: sentado / em pé" (Automático / Sentado / Em pé), saved as
   *        vr_options.ini SeatedStand. Logs 'VR: Body: seated -> standing', 'VR: Body: standing -> seated', 'VR: Stats posture'.
   */
  void vrSetSeatedStandAuto(bool on, float riseCm);

  bool vrSeatedStandAuto();

  /// 0 automatic, 1 seated (as before 06/12), 2 standing
  void vrSeatedStandSetMode(uint32_t mode, const char* from);

  uint32_t vrSeatedStandMode();

  /**
   * \brief The renderer's updateBodyMatch, once a frame after the reference's height is set
   *
   * \param [in] calibrated A calibration in use (the reference anchored to its eyes) or one being taken: nothing done
   * \param [in] canDetect Head tracked, in the game, on foot, not lying: the posture may switch; else it is held
   * \param [in] headY The head's height in the tracking space (m)
   * \param [in] floorShift vrBodyFloorShift()
   * \param [in] referenceY The reference's height now (with the lift this made last frame)
   * \param [in] viewHeight The recentre's lowering of the reference (d3d9.vrViewHeight)
   * \returns The reference's height to use
   */
  float vrSeatedStandFrame(bool calibrated, bool canDetect, float headY, float floorShift, float referenceY, float viewHeight);

}
