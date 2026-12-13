#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * \brief 08/12 (crash0812b, crash 0x00CFE112): our own TESObjectWEAP::Fire calls made OUTSIDE the game's Havok step
   *
   * The exterior Havok step (TES::UpdateCellAnimations 0x00453550 -> bhkWorld::Update) runs on the game's AI thread 2 while the eyes are drawn
   * ('havok_steps_other' in 'VR: Stats' of the perf probe; 'havok_steps_main=0' in the session of the crash), inside the game's own critical
   * section at 0x011C3D84 (TES::LockHavokUpdateMT 0x00453860: EnterCriticalSection / LeaveCriticalSection around UpdateManagedNodes; the
   * exe uses that section nowhere else). The game itself never fires a weapon in that time; FNVVR does: the second gun (vr_offhand) and the
   * hand throw (vr_hand_throw) call TESObjectWEAP::Fire from the renderer. An automatic weapon's Fire calls ExpelShellCasing (0x00524DB0) ->
   * new BSTempEffectDebris -> InitHavok (0x00683190) -> bhkWorld::AddObject: Havok bodies added to the world the AI thread is stepping.
   *
   * d3d9.vrHavokFireLock (True): our Fire calls hold that same section (TryEnter, waited up to 8 ms, else as before): the step and our shot
   * never overlap. False: the section only tried and let go (the measurement without the change).
   * Lines: 'VR: Havok fire lock: ...' (the start, and the first 40 shots that found the step running) and 'VR: Stats havok_fire:' every 5 s
   * with shots.
   */
  void vrHavokFireLockConfigure(bool on);

  class VrHavokFireLock {
  public:
    explicit VrHavokFireLock(const char* who);
    ~VrHavokFireLock();

    VrHavokFireLock(const VrHavokFireLock&) = delete;
    VrHavokFireLock& operator=(const VrHavokFireLock&) = delete;

  private:
    bool m_held = false;
  };

}
