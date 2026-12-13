#pragma once

#include <cstdint>
#include <memory>

#include "vr_game_space.h"
#include "vr_turn_input.h"

namespace dxvk {

  /**
   * \brief The head's pitch in the game's convention (positive looking down), radians, if the head is tracked
   */
  bool vrHeadPitch(float& pitch);

  /// 12/11: what the turning stick has turned the player since the last call (radians, the game's heading sign); false when none
  bool vrHeadLookTakeStickTurn(float& turn);
  /// 01/12: the same, left in place (the body-turn controller reads it before the lying body takes it)
  float vrHeadLookPeekStickTurn();
  /// 09/12 (andar0912): the turns since the last call, for the room's anchor turned about the head (radians, the game's heading sign)
  float vrHeadLookTakePivotTurn();

  /// 12/11: for the log: the body heading (the stick's) and the head's yaw in the reference, both in the game's heading sign, radians
  void vrHeadLookAngles(float& bodyHeading, float& headYaw);

  /// 30/11 (diagnostic): the turning stick's turns counted (snap or smooth step) and the last one (radians, + = right)
  void vrHeadLookTurnDiag(uint32_t& count, float& last);

  /// 22/11 (MODWVR 1.1.7): d3d9.vrDialogueTurn: in a dialogue the turning stick turns the view (no limit), around the eyes
  void vrSetDialogueTurn(bool on);
  bool vrDialogueTurnEnabled();

  /// 22/11: the dialogue (DialogMenu 0x3F1) is the menu on top (the game's IsTopMenu, 0x702450)
  bool vrDialogueOnTop();

  /**
   * \brief Makes the player look where the head looks
   *
   * The game aims, activates and moves along the player's heading and look
   * angle. Right after the game's own look handler has run in the player
   * update, the heading is set to the body heading plus the head's yaw, and
   * the look angle to the head's pitch. Movement then follows the head, and
   * so do shots and the crosshair.
   *
   * The body heading is what the turning stick changes. Any other change of
   * the heading, such as the mouse or a script, is kept as a body turn too.
   *
   * The game builds its camera from that heading and pitch, so the head's
   * rotation is already in it. The eyes are placed on a level camera facing
   * the body heading instead, see \ref adjustCamera.
   *
   * Dialogues do not turn the player towards the speaker while the head
   * is tracked: the user looks at the speaker by turning their head.
   *
   * The game keeps control of the heading while VATS runs, while the player
   * uses furniture (from the activation to getting up), is dead or has the
   * look control disabled.
   */
  class VrHeadLook {

  public:

    ~VrHeadLook();

    /**
     * \brief Hooks the player's look handler
     *
     * \param [in] turn How the turning stick turns
     * \returns \c nullptr if the executable is not the supported version
     */
    static std::unique_ptr<VrHeadLook> install(const VrTurnConfig& turn);

    /**
     * \brief Takes the latest head pose and turning stick
     *
     * Called once per frame, before the next player update.
     *
     * \param [in] headInReference Head pose relative to the recenter
     *    reference, or \c nullptr when the head is not tracked
     * \param [in] turnStick Horizontal deflection of the turning stick
     * \param [in] dt Duration of a frame in seconds
     */
    void update(const VrPose* headInReference, float turnStick, float dt);

    /**
     * \brief Changes how the turning stick turns
     */
    void setTurnConfig(const VrTurnConfig& turn) {
      m_turn.setConfig(turn);
    }

    /**
     * \brief Replaces the game's camera rotation by the body's
     *
     * Only while the heading and look angle are still the ones written
     * from the head. The position is turned back around the player's
     * position by the head's yaw, as the game turned it with the body.
     *
     * \param [in,out] pose Camera pose the game computed
     * \returns \c true if the pose was changed
     */
    bool adjustCamera(VrGameCameraPose& pose) const;

    /// 22/11 (MODWVR 1.1.7, d3d9.vrDialogueTurn): a dialogue is open: the turning stick turns the view, not the player
    void setDialogue(bool open) {
      m_dialogue = open;
    }

    /**
     * \brief Actor the dialogue focused on since the last call
     *
     * The dialogue menu focuses on its speaker at each of its updates,
     * which run before the frame is drawn.
     *
     * \returns The game's actor (MobileObject*), or \c nullptr if no
     *    dialogue was updated since the last call
     */
    void* takeDialogueSpeaker() {
      void* speaker = m_dialogueSpeaker;
      m_dialogueSpeaker = nullptr;
      return speaker;
    }

  private:

    explicit VrHeadLook(const VrTurnConfig& turn);

    VrTurnInput  m_turn;
    VrHeadAngles m_head;
    bool         m_hasHead     = false;
    float        m_pendingTurn = 0.0f;
    bool         m_titanHeading = false;

    // What the last player update wrote, while the head drives the look
    bool         m_active         = false;
    float        m_writtenHeading = 0.0f;
    float        m_writtenPitch   = 0.0f;
    float        m_bodyHeading    = 0.0f;

    bool         m_loggedActive   = false;
    uint32_t     m_kickLogs       = 0;

    void*        m_dialogueSpeaker = nullptr;

    // 22/11: in a dialogue, the view turned by the stick around the eyes' base (radians, the game's heading sign); given to the
    // player's heading once the dialogue is over and the head drives the look again
    bool         m_dialogue      = false;
    float        m_dialogueYaw   = 0.0f;
    float        m_dialogueIdle  = 0.0f;
    uint32_t     m_dialogueLogs  = 0;

    static uint32_t __fastcall lookHook(
            uint8_t*              player,
            void*                 unused,
            float                 dt,
            uint32_t              arg1,
            void*                 moveFlags,
            uint32_t              arg3);

    static void __fastcall focusHook(
            uint8_t*              player,
            void*                 unused,
            void*                 actor,
            float                 blend,
            uint32_t              skipTurn);

    void applyLook(uint8_t* player);

    bool adjustBodyCamera(VrGameCameraPose& pose) const;

    static bool headControlsLook(uint8_t* player);

  };

}
