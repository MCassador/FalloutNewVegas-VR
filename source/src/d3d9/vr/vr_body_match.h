#pragma once

#include <string>

#include "vr_game_images.h"
#include "vr_paint_panel.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 28/10 (user, as LIME's: the eyes at the character's, the real floor the game's, calibrated once per
   *    player; up to four players): the active player's body, from the VR options page's profile
   */
  struct VrBodyMatch {
    /// The player calibrated: the eyes' height is no longer taken where the head was when the view was centred
    bool  calibrated     = false;
    /// Played seated: the heights stay the recentre's (the body is not matched)
    bool  seated         = false;
    /// Standing, the eyes this high over the real floor (m)
    float eyeHeight      = 0.0f;
    /// Arms out, the hands this high (m) and this far apart (m)
    float shoulderHeight = 0.0f;
    float span           = 0.0f;
    /// The guns' hand turned up by this (degrees, the right hand)
    float aimPitch       = 0.0f;
    /// The world's size the player chose (1 the game's)
    float worldSize      = 1.0f;
  };

  void vrSetBodyMatch(const VrBodyMatch& match);
  const VrBodyMatch& vrBodyMatch();

  /// The character's standing eyes over its feet (m), measured in the game
  constexpr float VrCharacterEyes = 1.685f;

  /**
   * \brief Tracking metres to the game's: the world's size times, calibrated and standing, the character's eyes over
   *    the player's (the real floor the game's), within 0.88 to 1.15
   */
  float vrBodyMatchScale();

  /**
   * \brief Where the hands' reach is drawn from: calibrated and standing, the arms stretched as far as the
   *    character's when the player's are (1 otherwise, 0.92 to 1.08)
   */
  float vrBodyMatchReach();

  /// 07/11 (the log: the head and both hands 46 cm higher at once): how far the runtime's floor moved since the start
  /// (m, + up); heights are measured without it
  float vrBodyFloorShift();
  void vrBodyAddFloorShift(float metres);

  /// 28/10: calibrated, standing, and the calibration plausible (the eyes not seated ones): the body is matched
  bool vrBodyMatched();

  /// 29/10: the arms out measured while playing (both hands level at the shoulders, held still), kept at the widest
  void vrMeasureArms(const VrInputState& input, float dt);

  /// 29/10: the player's arms out, grip to grip (m): the calibration's, else the widest measured, 0 if none
  float vrArmSpan();

  /**
   * \brief 29/10: under this head height over the floor (m) the player is seated: 72 % of the arms out, else 80 % of a
   *    standing calibration's eyes, else 1.30 m
   */
  float vrSeatedBelow();

  /**
   * \brief 29/11: over this head height (m) a player now seated is standing again: the profile's standing eyes less 20 cm
   *    (a seated calibration keeps them), else 10 cm over vrSeatedBelow(); never under vrSeatedBelow().
   *    With d3d9.vrPostureStandGuard False, vrSeatedBelow() (as before)
   */
  float vrStandUpAbove();

  /// 29/11: d3d9.vrPostureStandGuard
  void vrSetPostureStandGuard(bool on);

  /**
   * \brief 29/10: the drawn arm (shoulder joint to wrist) as long as the player's, from the arms out: the shoulders'
   *    joints this share of the span apart, the grip this far past the wrist (m)
   */
  constexpr float VrSpanShoulders = 0.23f;
  constexpr float VrGripPastWrist = 0.07f;

  /// The options page asked for a calibration, taken once
  void vrRequestCalibration();
  bool vrTakeCalibrationRequest();

  /// 28/10: a movie of the game (the new game's intro) is playing, see vrInstallMovieWatch
  bool vrMoviePlaying();
  bool vrInstallMovieWatch();

  /**
   * \brief Calibrates the player standing, then with the arms out, each pose held still for 1.5 s
   */
  class VrCalibration {

  public:

    struct Result {
      float eyeHeight      = 0.0f;
      float shoulderHeight = 0.0f;
      float span           = 0.0f;
      /// 29/10: taken seated (the eyes low for the arms): its arms kept, the game played seated
      bool  seated         = false;
    };

    void start();

    bool active() const {
      return m_step != Step::Off;
    }

    /**
     * \brief Takes a frame
     *
     * \param [in] input Head and controllers in tracking space
     * \param [in] dt Frame time (s)
     * \param [out] text What to tell the player
     * \param [out] progress How far the pose was held, 0 to 1, or below 0 for none
     * \param [out] result The measures, when it ended this frame
     * \param [out] finished Whether it ended this frame
     * \returns Whether something is shown
     */
    bool update(const VrInputState& input, float dt, std::string& text, float& progress, Result& result, bool& finished);

  private:

    enum class Step { Off, Standing, Arms, Done };

    Step      m_step     = Step::Off;
    float     m_held     = 0.0f;
    float     m_shown    = 0.0f;
    VrVector3 m_last[3]  = { };
    double    m_sums[3]  = { };
    uint32_t  m_samples  = 0;
    Result    m_result;
    std::string m_message;
    /// 18/11: a standing take that came out under 1.45 m (seated?), kept to be confirmed by the next one; and whether it was: then the result is a seated one
    float     m_lowEyes     = 0.0f;
    bool      m_forceSeated = false;

    void restartHold();

  };

  /**
   * \brief A message with a ring in front of the head: the calibration's steps, skipping the intro
   */
  class VrNotice {

  public:

    VrNotice(VrPainter& painter, IVRBackend& backend, VrGameImages& images);

    void show(const VrPose& head, const std::string& text, float progress);

    void hide();

  private:

    VrPaintPanel  m_panel;
    VrPaintList   m_list;
    VrGameImages& m_images;
    std::string   m_text;
    int32_t       m_step   = -2;
    bool          m_failed = false;

  };

}
