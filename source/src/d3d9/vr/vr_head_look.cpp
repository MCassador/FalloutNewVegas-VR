#include <algorithm>
#include <atomic>
#include <cmath>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_aircraft.h"
#include "vr_drivables.h"
#include "vr_head_look.h"
#include "vr_weapon_hand.h"
#include "vr_yaw_warp.h"   // 10/12 (yawwarp1012)

namespace dxvk {

  namespace {

    // The head's turn BT follows: past these (radians: 40 degrees standing, 20 moving), at this many radians a
    // second per radian past, up to the last; not while the head looks down past TitanFollowPitch (the consoles)
    constexpr float TitanFollowZone       = 0.70f;
    constexpr float TitanFollowZoneMoving = 0.35f;
    constexpr float TitanFollowGain       = 2.0f;
    constexpr float TitanFollowMaxRate    = 1.4f;
    constexpr float TitanFollowPitch      = 0.45f;

    float g_headPitch    = 0.0f;
    bool  g_hasHeadPitch = false;
    float g_stickTurnSum = 0.0f;
    // 09/12 (andar0912, d3d9.vrTurnPivotHead): the turns for the room's anchor to be turned about the head (MODWVR 0x108a6100)
    std::atomic<float> g_pivotTurnSum = { 0.0f };
    float g_bodyHeadingNow = 0.0f;
    float g_headYawNow = 0.0f;
    // 30/11 (diagnostic: the pouch's spare on the stick's turns): the stick's turns counted, the last one (radians, + = right)
    uint32_t g_turnDiagCount = 0;
    float    g_turnDiagLast  = 0.0f;

  }


  bool vrHeadPitch(float& pitch) {
    pitch = g_headPitch;
    return g_hasHeadPitch;
  }


  bool vrHeadLookTakeStickTurn(float& turn) {
    turn = g_stickTurnSum;
    g_stickTurnSum = 0.0f;
    return std::abs(turn) > 1e-4f;
  }


  float vrHeadLookTakePivotTurn() {
    return g_pivotTurnSum.exchange(0.0f);
  }


  float vrHeadLookPeekStickTurn() {
    return g_stickTurnSum;
  }


  void vrHeadLookAngles(float& bodyHeading, float& headYaw) {
    bodyHeading = g_bodyHeadingNow;
    headYaw = g_headYawNow;
  }


  void vrHeadLookTurnDiag(uint32_t& count, float& last) {
    count = g_turnDiagCount;
    last  = g_turnDiagLast;
  }


  namespace {
    // 22/11 (MODWVR 1.1.7, d3d9.vrDialogueTurn): the stick turns the view in a dialogue; the game's top-menu test checked once
    bool    g_dialogueTurn = true;
    int32_t g_topMenuFound = -1;

    // A pose turned about the vertical through its place by a heading change (the game's heading sign: forward (sin h, cos h))
    VrGameCameraPose turnPose(const VrGameCameraPose& pose, float angle) {
      float c = std::cos(angle), s = std::sin(angle);
      auto turn = [c, s] (const VrVector3& v) { return VrVector3 { v.x * c + v.y * s, -v.x * s + v.y * c, v.z }; };
      VrGameCameraPose out = pose;
      out.forward = turn(pose.forward);
      out.up      = turn(pose.up);
      out.right   = turn(pose.right);
      return out;
    }
  }


  void vrSetDialogueTurn(bool on) {
    g_dialogueTurn = on;
    Logger::info(on ? "VR: Dialogue turn: in a dialogue the right stick turns the view, as in game (d3d9.vrDialogueTurn)"
                    : "VR: Dialogue turn: off, the right stick does not turn in a dialogue (d3d9.vrDialogueTurn)");
  }


  bool vrDialogueTurnEnabled() {
    return g_dialogueTurn;
  }


  bool vrDialogueOnTop() {
    if (g_topMenuFound < 0) {
      g_topMenuFound = VrGameMemory::matches(VrGame::IsTopMenu, VrGame::IsTopMenuPrologue, sizeof(VrGame::IsTopMenuPrologue)) ? 1 : 0;

      if (!g_topMenuFound)
        Logger::warn("VR: Dialogue turn: the game's top-menu test (0x702450) is not as expected: the stick does not turn in dialogues");
    }

    return g_topMenuFound == 1 && (reinterpret_cast<uint32_t (__cdecl*)(uint32_t)>(VrGame::IsTopMenu)(0x3F1) & 0xFF) != 0;
  }

  namespace {

    // The look handler is __thiscall with four stack arguments and returns
    // a bool in AL, of which only the low byte is meaningful
    using HandleLookFn = uint32_t (__fastcall*)(uint8_t* player, void* unused,
      float dt, uint32_t arg1, void* moveFlags, uint32_t arg3);

