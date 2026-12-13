#pragma once

#include "vr_types.h"

#include <cstdint>
#include <memory>

namespace dxvk {

  /**
   * \brief Keeps the player's weapon drawn, without the draw and holster animations
   *
   * In VR the weapon is held in the right hand, so a holstered weapon only
   * hides it and the draw animation only delays the first shot. See
   * findings/weapon.md §7.
   *
   * - The draw and holster animations are skipped: the game's wait on the
   *   weapon section's Equip or Unequip group is reported as finished as
   *   soon as the group has started, so the game places the weapon itself.
   *   The holster animation still plays before sitting or sleeping, which
   *   wait for it to end.
   * - Holding the ready/reload control no longer holsters the weapon.
   * - Every frame in game, the player wants the weapon drawn again unless
   *   the game holsters it on purpose: using furniture (sitting, sleeping,
   *   including the walk up to it), fighting controls disabled by a script,
   *   dead. The game itself refuses to draw while swimming or aiming down
   *   the sights.
   * - The player holsters and draws the weapon with the hand, see
   *   VrHolsterHand: once holstered by the player it stays holstered until
   *   the player draws it, or until something draws it (the game, a
   *   script, an item used from the quick wheel), or until no weapon that
   *   can be holstered is equipped.
   *
   * Only used on the game's main thread.
   */
  class VrWeaponDrawn {

  public:

    ~VrWeaponDrawn();

    /**
     * \brief Redirects the equip wait and the holster control
     * \returns \c nullptr if the executable is not the supported version
     */
    static std::unique_ptr<VrWeaponDrawn> install();

    /**
     * \brief Draws the player's weapon if it is holstered without a reason
     *
     * Called once per frame while the game runs without a menu.
     */
    void update();

    /**
     * \brief Puts the player's weapon in its holster, with its put down sound
     */
    void holster();

    /**
     * \brief Takes the player's weapon out of its holster, with its pick up sound
     */
    void draw();

    /**
     * \brief Whether the player holstered the weapon and it stays so
     */
    bool playerHolstered() const {
      return m_playerHolstered;
    }

    /**
     * \brief Whether a script disabled the player's fighting controls (the game keeps the weapon away)
     */
    bool fightingDisabled() const;

    /**
     * \brief The equipped weapon's form and animation type
     *
     * \param [out] type Its animation type, -1 without a weapon
     * \returns The weapon (TESObjectWEAP*), or \c nullptr
     */
    static const uint8_t* equippedWeapon(int32_t& type);

    /// 07/11 (MODWVR's holster): the player's weapon out (GetWantWeaponDrawn)
    static bool weaponOut();

    /// 07/11: the player's action (high process +0x2EC): -1 none, 0 equip, 1 unequip
    static int32_t playerAction();

    /// 07/11 (MODWVR 0x101EAE40): put away at once, no sound of the mod's (SetWantWeaponDrawn false)
    void putAway();

    /// 07/11 (MODWVR 0x102559F0): a reload's action (9, 15 to 17) ended
    static void cancelReloadAction();

    /// 07/11: MODWVR's holster drives the weapon: the flag follows the game's (never drawn back by update())
    void followGame(bool out) {
      m_playerHolstered = !out;
    }

  private:

    VrWeaponDrawn() = default;

    bool m_loggedEquip     = false;
    bool m_loggedHolster   = false;
    bool m_loggedDraw      = false;
    bool m_loggedFurniture = false;

    bool m_playerHolstered = false;

    void playSound(bool pickUp) const;

    static uint32_t __fastcall equipWaitHook(
            uint8_t*              animData,
            void*                 unused,
            int32_t               section);

    static void __fastcall holsterInputHook(
            uint8_t*              actor,
            void*                 unused,
            bool                  drawn);

  };

  /// 02/11: asks for the player's weapon to be dropped in the world (on the game's main loop)
  void vrWeaponDropRequest(const void* form = nullptr, const VrVector3* at = nullptr);

  /// 02/11: from the game's main loop: drops the weapon asked for (its script compiled there)
  void vrWeaponDropOnMainLoop();

  /// 02/11: the last drop asked for could not be done (once)
  bool vrWeaponDropTakeFailed();

}
