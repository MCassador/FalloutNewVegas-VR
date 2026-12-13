#include "vr_net.h"
#include "vr_nvcoop_bridge.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_aircraft.h"
#include "vr_comfort_settings.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_options_menu.h"
#include "vr_weapon_hand.h"
#include "vr_warthog_diag.h"

namespace dxvk {

  namespace {

    using SetKillCamModeFn = void (__thiscall*)(uintptr_t player, int32_t mode);

    using SetFirstPersonFn = void (__thiscall*)(uintptr_t player, uint8_t first);

    // 09/11 (user: "taking shots the screen sort of shakes: leave only the blood on the screen"): what a hit does to the screen is one image space modifier, GetHit (0x162:
    // a radial blur for 0.4 s, on each hit and near miss), and a head crippled by them another, ImageSpaceConcussion (0x164: 11 s of blur, double vision and red). The game
    // asks for them through getters that keep the form they found here: they are left a modifier of the game's own that changes nothing on the screen (0x19CEC: no blur, no tint,
    // every colour as it is). The blood is another thing, a shader of its own, as are explosions'. That one never ended (not animated): told to, by its data's first byte
    constexpr uintptr_t GetHitEffectKept     = 0x011C9700;
    constexpr uintptr_t ConcussionEffectKept = 0x011C9704;
    constexpr uintptr_t ExplosionEffectKept  = 0x011C9708;
    constexpr uint32_t  GetHitEffectForm     = 0x000162;
    constexpr uint32_t  NeutralEffectForm    = 0x019CEC;
    constexpr uintptr_t EffectAnimated       = 0x20;
    constexpr uintptr_t FormTypeAt           = 0x04;

    // 09/11 (user, with prints: "not gone from my first-person camera: THIS effect": the world smeared from a point with ghost copies; GetHit was already out, the log says): any
    // modifier's radial blur ends in one effect of the game's. The INI settings bDoRadialBlur and bDoMotionBlur ([Imagespace]), off for good as the Titan's since 27/10. The blood
    // (bBloodSplatterEnabled, bCustomSplatterEnabled) is the VR menu's to choose. Their objects: vtable 0x01017720, the value's byte at +4. Piloting a Titan its own code has them
    constexpr uintptr_t IniSettingVtable     = 0x01017720;
    constexpr uintptr_t BlurSettings[2]      = { 0x011F9688, 0x0120249C };
    constexpr uintptr_t BloodSettings[2]     = { 0x011C784C, 0x011C77F4 };

    void setIniBool(uintptr_t setting, bool on) {
      if (VrGameMemory::readable(setting, 8) && *reinterpret_cast<const uintptr_t*>(setting) == IniSettingVtable)
        *reinterpret_cast<uint8_t*>(setting + 4) = on ? 1 : 0;
    }

    // 27/10: PlayerCharacter's setter of both the view it is in (b3rdPerson, +0x64A) and the one it asks for (+0x64C),
    // __thiscall with the bool (ret 4), checked by its first bytes
    using SetThirdPersonFn = void (__thiscall*)(uintptr_t player, uint8_t third);
    constexpr uintptr_t SetThirdPerson = 0x005C4210;
    constexpr uint8_t   SetThirdPersonPrologue[] = {
      0x55, 0x8B, 0xEC, 0x51, 0x89, 0x4D, 0xFC, 0x8B, 0x45, 0xFC, 0x8A, 0x4D, 0x08, 0x88, 0x88, 0x4C, 0x06, 0x00, 0x00,
    };
    constexpr uint32_t ThirdPersonFrames = 30;

    // Actor::IsDead, __thiscall with a bool, returns a bool in AL
    using IsDeadFn = uint32_t (__thiscall*)(uintptr_t actor, uint32_t notEssential);

    // 25/10 (user: the slow motion only for me, shorter): the kill camera's start, its call in the game's death
    // handling (the killer at [ebx+8] there), and its time (fKillCameraTime: the GameSetting's value at +4, its
    // name at +8)
    constexpr uintptr_t KillCamStart         = 0x0093E530;
    constexpr uintptr_t KillCamStartSite     = 0x0089F419;
    constexpr uintptr_t KillCameraTime       = 0x011D00FC;
    constexpr uintptr_t KillCameraTimeName   = 0x010586EC;
    constexpr float     KillCameraSeconds    = 1.5f;

  }


  // The gate, in the place of the kill camera's start: the killer still in EBX's record at the call; only the
  // player's kills go on to it (the arguments and the return untouched), others return as it would (ret 0x10)
  extern "C" volatile long g_vrKillCamSkips;
  volatile long g_vrKillCamSkips = 0;
  extern "C" void vrKillCamGate();

  asm(
    ".text\n"
    ".globl _vrKillCamGate\n"
    "_vrKillCamGate:\n"
    "  movl 8(%ebx), %eax\n"
    "  cmpl 0x011DEA3C, %eax\n"
    "  jne 1f\n"
    "  movl $0x0093E530, %eax\n"
    "  jmp *%eax\n"
    "1:\n"
    "  lock incl _g_vrKillCamSkips\n"
    "  ret $0x10\n");