    // Setters of the heading and the look angle, __thiscall with a float
    using SetAngleFn  = void (__fastcall*)(uint8_t* object, void* unused, float angle);

    // Sit state getter, __thiscall without arguments
    using SitStateFn  = int32_t (__fastcall*)(uint8_t* object, void* unused);

    // FocusOnActor is __thiscall with three stack arguments
    using FocusOnActorFn = void (__fastcall*)(uint8_t* player, void* unused,
      void* actor, float blend, uint32_t skipTurn);

    HandleLookFn g_originalHandleLook = reinterpret_cast<HandleLookFn>(VrGame::HandleLook);

    VrHeadLook* g_headLook = nullptr;

    // Tolerance when checking that the heading is still the one written
    constexpr float AngleTolerance = 1e-4f;

    // 27/10 (user: the camera shaking with the shots): a turn of the player this small (radians) this soon after a shot
    // of his (s) is its kick, left out of the view and the body
    // 29/10 (user: "the guns' kick is in my camera instead of the gun, all of them"): Weapons of the New Millenia's
    // kick further than 8 degrees, then taken for something else turning the player and the view went with it;
    // within the window after a shot no dialogue turns him: up to 35 degrees
    constexpr float KickAngle  = 0.6f;
    constexpr float KickWindow = 0.4f;
    uint32_t g_bigKickLogs = 0;

    bool isKick(float heading, float pitch) {
      return vrPlayerFiredWithin(KickWindow) && std::abs(heading) < KickAngle && std::abs(pitch) < KickAngle;
    }

    constexpr float Pi = 3.14159265f;

    template<typename T>
    T readField(const uint8_t* base, uintptr_t offset) {
      return *reinterpret_cast<const T*>(base + offset);
    }

    template<typename Fn>
    Fn virtualFunction(const uint8_t* object, uintptr_t slot) {
      auto vtable = readField<const uint8_t*>(object, 0);
      return reinterpret_cast<Fn>(readField<uintptr_t>(vtable, slot));
    }

    // Difference of two angles, in [-pi, pi]
    float angleDifference(float a, float b) {
      return std::remainder(a - b, 2.0f * Pi);
    }

    uint8_t* player() {
      return *reinterpret_cast<uint8_t* const*>(VrGame::Player);
    }

  }


  VrHeadLook::VrHeadLook(const VrTurnConfig& turn)
  : m_turn(turn) { }


  VrHeadLook::~VrHeadLook() {
    // The patched call stays in place and falls through to the game's handler
    g_headLook = nullptr;
  }


  std::unique_ptr<VrHeadLook> VrHeadLook::install(const VrTurnConfig& turn) {
    if (g_headLook)
      return nullptr;

    bool found = VrGameMemory::matches(VrGame::SetLooking,
      VrGame::SetLookingPrologue, sizeof(VrGame::SetLookingPrologue));

    found = found && VrGameMemory::redirectCall(VrGame::LookCallSite,
      VrGame::HandleLook, reinterpret_cast<const void*>(&VrHeadLook::lookHook));

    if (!found) {
      Logger::info("VR: The player's look handler was not found, the head does not aim");
      return nullptr;
    }

    if (!VrGameMemory::redirectCall(VrGame::FocusOnActorTurnCallSite,
        VrGame::FocusOnActor, reinterpret_cast<const void*>(&VrHeadLook::focusHook)))
      Logger::warn("VR: The dialogue camera was not found, dialogues turn the view");

    std::unique_ptr<VrHeadLook> headLook(new VrHeadLook(turn));
    g_headLook = headLook.get();

    Logger::info(turn.smooth
      ? str::format("VR: The head aims, smooth turning at ", turn.smoothSpeed, " degrees per second")
      : str::format("VR: The head aims, snap turns of ", turn.snapAngle, " degrees"));
    return headLook;
  }


