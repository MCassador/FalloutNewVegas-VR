#include <algorithm>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_sneak.h"
#include "vr_options_menu.h"
#include "vr_modwvr_move.h"   // 09/12 (andar0912)
#include "vr_body_match.h"

namespace dxvk {

  namespace {

    // Actor::IsSneaking, __thiscall without arguments, returns a bool in AL
    using IsSneakingFn = uint32_t (__thiscall*)(uintptr_t actor);

    uintptr_t player() {
      return *reinterpret_cast<const uintptr_t*>(VrGame::Player);
    }

  }


  VrSneak::VrSneak()
  : m_crouch(VrCrouchConfig()) { }


  std::unique_ptr<VrSneak> VrSneak::install() {
    bool found = VrGameMemory::matches(VrGame::ActorIsSneaking,
        VrGame::ActorIsSneakingPrologue, sizeof(VrGame::ActorIsSneakingPrologue))
      && VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t));

    if (!found)
      return nullptr;

    return std::unique_ptr<VrSneak>(new VrSneak());
  }


  void VrSneak::setConfig(const VrSneakConfig& config) {
    if (config.seated != m_config.seated)
      Logger::info(config.seated ? "VR: Played seated: the right stick held down crouches"
                                 : "VR: Played standing");

    if (config.physical != m_config.physical) {
      Logger::info(config.physical
        ? str::format("VR: The player sneaks by crouching ", config.crouch.depth, " m")
        : std::string("VR: The player sneaks with the sneak button"));

      m_toggle.reset();
      m_holdsControl = false;
    }

    m_config = config;
    m_crouch.setConfig(config.crouch);
  }


  void VrSneak::update(const float* headHeight, bool inGame, float dt, bool stickDown) {
    uintptr_t actor = player();

    // 10/11 (user: "lying down does not work"; the log: the crouch on the stick's click or played seated, lying "needs the
    // real crouch"): lying, in any crouch mode, the view goes down until the eyes are this high over the feet (the eyes
    // measured as they were last drawn, our lowering taken back out)
    {
      // 10/11 (user: lying, "higher, so the body is seen right, not from inside it"): 0.40 m (the head lies at 0.15)
      // 10/11 (user: "in the VR menu, to set it myself"): the menu's Deitado: altura da câmera
      const float LieEyesAbove = vrOptionsLieEyeHeight();
      constexpr float LieSpeed = 1.5f;   // 10/11 (user: "the camera higher"): 0.55 (under the get-up: the trunk ~41 degrees)
      float want = m_lie && inGame && m_hasEyesAbove ? std::max(m_eyesAbove + m_lieDrop - LieEyesAbove, 0.0f) : 0.0f;
      float step = LieSpeed * std::clamp(dt, 0.0f, 0.1f);
      m_lieDrop += std::clamp(want - m_lieDrop, -step, step);
    }

    // 09/12 (andar0912, d3d9.vrPhysicalSneakModwvr; MODWVR 0x10089930 / 0x10089ae0): standing play on foot, the game sneaks under 0.75
    // of the head's standing height and stands over 0.85 (taps of the sneak control, 2 refusals give up), whatever the menu's
    // 'sneak by crouching' (its 0.35 m crouch not used); the button still sneaks, and lowers the view to 0.75 of the height
    m_modwvr = vrModwvrPhysicalSneak() && !m_config.seated && actor && vrModwvrMoveOnFoot();

    if (m_modwvr) {
      bool allowed = inGame && headHeight
        && !(*reinterpret_cast<const uint8_t*>(actor + VrGame::PlayerDisabledControls) & VrGame::ControlSneak);
      float calibrated = vrBodyMatched() ? vrBodyMatch().eyeHeight : 0.0f;
      float capDrop = 0.0f;
      bool press = vrModwvrSneakUpdate(headHeight ? *headHeight : 0.0f, headHeight != nullptr, calibrated, allowed, isSneaking(actor),
        std::clamp(dt, 0.001f, 0.1f), capDrop);
      m_capDrop = capDrop;
      m_holdsControl = press && allowed;
      m_toggle.reset();

      if (!m_config.physical)
        m_stickDrop = 0.0f;
      else {
        constexpr float StickPast = 0.10f, StickSpeed = 1.5f;
        float want = stickDown && inGame ? m_config.crouch.depth + StickPast : 0.0f;
        float step = StickSpeed * std::clamp(dt, 0.0f, 0.1f);
        m_stickDrop += std::clamp(want - m_stickDrop, -step, step);
      }

      return;
    }

    m_capDrop = 0.0f;

    if ((!m_config.physical && !m_config.seated) || !actor) {
      m_holdsControl = false;
      m_stickDrop    = 0.0f;
      m_toggle.reset();
      return;
    }

    // 07/11 (user: crouch on the right stick, as MODWVR's: its button lowers the view to the crouch's line at 1.5 m/s and
    // back up when let go): standing with the real crouch, the stick held down lowers the head the crouch measures (and
    // the view) past the crouch's depth; a real crouch or lying down still goes as low as the head does
    if (m_config.physical && !m_config.seated) {
      // 07/11 (user: "instead of lying down for real, the right stick down twice"): lying, the eyes this high over the
      // floor (the body lies by itself with the eyes that low, VrPlayerBody)
      constexpr float StickPast = 0.10f, StickSpeed = 1.5f, LieEyes = 0.30f;
      float crouchDrop = m_config.crouch.depth + StickPast;
      // 10/11: lying lowers the view on its own (m_lieDrop); the stick's crouch kept under it
      (void) LieEyes;
      float want = stickDown && inGame ? crouchDrop : 0.0f;
      float step = StickSpeed * std::clamp(dt, 0.0f, 0.1f);
      m_stickDrop += std::clamp(want - m_stickDrop, -step, step);
    } else {
      m_stickDrop = 0.0f;
    }

    float head = headHeight ? *headHeight - m_stickDrop - m_lieDrop : 0.0f;

    // 28/10: seated, the right stick held down (the head's height says nothing)
    bool crouched = m_config.seated ? stickDown
      : headHeight ? m_crouch.update(head, dt)
      : m_crouch.crouched();

    if (m_config.seated && crouched != m_wasCrouched) {
      Logger::info(crouched ? "VR: Seated, the right stick held down: the player crouches" : "VR: Seated: the player stands");
      m_wasCrouched = crouched;
    }

    if (!m_config.seated && headHeight && crouched != m_wasCrouched) {
      Logger::info(str::format("VR: The head is ", m_crouch.standingHeight() - *headHeight,
        " m below its standing height of ", m_crouch.standingHeight(), " m, the player ",
        crouched ? "crouches" : "stands"));
      m_wasCrouched = crouched;
    }

    // The game refuses the control itself at times (some animations,
    // furniture), and a press would only be repeated
    bool allowed = inGame && (headHeight || m_config.seated)
      && !(*reinterpret_cast<const uint8_t*>(actor + VrGame::PlayerDisabledControls) & VrGame::ControlSneak);

    m_holdsControl = m_toggle.update(crouched, isSneaking(actor), allowed, dt);
  }


  void VrSneak::measureCamera(const VrGameCameraPose* pose, float dt) {
    uintptr_t actor = player();

    // 28/10: seated and crouched, the view lower by the depth chosen, eased in 0.15 s
    float seatedDrop = m_config.seated && m_wasCrouched ? m_config.seatedDepth : 0.0f;
    m_seatedDrop += (seatedDrop - m_seatedDrop) * std::min(dt / 0.15f, 1.0f);

    // 28/10: seated, the view goes down with the game's sneaking (the player does not crouch himself)
    // 09/12 (andar0912): MODWVR's sneak keeps the view at the head's height too (its view is the head's over the floor)
    if ((!m_config.physical && !m_modwvr) || m_config.seated) {
      m_camera.reset();
      return;
    }

    if (!pose || !actor) {
      m_camera.update(nullptr, false, dt);
      return;
    }

    const float* location = reinterpret_cast<const float*>(actor + VrGame::RefLocation);
    float height = pose->position.z - location[2];

    if (m_camera.update(&height, isSneaking(actor), dt) > 0.0f && !m_loggedRaise) {
      Logger::info("VR: The game lowers its camera to sneak, the view is kept at the head's height");
      m_loggedRaise = true;
    }
  }


  void VrSneak::adjustCamera(VrGameCameraPose& pose) const {
    // The game's world is Z up
    if ((m_config.physical || m_modwvr) && !m_config.seated)
      pose.position.z += m_camera.raise() - m_stickDrop * VrGameUnitsPerMetre;

    // 09/12 (andar0912): a button sneak with MODWVR's sneak, the view lowered toward 0.75 of the standing height
    if (m_modwvr && m_capDrop > 0.001f)
      pose.position.z -= m_capDrop * VrGameUnitsPerMetre;

    if (m_config.seated && m_seatedDrop > 0.001f)
      pose.position.z -= m_seatedDrop * VrGameUnitsPerMetre;

    // 10/11: lying, in any crouch mode
    if (m_lieDrop > 0.001f)
      pose.position.z -= m_lieDrop * VrGameUnitsPerMetre;
  }


  bool VrSneak::isSneaking(uintptr_t actor) {
    return (reinterpret_cast<IsSneakingFn>(VrGame::ActorIsSneaking)(actor) & 0xFF) != 0;
  }

}
