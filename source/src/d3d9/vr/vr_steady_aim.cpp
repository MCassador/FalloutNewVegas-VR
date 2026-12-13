#include <atomic>
#include <cstdint>

#include "../../util/log/log.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_steady_aim.h"
#include "vr_scope.h"

namespace dxvk {

  namespace {

    // Actor::GetIronSights, __thiscall: the call giving the aim state to the spread in Actor::GetGunSkill
    constexpr uintptr_t ActorGetIronSights           = 0x008BBC10;
    constexpr uintptr_t GunSkillIronSightsCallSite   = 0x008B0FBF;
    // TESObjectWEAP::GetUse1PISAnims, __thiscall, false with flags1 bit 0x40: the calls in Actor::AdjustGroupIDForAiming
    // and Actor::SetIronSights choose the first-person aim group, the only one putting the left hand on a pistol
    constexpr uintptr_t WeaponUseFirstPersonAimAnims = 0x008B2BF0;
    constexpr uintptr_t AimGroupAnimsCallSite        = 0x008B2BA2;
    constexpr uintptr_t IronSightsAnimsCallSite      = 0x008BBB2E;
    // TESObjectWEAP::HasModScope, __thiscall: the call in Actor::SetIronSights keeping a fitted scope mod's aim group
    constexpr uintptr_t WeaponHasModScope            = 0x004AD030;
    constexpr uintptr_t IronSightsModScopeCallSite   = 0x008BBB4A;
    // MobileObject::ModLooking and ModHeading, __thiscall (angle): PlayerCharacter::AddGunWobble's sway with a scope
    constexpr uintptr_t PlayerModLooking             = 0x00931E50;
    constexpr uintptr_t ScopeWobbleLookingCallSite   = 0x009634A5;
    constexpr uintptr_t PlayerModHeading             = 0x00931D30;
    constexpr uintptr_t ScopeWobbleHeadingCallSite   = 0x009634C9;

    using IronSightsFn = uint32_t (__fastcall*)(void* actor, void* unused);
    using WeaponTestFn = uint32_t (__fastcall*)(const void* weapon, void* unused);

    std::atomic<bool> g_installed { false };
    std::atomic<bool> g_steadied  { false };
    bool g_loggedPrecision = false;
    bool g_loggedAnims     = false;

  }


  VrSteadyAim::~VrSteadyAim() {
    // The redirected calls stay in place and fall through to the game's behaviour
    g_installed = false;
    g_steadied  = false;
  }


  std::unique_ptr<VrSteadyAim> VrSteadyAim::install() {
    using Memory = VrGameMemory;
    std::unique_ptr<VrSteadyAim> aim(new VrSteadyAim());

    if (Memory::callsTo(GunSkillIronSightsCallSite, ActorGetIronSights)) {
      Memory::redirectCall(GunSkillIronSightsCallSite, ActorGetIronSights, reinterpret_cast<const void*>(&VrSteadyAim::gunSkillAimHook));
      Logger::info("VR: A weapon held with both hands will have the precision of the game's aim");
    } else {
      Logger::warn("VR: The call of the gun skill's aim state was not found, two hands bring no precision");
    }

    if (Memory::callsTo(AimGroupAnimsCallSite, WeaponUseFirstPersonAimAnims)
     && Memory::callsTo(IronSightsAnimsCallSite, WeaponUseFirstPersonAimAnims)
     && Memory::callsTo(IronSightsModScopeCallSite, WeaponHasModScope)) {
      Memory::redirectCall(AimGroupAnimsCallSite, WeaponUseFirstPersonAimAnims, reinterpret_cast<const void*>(&VrSteadyAim::useAimAnimsHook));
      Memory::redirectCall(IronSightsAnimsCallSite, WeaponUseFirstPersonAimAnims, reinterpret_cast<const void*>(&VrSteadyAim::useAimAnimsHook));
      Memory::redirectCall(IronSightsModScopeCallSite, WeaponHasModScope, reinterpret_cast<const void*>(&VrSteadyAim::aimModScopeHook));
      Logger::info("VR: Every pistol takes the aim animation while the left hand supports it");
    } else {
      Logger::warn("VR: The calls choosing the aim animation were not found, some pistols leave the left hand off");
    }

    if (Memory::callsTo(ScopeWobbleLookingCallSite, PlayerModLooking)
     && Memory::callsTo(ScopeWobbleHeadingCallSite, PlayerModHeading)) {
      Memory::redirectCall(ScopeWobbleLookingCallSite, PlayerModLooking, reinterpret_cast<const void*>(&VrSteadyAim::scopeWobbleHook));
      Memory::redirectCall(ScopeWobbleHeadingCallSite, PlayerModHeading, reinterpret_cast<const void*>(&VrSteadyAim::scopeWobbleHook));
      Logger::info("VR: The game's scope sway no longer turns the view");
    } else {
      Logger::warn("VR: The calls of the scope's sway were not found, the view may jump with a braced scope");
    }

    g_installed = true;
    return aim;
  }


  void VrSteadyAim::setSteadied(bool steadied) {
    g_steadied = steadied;
  }


  uint32_t __fastcall VrSteadyAim::gunSkillAimHook(void* actor, void* unused) {
    uint32_t aiming = reinterpret_cast<IronSightsFn>(ActorGetIronSights)(actor, nullptr) & 0xFF;

    // 06/11: a scope at the eye held by one hand aims too (the gun's sway at the aimed size)
    if (aiming || !g_installed || !(g_steadied || vrScopeSighting()) || actor != *reinterpret_cast<void* const*>(VrGame::Player))
      return aiming;

    if (!g_loggedPrecision) {
      g_loggedPrecision = true;
      Logger::info("VR: A weapon held with both hands has the precision of the game's aim");
    }

    return 1;
  }


  uint32_t __fastcall VrSteadyAim::useAimAnimsHook(const void* weapon, void* unused) {
    // Weapons with a scope or a sight of their own skip the aim animations, where a flat screen shows no arms anyway.
    // Both calls are for the player only
    if (g_installed && g_steadied) {
      if (!g_loggedAnims) {
        g_loggedAnims = true;
        Logger::info("VR: The aim animation is asked for while the left hand is on the weapon");
      }

      return 1;
    }

    return reinterpret_cast<WeaponTestFn>(WeaponUseFirstPersonAimAnims)(weapon, nullptr);
  }


  uint32_t __fastcall VrSteadyAim::aimModScopeHook(const void* weapon, void* unused) {
    // A fitted scope mod would keep the animation already playing until a shot
    if (g_installed && g_steadied)
      return 0;

    return reinterpret_cast<WeaponTestFn>(WeaponHasModScope)(weapon, nullptr);
  }


  void __fastcall VrSteadyAim::scopeWobbleHook(void* player, void* unused, float angle) {
    // The head alone turns the view. This sway comes after the head's angles are written and before the camera is
    // placed, so VrHeadLook would take it for something else turning the player and give up the head's camera
  }

}