  void VrHeadLook::update(const VrPose* headInReference, float turnStick, float dt) {
    m_hasHead = headInReference != nullptr;

    if (m_hasHead)
      m_head = vrComputeHeadAngles(*headInReference);

    g_headPitch    = m_head.pitch;
    g_hasHeadPitch = m_hasHead;

    // 22/11 (MODWVR 1.1.7, d3d9.vrDialogueTurn): in a dialogue the stick turns the view (m_dialogueYaw, around the eyes' base,
    // no limit), not the player the dialogue faces; the player takes it once the dialogue is over (applyLook)
    if (m_dialogue) {
      float turned = m_turn.update(turnStick, dt);
      m_dialogueIdle = 0.0f;

      if (turned != 0.0f) {
        m_dialogueYaw = vrWrapHeading(m_dialogueYaw + turned);

        if (m_dialogueLogs < 16) {
          m_dialogueLogs++;
          Logger::info(str::format("VR: Dialogue turn: the stick turned the view ", turned * 57.29578f, " degrees (",
            m_dialogueYaw * 57.29578f, " in this dialogue; the head drives the look: ", m_active ? "yes" : "no", ")"));
        }
      }
    } else if (m_active) {
      float stickTurned = m_turn.update(turnStick, dt);

      if (stickTurned != 0.0f) {
        g_turnDiagCount++;
        g_turnDiagLast = stickTurned;
      }

      vrYawWarpStickTurn(stickTurned);   // 10/12 (yawwarp1012, d3d9.vrRepeatYawWarp): the smooth turn for the repeated slots' warp

      m_pendingTurn += stickTurned;
    } else {
      m_turn.reset();
    }

    // The dialogue's turn not taken by the player within 3 s of its end (dead, a scene, the head not driving the look): let go
    if (!m_dialogue && m_dialogueYaw != 0.0f && (m_dialogueIdle += dt) > 3.0f) {
      Logger::info(str::format("VR: Dialogue turn: ", m_dialogueYaw * 57.29578f, " degrees of the dialogue's turn let go (the player did not take it)"));
      m_dialogueYaw = 0.0f;
    }

    // 25/10 (user: inside BT, turning the head it should turn somewhat): piloting, the head turned past a dead zone
    // (narrower while BT moves) turns BT after it, the further the quicker; not while looking down at the consoles
    if (m_active && m_hasHead && vrTitanModeActive() && m_head.pitch < TitanFollowPitch) {
      float zone   = vrTitanSteering() ? TitanFollowZoneMoving : TitanFollowZone;
      float excess = std::abs(m_head.yaw) - zone;

      if (excess > 0.0f)
        m_pendingTurn += std::copysign(std::min(excess * TitanFollowGain, TitanFollowMaxRate) * dt, m_head.yaw);
    }
  }


  bool VrHeadLook::adjustCamera(VrGameCameraPose& pose) const {
    bool adjusted = adjustBodyCamera(pose);

    // 22/11 (MODWVR 1.1.7): the dialogue's turn of the view, around the eyes' base
    if (m_dialogueYaw != 0.0f)
      pose = turnPose(pose, m_dialogueYaw);

    return adjusted;
  }


  bool VrHeadLook::adjustBodyCamera(VrGameCameraPose& pose) const {
    const uint8_t* object = player();

    if (!m_active || !object)
      return false;

    // Something else turned the player since, such as a dialogue camera (27/10: not a shot's kick)
    float turnedHeading = angleDifference(readField<float>(object, VrGame::RefHeading), m_writtenHeading);
    float turnedPitch   = readField<float>(object, VrGame::RefPitch) - m_writtenPitch;

    if ((std::abs(turnedHeading) > AngleTolerance || std::abs(turnedPitch) > AngleTolerance) && !isKick(turnedHeading, turnedPitch))
      return false;

    // 29/10: the gun kicks in the hand as much as the game kicked the view
    if (std::abs(turnedHeading) > AngleTolerance || std::abs(turnedPitch) > AngleTolerance)
      vrNoteShotKick(std::max(std::abs(turnedHeading), std::abs(turnedPitch)));

    // 29/10: a kick the old 8 degrees took for another turn, for the log
    if (std::max(std::abs(turnedHeading), std::abs(turnedPitch)) > 0.14f && g_bigKickLogs < 10) {
      g_bigKickLogs++;
      Logger::info(str::format("VR: A shot's kick of ", turnedHeading * 57.29578f, " degrees aside, ", turnedPitch * 57.29578f,
        " up left out of the view (past the 8 degrees taken before)"));
    }

    // The game turned the whole skeleton, and the camera with it, around
    // the player's position. While an animation moves the head away from
    // that position, such as getting out of bed, turning the head would
    // swing the view around it.
    const float* location = reinterpret_cast<const float*>(object + VrGame::RefLocation);
    VrVector3 position = vrTurnAroundPivot(pose.position,
      { location[0], location[1], location[2] },
      angleDifference(m_bodyHeading, m_writtenHeading));

    pose = vrComputeBodyCameraPose(m_bodyHeading, position);
    return true;
  }


  uint32_t __fastcall VrHeadLook::lookHook(
          uint8_t*              player,
          void*                 unused,
          float                 dt,
          uint32_t              arg1,
          void*                 moveFlags,
          uint32_t              arg3) {
    uint32_t result = g_originalHandleLook(player, nullptr, dt, arg1, moveFlags, arg3);

    if (g_headLook)
      g_headLook->applyLook(player);

    return result;
  }


