#pragma once

#include <memory>

namespace dxvk {

  /**
   * \brief 05/11 (user, from df4l's v0.12.0): what holding a weapon with both hands brings from the game's aim
   *
   * - Precision: the game's spread as when it aims, without the aim's other animations and slower walk.
   * - The left hand on every pistol: those that skip the first-person aim animations (Hunting Revolver, laser pistol,
   *   alien blaster...) and fitted scope mods stayed on the animation that leaves the left arm off the weapon.
   * - No view jump with a scope: the game's sway came between the head's angles and the camera, and the head's rotation
   *   then counted twice.
   *
   * Each is checked against the game's calls on its own: one not found leaves the others working.
   */
  class VrSteadyAim {

  public:

    static std::unique_ptr<VrSteadyAim> install();

    ~VrSteadyAim();

    /**
     * \brief Sets whether the left hand holds the weapon or supports it
     */
    void setSteadied(bool steadied);

  private:

    VrSteadyAim() = default;

    static uint32_t __fastcall gunSkillAimHook(void* actor, void* unused);

    static uint32_t __fastcall useAimAnimsHook(const void* weapon, void* unused);

    static uint32_t __fastcall aimModScopeHook(const void* weapon, void* unused);

    static void __fastcall scopeWobbleHook(void* player, void* unused, float angle);

  };

}