  std::unique_ptr<VrComfortSettings> VrComfortSettings::install() {
    bool found = VrGameMemory::matches(VrGame::AutoVanityCheckSite,
        VrGame::AutoVanityCheck, sizeof(VrGame::AutoVanityCheck))
      && VrGameMemory::matches(VrGame::KillCamModeStoreSite,
        VrGame::KillCamModeStore, sizeof(VrGame::KillCamModeStore))
      && VrGameMemory::matches(VrGame::SetKillCamModeCallback,
        VrGame::SetKillCamModeCallbackPrologue, sizeof(VrGame::SetKillCamModeCallbackPrologue))
      && VrGameMemory::matches(VrGame::SetFirstPerson,
        VrGame::SetFirstPersonPrologue, sizeof(VrGame::SetFirstPersonPrologue))
      && VrGameMemory::matches(VrGame::TempThirdPersonReadSite,
        VrGame::TempThirdPersonRead, sizeof(VrGame::TempThirdPersonRead))
      && VrGameMemory::readable(VrGame::VatsCameraState, sizeof(uint32_t))
      && VrGameMemory::readable(VrGame::DisableAutoVanitySetting + VrGame::SettingValue, sizeof(uint8_t))
      && VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t));

    if (!found)
      return nullptr;

    *reinterpret_cast<uint8_t*>(VrGame::DisableAutoVanitySetting + VrGame::SettingValue) = 1;
    Logger::info("VR: The idle third-person camera is turned off");

    // 25/10: the kill camera for the player's own kills only
    if (VrGameMemory::redirectCall(KillCamStartSite, KillCamStart, reinterpret_cast<const void*>(&vrKillCamGate)))
      Logger::info("VR: The kill camera's slow motion only for the player's own kills (not his companions' nor BT's)");
    else
      Logger::warn("VR: The kill camera's start is not where it was found, companions' kills keep their slow motion");

    return std::unique_ptr<VrComfortSettings>(new VrComfortSettings());
  }


  void VrComfortSettings::update(bool inGame) {
    uintptr_t player = *reinterpret_cast<const uintptr_t*>(VrGame::Player);

    if (!player)
      return;

    if (inGame) {
      keepFirstPerson(player);
      removeHitEffects();
    }

    // 25/10: its slow motion shorter (the setting checked by its name first)
    if (VrGameMemory::readable(KillCameraTime, 12)
     && *reinterpret_cast<const uintptr_t*>(KillCameraTime + 8) == KillCameraTimeName) {
      float& seconds = *reinterpret_cast<float*>(KillCameraTime + 4);

      if (seconds != KillCameraSeconds) {
        Logger::info(str::format("VR: The kill camera's slow motion from ", seconds, " s to ", KillCameraSeconds, " s"));
        seconds = KillCameraSeconds;
      }
    }

    long skips = g_vrKillCamSkips;

    if (skips != m_killCamSkips) {
      if (m_killCamSkips < 5)
        Logger::info(str::format("VR: A companion's kill left without the slow motion (", skips, " so far)"));

      m_killCamSkips = skips;
    }

    int32_t mode = *reinterpret_cast<const int32_t*>(player + VrGame::PlayerKillCamMode);

    if (mode == VrGame::KillCamPlayer)
      return;

    // 11/11 (the audit: in co-op New Vegas Co-op turns it off and we on, every frame: 63 000 lines in its log): left to it;
    // with our fork's bridge, for all its session (joining, the other's FNVVR not heard yet, lost), not only with a peer
    bool coopSession = vrNvcoopInSession();

    if (coopSession || vrNetHasPeers()) {
      static int said = -1;

      if (said != (coopSession ? 1 : 0)) {
        said = coopSession ? 1 : 0;
        Logger::info(coopSession ? "VR: The kill camera is left to New Vegas Co-op: in a co-op session (the bridge)"
                                 : "VR: The kill camera is left to New Vegas Co-op while another player is here");
      }

      return;
    }

    reinterpret_cast<SetKillCamModeFn>(VrGame::SetKillCamModeCallback)(player, VrGame::KillCamPlayer);

    if (!m_loggedKillCam) {
      Logger::info(str::format("VR: The kill camera is set from mode ", mode,
        " to the first-person slow motion"));
      m_loggedKillCam = true;
    }
  }



  void VrComfortSettings::removeHitEffects() {
    if (!vrTitanModeActive()) {
      for (uintptr_t setting : BlurSettings)
        setIniBool(setting, false);

      for (uintptr_t setting : BloodSettings)
        setIniBool(setting, vrOptionsBloodOnScreen());
    }

    if (m_hitEffectsFailed)
      return;

    if (!m_neutralEffect) {
      using FormByIdFn = uintptr_t (__cdecl*)(uint32_t id);

      if (!VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue))) {
        Logger::warn("VR: The search for the game's forms is not as expected, being hit keeps its effects on the screen");
        m_hitEffectsFailed = true;
        return;
      }

      auto byId = reinterpret_cast<FormByIdFn>(VrGame::FormById);
      uintptr_t hit = byId(GetHitEffectForm);
      uintptr_t neutral = byId(NeutralEffectForm);

      if (!hit || !neutral || *reinterpret_cast<const uint8_t*>(hit + FormTypeAt) != *reinterpret_cast<const uint8_t*>(neutral + FormTypeAt)) {
        Logger::warn("VR: The screen's effect that changes nothing was not found, being hit keeps its effects on the screen");
        m_hitEffectsFailed = true;
        return;
      }

      *reinterpret_cast<uint8_t*>(neutral + EffectAnimated) = 1;
      m_neutralEffect = neutral;
      Logger::info(str::format("VR: Being hit no longer blurs the screen (GetHit, the concussion's and the explosion's image space modifiers left out, radial and motion blur off); the blood on the screen ", vrOptionsBloodOnScreen() ? "on" : "off"));
    }

    *reinterpret_cast<uintptr_t*>(GetHitEffectKept) = m_neutralEffect;
    *reinterpret_cast<uintptr_t*>(ConcussionEffectKept) = m_neutralEffect;
    *reinterpret_cast<uintptr_t*>(ExplosionEffectKept) = m_neutralEffect;
  }


  void VrComfortSettings::keepFirstPerson(uintptr_t player) {
    // 09/11: under a parachute it was asked for
    if (vrParachuteThirdPerson()) {
      m_thirdFrames = 0;
      return;
    }

    // 29/11 stage 6 (d3d9.vrWarthogKeepModView; the e861 log: this and the Halo Warthog's script switched the view every frame,
    // the body flickering): seated in the Warthog the game is left in the mod's view (as piloting an aircraft or the Titan)
    if (vrWarthogHoldsView()) {
      m_thirdFrames = 0;

      if (!m_warthogSaid) {
        m_warthogSaid = true;
        Logger::info("VR: Warthog view: seated: the game's view left to the mod (our first-person keeper stands down; d3d9.vrWarthogKeepModView)");
      }

      return;
    }

    m_warthogSaid = false;

    bool wants   = *reinterpret_cast<const uint8_t*>(player + VrGame::PlayerWantsThirdPerson) != 0;
    bool current = *reinterpret_cast<const uint8_t*>(player + VrGame::PlayerCurrentThirdPerson) != 0;

    // (not while the game shows the third person for a moment itself: sitting down, getting up)
    if (!wants && current && !vrTitanModeActive() && !vrAircraftPiloting()
     && !*reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState)
     && !*reinterpret_cast<const uint8_t*>(player + VrGame::PlayerTempThirdPerson)) {
      // 27/10 (log: after the Pip-Boy the game stayed in third person, not asked for: the whole body drawn round the
      // headset, no first-person arms): after half a second, both views set back to first person
      auto vtable = *reinterpret_cast<const uintptr_t*>(player);
      auto isDead = *reinterpret_cast<const IsDeadFn*>(vtable + VrGame::ActorIsDeadSlot);

      if (++m_thirdFrames >= ThirdPersonFrames && !(isDead(player, 0) & 0xFF)
       && VrGameMemory::matches(SetThirdPerson, SetThirdPersonPrologue, sizeof(SetThirdPersonPrologue))) {
        m_thirdFrames = 0;
        reinterpret_cast<SetThirdPersonFn>(SetThirdPerson)(player, 0);

        if (m_thirdFixes++ < 6)
          Logger::info("VR: The game was in the third person without asking for it, the first person is put back");
      }

      return;
    }

    m_thirdFrames = 0;

    if (!wants)
      return;

    // V.A.T.S. plays some of its shots in third person, and the game shows
    // the dead player in third person
    if (*reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState))
      return;

    // Sitting down and getting up play on the third-person body: in first
    // person only the camera followed the animation, and the player was
    // never placed on the seat. The game comes back to first person itself.
    if (*reinterpret_cast<const uint8_t*>(player + VrGame::PlayerTempThirdPerson)) {
      if (!m_loggedTemp) {
        Logger::info("VR: The game shows the third person for a moment (furniture), it is left to it");
        m_loggedTemp = true;
      }
      return;
    }

    auto vtable = *reinterpret_cast<const uintptr_t*>(player);
    auto isDead = *reinterpret_cast<const IsDeadFn*>(vtable + VrGame::ActorIsDeadSlot);

    if (isDead(player, 0) & 0xFF)
      return;

    reinterpret_cast<SetFirstPersonFn>(VrGame::SetFirstPerson)(player, 1);

    if (!m_loggedView) {
      Logger::info("VR: The game asked for the third-person view, the first person is put back");
      m_loggedView = true;
    }
  }

}