  void __fastcall VrHeadLook::focusHook(
          uint8_t*              player,
          void*                 unused,
          void*                 actor,
          float                 blend,
          uint32_t              skipTurn) {
    // The user turns their head towards the speaker; turning the player
    // would turn the whole view, and the speaker with it
    if (g_headLook && g_headLook->m_hasHead)
      skipTurn = 1;

    if (g_headLook)
      g_headLook->m_dialogueSpeaker = actor;

    reinterpret_cast<FocusOnActorFn>(VrGame::FocusOnActor)(player, nullptr, actor, blend, skipTurn);
  }


  bool VrHeadLook::headControlsLook(uint8_t* player) {
    if (*reinterpret_cast<const uint32_t*>(VrGame::VatsCameraState) != 0)
      return false;

    if (readField<uint8_t>(player, VrGame::PlayerDisabledControls) & VrGame::ControlLook)
      return false;

    if (readField<uint32_t>(player, VrGame::ActorLifeState) != 0)
      return false;

    // Before sitting down, the game turns the player to face the furniture
    // and waits until the heading matches; the head would keep turning it
    const uint8_t* process = readField<const uint8_t*>(player, VrGame::ActorProcess);

    if (process && readField<const uint8_t*>(process, VrGame::ProcessFurniture))
      return false;

    return virtualFunction<SitStateFn>(player, VrGame::GetSitStateSlot)(player, nullptr) == 0;
  }


  void VrHeadLook::applyLook(uint8_t* player) {
    // 25/10: an aircraft's script turns the player with it, the head looks around in its cockpit
    // 02/12 b (vr_drivables.cpp, d3d9.vrDrivablesSticksToGame): New Vegas Drivables' rides too: its scripts turn the rider, the right stick is
    // the mod's (the horse steered by it), the eyes on the seat by the renderer
    if (!m_hasHead || !headControlsLook(player) || vrAircraftPiloting() || vrDrivablesSticksToGame()) {
      m_active = false;
      m_pendingTurn = 0.0f;
      return;
    }

    float heading = readField<float>(player, VrGame::RefHeading);

    // Piloting a Titan (TitanFallout turns the Titan to the player's heading): the heading is the body's alone,
    // turned by the stick, so that looking around the cockpit does not turn the Titan
    const bool titan = vrTitanModeActive();
    const float headYaw = titan || vrParachuteThirdPerson() ? 0.0f : m_head.yaw;

    if (titan != m_titanHeading) {
      m_titanHeading = titan;
      Logger::info(titan ? "VR: Titan: the heading follows the body (the stick turns the Titan), the head looks around"
                         : "VR: Titan: the head drives the heading again");
    }

    // Whatever turned the player since the last update, the mouse
    // included, turns the body
    if (!m_active) {
      m_bodyHeading = heading - headYaw;
    } else {
      // 27/10: a shot's kick does not turn the body (nor the view with it)
      float turned = angleDifference(heading, m_writtenHeading);

      if (isKick(turned, 0.0f)) {
        if (std::abs(turned) > AngleTolerance && m_kickLogs < 4) {
          m_kickLogs++;
          Logger::info(str::format("VR: A shot's kick turned the player ", turned * 57.29578f, " degrees, left out of the view"));
        }
      } else {
        m_bodyHeading += turned;
      }
    }

    // 22/11 (MODWVR 1.1.7): the dialogue over, its turn of the view made the player's (the view already shows it)
    if (!m_dialogue && m_dialogueYaw != 0.0f) {
      Logger::info(str::format("VR: Dialogue turn: the dialogue's ", m_dialogueYaw * 57.29578f, " degrees given to the player's heading"));
      m_pendingTurn += m_dialogueYaw;
      m_dialogueYaw = 0.0f;
    }

    g_stickTurnSum += m_pendingTurn;

    if (m_pendingTurn != 0.0f) {
      float was = g_pivotTurnSum.load();
      while (!g_pivotTurnSum.compare_exchange_weak(was, was + m_pendingTurn)) { }
    }
    m_bodyHeading = vrWrapHeading(m_bodyHeading + m_pendingTurn);
    m_pendingTurn = 0.0f;
    g_bodyHeadingNow = m_bodyHeading;
    g_headYawNow = headYaw;

    virtualFunction<SetAngleFn>(player, VrGame::SetHeadingSlot)(player, nullptr, vrWrapHeading(m_bodyHeading + headYaw));
    reinterpret_cast<SetAngleFn>(VrGame::SetLooking)(player, nullptr, vrParachuteThirdPerson() ? 0.0f : m_head.pitch);

    // The setters wrap and clamp
    m_writtenHeading = readField<float>(player, VrGame::RefHeading);
    m_writtenPitch   = readField<float>(player, VrGame::RefPitch);
    m_bodyHeading    = vrWrapHeading(m_writtenHeading - headYaw);
    m_active         = true;

    if (!m_loggedActive) {
      Logger::info("VR: The head drives the player's heading and look angle");
      m_loggedActive = true;
    }
  }

}
