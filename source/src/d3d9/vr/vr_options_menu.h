#pragma once

#include <vector>

#include <string>

#include <functional>

#include "vr_options.h"

namespace dxvk {

  /**
   * \brief Adds a "VR" page to the game's Settings menu
   *
   * The game builds each page of its Settings menu (Gameplay, Display,
   * Audio, Controls) from a list of option objects. The page added here
   * is built the same way: an entry "VR" in the Settings list, after
   * Controls, that shows the options carrying the page's mask. The page
   * looks and works like the game's own pages, including the cursor
   * driven by the controllers' lasers. See findings/options-menu.md.
   *
   * The page has five options: snap or smooth turning, the speed of
   * smooth turning, how large the Pip-Boy grows while it is open,
   * whether the weapons are reloaded with the hands, and whether the
   * player sneaks with the stick click or by crouching.
   * After the VR entry, a Console entry opens the game's console; it is
   * only in the pause menu's Settings list, not in the main menu's.
   *
   * Only used on the game's main thread.
   */
  /**
   * \brief 02/11: a VR option for the VR menu in tabs (vr_quick_menu): its tab, its name, its values' names (the
   *    game's code page), its value now and how it is changed (saved and applied as the game's VR page does)
   */
  struct VrMenuItem {
    std::string                     tab;
    std::string                     label;
    std::vector<std::string>        values;
    std::function<uint32_t()>       get;
    std::function<void(uint32_t)>   set;
    /// 29/11: stops at the first and last value instead of wrapping round (d3d9.vrMenuBodyNoWrap)
    bool                            noWrap = false;
    /// 06/12 (the menu slimmed, menu-vr-enxugar.md): 0 the simple menu, 1 the complete one only, 2 not in the menu (its value still read)
    uint8_t                         level = 0;
  };

  /// 06/12: the 'Menu: simples / completo' row asks the open menu to be built again (true once)
  bool vrOptionsMenuRebuildWanted();

  /// 06/12: d3d9.vrMenuDevRows: the removed image rows (FSR 3.1, external upscaler) shown again for the session, in the complete menu
  void vrSetMenuDevRows(bool on);

  /// 29/11: d3d9.vrMenuBodyNoWrap
  void vrSetMenuBodyNoWrap(bool on);
  bool vrMenuBodyNoWrap();

  /// 02/11: the VR options, by tab
  std::vector<VrMenuItem> vrOptionsMenuItems();

  /// The VR menu's language is English (else Portuguese)
  bool vrOptionsMenuEnglish();

  /// 08/11: the XRE Vertibird's cabin, a percentage of its size in the game
  uint32_t vrOptionsVertibirdCabin();
  bool vrOptionsVertibirdFree();

  /// 09/11: which airframe: 0 the mod's, 1 and 2 ours
  uint32_t vrOptionsVertibirdModel();
  /// 05/12: the personal helicopters 12/13: their NIFs in Data (MO2's mod) - otherwise the Vertibird and no row (true below 12)
  bool vrOptionsVertibirdModelPresent(uint32_t model);
  /// 05/12 build A: the helicopters' rows as chosen (-1 = never): 0 flight model, 1 stick in the hands, 2 sensitivity %, 3 nose inverted,
  /// 4 (A2) levelling with the stick let go (0 off, 1 slow, 2 fast)
  int32_t vrOptionsHeliChoice(uint32_t which);
  /// 05/12: the personal jet's rows as chosen (-1 = not chosen): 0 stick in the hands, 1 sensitivity %, 2 inverted nose, 3 automatic VTOL
  int32_t vrOptionsJetChoice(uint32_t which);
  /// 05/12 B: the personal tanks' rows as chosen (-1 = never): 0 aim, 1 stick mode, 2 third person, 3 seat button, 4 crew dies, 5 HUD size,
  /// 6 HUD height, 7 HUD on
  int32_t vrOptionsTankChoice(uint32_t which);
  /// 05/12 E: the player's turning is smooth (the VR menu's Smooth turn): the tanks' right stick then turns smoothly, else by steps
  bool vrOptionsSmoothTurn();

  /**
   * \brief The chosen Vertibird's airframe, the same for the player's parked and flown one and the other's; null for the mod's original
   */
  const char* vrOptionsVertibirdAirframe();

  /// 20/11: the model the P-51 is drawn as (nullptr: itself)
  const char* vrOptionsPlaneModel();

  /// 29/11: the model the Halo Warthog is drawn as (nullptr: itself)
  const char* vrOptionsCarModelPath();
  /// 30/11: 0 the Warthog itself, 1 the Barbie car, 2 the buggy
  uint32_t vrOptionsCarModelIndex();

  /// 20/11: the chosen model's lift over the eyes, metres (0 with the P-51 itself)
  float vrOptionsPlaneLift();

  /// 20/11: the chosen model's size (1 = as modelled) and its seat's depth under the eyes (m), to grow it round the seat
  float vrOptionsPlaneSize();
  /// 21/11: 1 the Stearman, 2 the Maule, 3 the biplane
  uint32_t vrOptionsPlaneIndex();
  const char* vrOptionsPlaneModelOf(uint32_t model);   // 21/11: another player's airplane
  float vrOptionsPlaneSeatDepth();

  /// 20/11: the chosen model's wheels' bottom under its eyes as modelled (game units)
  float vrOptionsPlaneWheelBelow();

  /// 20/11: the chosen model is the Stearman (its own seat for the body)
  bool vrOptionsPlaneIsStearman();

  /// 20/11: the chosen model moved back round the eyes (m): the Stearman's seat lies ahead of its eye point
  float vrOptionsPlaneEyeForward();

  /**
   * \brief The chosen cockpit's model, the same for the player's aircraft (flown and parked) and the other's
   */
  const char* vrOptionsVertibirdCockpit();

  /// 10/11 (user: "each aircraft's colours its own"): the cockpit option's value; the files of a given model and cockpit
  uint32_t vrOptionsVertibirdCockpitChoice();
  const char* vrOptionsVertibirdAirframeOf(uint32_t model);
  const char* vrOptionsVertibirdCockpitOf(uint32_t model, uint32_t cockpit);

  /// 09/11: the VR menu's "Blood on the screen"
  bool vrOptionsBloodOnScreen();
  /// 24/11: 'Sangue estilo MODWVR' (our gore) and 'Gotas de sangue' (0 high, 1 medium, 2 low, 3 off)
  bool vrOptionsModwvrBlood();
  uint32_t vrOptionsBloodDrops();

  /// 17/11: the VR menu's "Troca de arma": 0 holsters only, 1 the wheel only (no holsters), 2 both (the default)
  uint32_t vrOptionsWeaponSwap();

  /// 17/11: the VR menu's "Coronhada" (the gun swung hits what it strikes) and "Defesa com a arma" (the gun across a melee swing parries it)
  bool vrOptionsGunBash();
  bool vrOptionsGunParry();
  /// 06/12: the VR menu's 'Luneta: estabilizar a mira' (0 off, 1 light, 2 medium, 3 strong)
  uint32_t vrOptionsScopeSteady();
  bool vrOptionsPipBoyInFront();

  /// 10/11: lying down by the right stick (0), for real with the body tracked (1), or both (2)
  uint32_t vrOptionsLieMode();

  /// 10/11: lying, the view's height over the floor (m) and how far along the body towards the feet (m, negative: back)
  float vrOptionsLieEyeHeight();
  float vrOptionsLieEyeAhead();

  /// 10/11: lying and moving, the legs' pace and their sideways share (0 to 1)
  float vrOptionsLieLegSpeed();
  float vrOptionsLieLegSide();

  /// 09/11: the co-op's voices on, and the microphone's gate (0 sensitive to 2)
  bool vrOptionsCoopVoice();

  /// 14/11: 'BT: Dispensar' asks for a second press within 4 s (d3d9.vrTitanDismissConfirm, True)
  void vrSetTitanDismissConfirm(bool on);

  /// 10/11: the co-op's parts (12/11: no menu rows any more, always on; the ini keys stay)
  bool vrOptionsNetPose();
  bool vrOptionsNetNpcPhysics();
  bool vrOptionsNetLetPull();
  /// 12/11: the Online tab's "Nome em cima do outro" (the other player's name over his head)
  bool vrOptionsNetNameTags();
  uint32_t vrOptionsVoiceGate();

  /// 09/11: the VR menu's test pilot: 0 goes by himself when the player takes off, 1 takes off and flies, 2 lands and gets out, 3 duels the player
  uint32_t vrOptionsNetBotMode();

  /// 06/11: words shown to the player in the language chosen in the VR menu (given in Portuguese)
  std::string vrMenuWords(const char* portuguese);
  /// The same as a pointer that stays (the given text itself when it stays in Portuguese)
  const char* vrMenuWordsKept(const char* portuguese);

  class VrOptionsMenu {

  public:

    /// Called when the player changes an option, with all the options
    using ChangedFn = std::function<void(const VrOptions&)>;

    /// Called when the player chooses the Console entry
    using ConsoleFn = std::function<void()>;

    /**
     * \brief Hooks the creation of the start menu's options
     *
     * The page shows the options it is given and tells \c onChanged what
     * the player picks. Nothing is stored here: the caller owns the
     * options and decides what a change does.
     *
     * \param [in] options Current values of the options
     * \param [in] onChanged Called after each change
     * \param [in] onConsole Called when the Console entry is chosen
     * \returns \c false if the executable is not the supported version
     */
    static bool install(const VrOptions& options, ChangedFn onChanged, ConsoleFn onConsole);

    /// 28/10: the calibration's measures, kept in the player's profile (and saved)
    static void setCalibration(float eyeHeight, float shoulderHeight, float span);

    /// 29/10: the posture found from the head (seated, or standing as the player chose to crouch), saved
    static void setSeated(bool seated);
    static bool seated();

  };

}
