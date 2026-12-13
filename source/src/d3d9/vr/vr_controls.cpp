#include <algorithm>
#include <cmath>

#include "vr_controller_pad.h"
#include "vr_controls.h"
#include "vr_drivables.h"
#include "vr_game_addresses.h"
#include "vr_gamepad_hook.h"
#include "vr_menu_cursor.h"
#include "vr_virtual_gamepad.h"

namespace dxvk {

  namespace {

    const uint8_t* gameBindings() {
      auto input = *reinterpret_cast<const uint8_t* const*>(VrGame::InputGlobals);
      return input ? input + VrGame::InputControllerBindings : nullptr;
    }

    // Deflection of the navigation stick that counts as gamepad navigation
    constexpr float NavigateThreshold = 0.5f;

    constexpr VrAction MenuButtons[] = {
      VrAction::MenuSelect,
      VrAction::MenuBack,
      VrAction::MenuAlternate,
      VrAction::MenuOption,
      VrAction::MenuPrevious,
      VrAction::MenuNext,
    };

  }


  VrControls::VrControls(IVRBackend& backend)
  : m_backend(backend) { }


  void VrControls::setHeadLook(std::unique_ptr<VrHeadLook> headLook) {
    m_headLook = std::move(headLook);
  }


  void VrControls::setTurnConfig(const VrTurnConfig& turn) {
    if (m_headLook)
      m_headLook->setTurnConfig(turn);
  }


  void VrControls::setSneak(std::unique_ptr<VrSneak> sneak) {
    m_sneak = std::move(sneak);
  }


  void VrControls::setSneakConfig(const VrSneakConfig& config) {
    if (m_sneak)
      m_sneak->setConfig(config);
  }


  void VrControls::update(
    const VrInputState&         input,
          VrGameStateKind       state,
    const VrPose*               reference,
    const VrPanelPlacement*     menuPanel,
          float                 dt) {
    // The actions were read in the context chosen on the previous frame
    VrActionState actions = m_filter.update(input.actions, m_context, dt);

    // 15/11 (PvP): the Wait press (its pulse lasts a few frames) toggles the scoreboard; the game's sleep/wait never opens
    bool waitPressed = actions.isPressed(VrAction::Wait);
    if (m_waitToScoreboard && waitPressed) {
      actions.setPressed(VrAction::Wait, false);
      if (!m_waitWasPressed)
        m_scoreboardPressed = true;
    }
    m_waitWasPressed = waitPressed;

    if (m_sneak) {
      // 25/10: piloting a Titan, leaning in the cockpit does not sneak
      bool inGame = state == VrGameStateKind::InGame && m_context == VrInputContext::Game && !vrPadPiloting();
      // 28/10: seated, the right stick held down crouches
      bool stickDown = input.hasActions && !m_stickCrouchBlocked && input.actions.turn.y < -0.7f
        && std::abs(input.actions.turn.y) > std::abs(input.actions.turn.x);

      // 10/11 (user: "one push crouches, the second lies down"): standing with the real crouch, kept by a push
      if (m_stickCrouchKept && (m_sneak->standingCrouch() || m_sneak->seatedPlay()))
        stickDown = m_stickCrouchOn && !m_stickCrouchBlocked;
      m_sneak->update(input.isHeadTracked ? &input.headPose.position.y : nullptr, inGame, dt, stickDown);
    }

    if (m_terminalPanel && m_context == VrInputContext::Menu && input.hasActions)
      updateTerminal(input, actions, dt);
    else
      updateGameInput(input, actions, menuPanel, dt);

    if (m_headLook) {
      VrPose head;
      bool tracked = input.isHeadTracked && reference;

      if (tracked)
        head = vrComputeEyeInReference(*reference, input.headPose);

      // 22/11 (MODWVR 1.1.7, d3d9.vrDialogueTurn): in a dialogue the right stick's X turns the view (its Y as before)
      bool dialogueTurn = m_dialogueOpen && vrDialogueTurnEnabled() && m_context == VrInputContext::Menu;
      float turn = (m_context == VrInputContext::Game || dialogueTurn) && !m_rightStickTaken ? input.actions.turn.x : 0.0f;

      if (dialogueTurn && std::abs(input.actions.turn.y) > std::abs(input.actions.turn.x))
        turn = 0.0f;

      m_headLook->setDialogue(dialogueTurn);
      m_headLook->update(tracked ? &head : nullptr, turn, dt);
    }

    m_context = state == VrGameStateKind::InGame
      ? VrInputContext::Game
      : VrInputContext::Menu;

    m_backend.setInputContext(m_context);
  }


  void VrControls::updateGameInput(
    const VrInputState&         input,
          VrActionState&        actions,
    const VrPanelPlacement*     menuPanel,
          float                 dt) {
    m_terminalPointer  = VrPointerState();
    m_terminalBack     = false;
    m_terminalBackDown = actions.isPressed(VrAction::MenuBack);

    // Pressed and released on alternate frames: a button held down does not
    // close the Pip-Boy until it is released
    m_menuBackDown = m_menuBack && !m_menuBackDown && m_context == VrInputContext::Menu;

    if (m_menuBackDown)
      actions.setPressed(VrAction::MenuBack, true);

    if ((m_swingsWithHand || m_handsFree) && m_context == VrInputContext::Game)
      actions.setPressed(VrAction::Attack, false);

    // The crouch sneaks instead of the button
    bool crouchSneaks = m_sneak && m_sneak->physical() && m_context == VrInputContext::Game;
    // 09/12 (andar0912, d3d9.vrPhysicalSneakModwvr): MODWVR's sneak taps the control by the head's height; its button still sneaks
    bool modwvrSneak = m_sneak && m_sneak->modwvrActive() && m_context == VrInputContext::Game;

    if ((crouchSneaks && !modwvrSneak) || (m_sneakTaken && m_context == VrInputContext::Game))
      actions.setPressed(VrAction::Sneak, false);

    const VrPanelPlacement* panel = nullptr;

    // 12/11: the Pip-Boy open and the right hand away from it: no laser drives its cursor
    const bool pipAway = m_pipBoyOpen && m_pipBoyHandAway && m_context == VrInputContext::Menu;

    if (m_context == VrInputContext::Menu && input.hasActions && VrMenuCursor::pointerAllowed() && !m_pointersTaken && !pipAway)
      panel = menuPanel;

    bool padUsed = std::max(std::abs(actions.move.x), std::abs(actions.move.y)) >= NavigateThreshold;

    // 08/11 (user: the Pip-Boy's menu on the panel: the right stick moved through it only with the left one held down): on
    // the Pip-Boy the right stick is the D-pad, and only the left one took the lasers off the menu, its cursor eating the
    // directions meanwhile
    if (m_pipBoyOpen && m_context == VrInputContext::Menu && !pipAway)
      padUsed |= std::max(std::abs(actions.turn.x), std::abs(actions.turn.y)) >= NavigateThreshold;

    for (VrAction action : MenuButtons)
      padUsed |= actions.isPressed(action);

    VrPointerState pointer = updatePointer(input, actions, panel, padUsed, dt);
    VrGamepadHook::setCursorMode(pointer.cursorActive);
    VrMenuCursor::update(pointer);

    VrMenuNavigation navigation = m_hotKeyWheelShown ? VrMenuNavigation::HotKeyWheel
      : m_pipBoyOpen && m_context == VrInputContext::Menu ? VrMenuNavigation::PipBoy : VrMenuNavigation::List;
    VrPadState pad = vrComputePadState(actions, m_context, gameBindings(), navigation);

    // 22/11 (d3d9.vrDialogueTurn): the dialogue does not see the right stick's X (it turns the view)
    if (m_dialogueOpen && vrDialogueTurnEnabled() && m_context == VrInputContext::Menu)
      pad.thumbRightX = 0;

    // 12/11 (user: "walking with the Pip-Boy open it must not take my buttons; only with the right hand close"): the right hand away, the
    // Pip-Boy sees a pad at rest with only the left stick on it (the game's gameplay path, running while the Pip-Boy is open, walks by it;
    // the interface's own read of that stick is zeroed in the gamepad hook). Only the close the gaze asks (B pressed by m_menuBack) passes
    if (pipAway) {
      VrPadState walk;
      walk.thumbLeftX = int16_t(std::lround(std::clamp(actions.move.x, -1.0f, 1.0f) * 32000.0f));
      walk.thumbLeftY = int16_t(std::lround(std::clamp(actions.move.y, -1.0f, 1.0f) * 32000.0f));

      if (m_menuBackDown)
        walk.buttons |= VrGamepadButton::B;

      pad = walk;
    }

    if (m_gameAim && m_context == VrInputContext::Game)
      vrPressGameControl(pad, VrGameControl::Aim, gameBindings());

    if ((crouchSneaks || modwvrSneak) && m_sneak->holdsSneakControl())
      vrPressGameControl(pad, VrGameControl::Sneak, gameBindings());

    // The game switches the light once its Pip-Boy control is held long
    // enough, and does not open the Pip-Boy on that release
    if (m_filter.holdsPipBoyControl() && m_context == VrInputContext::Game)
      vrPressGameControl(pad, VrGameControl::MenuMode, gameBindings());

    // 28/10: skipping a movie (XINPUT_GAMEPAD_START, BACK, A and B)
    if (m_skipPress)
      pad.buttons |= 0x0010 | 0x0020 | 0x1000 | 0x2000;

    // 02/12 b (vr_drivables.cpp, d3d9.vrDrivablesSticksToGame; user on 52ba: "the right stick turns my body, it should turn the HORSE"): in
    // New Vegas Drivables' rides the right stick goes to the game's pad (the mod's look / view steer); FNVVR's turn is off there (vr_head_look)
    // 03/12 d (vr_drivables.cpp, d3d9.vrDrivablesTriggers; the 5b9a log: the mod drives on the pad's RT / LT): in a ride our left trigger is the LT
    if (m_context == VrInputContext::Game && vrDrivablesLeftTriggerToGame())
      pad.leftTrigger = 0xFF;

    // 03/12 e: and the right one the RT (the throttle) even with the hands free (Attack dropped above for a holstered weapon)
    if (m_context == VrInputContext::Game && vrDrivablesRightTriggerToGame())
      pad.rightTrigger = 0xFF;

    // 02/12 d (the 9736 log: in a car the game turned the player with it, the seated body twisted): only on a mount (vrDrivablesRightStickToGame)
    if (m_context == VrInputContext::Game && vrDrivablesRightStickToGame()) {
      pad.thumbRightX = int16_t(std::lround(std::clamp(actions.turn.x, -1.0f, 1.0f) * 32767.0f));
      pad.thumbRightY = int16_t(std::lround(std::clamp(actions.turn.y, -1.0f, 1.0f) * 32767.0f));
    }

    // 03/12 g (vr_drivables.cpp, d3d9.vrDrivablesAirPad; the 56b2 log: the Vertibird's climb is the pad's RB, never sent): in an aircraft
    // the mod's own pad layout (climb / descend / rudder / guns / payload / gear on its pad buttons)
    if (m_context == VrInputContext::Game) {
      vrDrivablesAirPadApply(pad);
      // 03/12 h (d3d9.vrDrivablesNoPadBack; the 8aa3 log: each pad Back in a ride = the mod's camera switch, refused by our hook = flicker)
      vrDrivablesPadFilter(pad);
    }

    VrGamepadHook::setControllerPad(input.hasActions, pad);
  }


  void VrControls::updateTerminal(
    const VrInputState&         input,
          VrActionState&        actions,
          float                 dt) {
    bool back = actions.isPressed(VrAction::MenuBack);
    m_terminalBack     = back && !m_terminalBackDown;
    m_terminalBackDown = back;

    // The sticks and buttons never take the lasers off the terminal
    m_terminalPointer = updatePointer(input, actions, m_terminalPanel, false, dt);

    // The console has the input: the game's cursor rests and the game's
    // menus see a gamepad at rest
    VrGamepadHook::setCursorMode(false);
    VrMenuCursor::update(VrPointerState());
    VrGamepadHook::setControllerPad(input.hasActions, VrPadState());
  }


  VrPointerState VrControls::updatePointer(
    const VrInputState&         input,
          VrActionState&        actions,
    const VrPanelPlacement*     panel,
          bool                  padUsed,
          float                 dt) {
    VrPointerInput pointerInput;
    pointerInput.controllers = input.controllers;
    pointerInput.dt          = dt;
    pointerInput.panel       = panel;
    pointerInput.padUsed     = padUsed;

    pointerInput.triggers[uint32_t(VrHand::Left)]  = actions.isPressed(VrAction::MenuLeftTrigger);
    pointerInput.triggers[uint32_t(VrHand::Right)] = actions.isPressed(VrAction::MenuRightTrigger);
    pointerInput.wheel = m_rightStickTaken ? 0.0f : actions.turn.y;

    VrPointerState pointer = m_pointer.update(pointerInput);

    // The triggers click while the lasers drive the cursor
    if (pointer.triggersTaken) {
      actions.setPressed(VrAction::MenuLeftTrigger,  false);
      actions.setPressed(VrAction::MenuRightTrigger, false);
    }

    // 08/11 (user: no lasers on the VR menu of Y+B): it showed its own and this hid them in the same frame
    if (m_pointersTaken)
      return pointer;

    for (uint32_t i = 0; i < VrHandCount; i++) {
      const VrPointerBeam& beam = pointer.beams[i];

      if (!beam.visible) {
        m_backend.hidePointer(VrHand(i));
        continue;
      }

      VrPointerSubmission submission;
      submission.origin = input.controllers[i].aimPose;
      submission.length = beam.length;
      submission.active = beam.active;
      m_backend.showPointer(VrHand(i), submission);
    }

    return pointer;
  }


  bool VrControls::updateCamera(VrGameCameraPose& pose, float dt) {
    bool adjusted = m_headLook && m_headLook->adjustCamera(pose);

    // Only a camera that follows the head is measured: not in V.A.T.S.,
    // on furniture or when dead, where it is not raised either
    m_sneakDz = 0.0f;

    if (m_sneak) {
      m_sneak->measureCamera(adjusted ? &pose : nullptr, dt);

      if (adjusted) {
        float z = pose.position.z;
        m_sneak->adjustCamera(pose);
        m_sneakDz = pose.position.z - z;
      }
    }

    return adjusted;
  }


  bool VrControls::adjustCamera(VrGameCameraPose& pose) const {
    bool adjusted = m_headLook && m_headLook->adjustCamera(pose);

    if (adjusted && m_sneak)
      m_sneak->adjustCamera(pose);

    return adjusted;
  }


  void* VrControls::takeDialogueSpeaker() {
    return m_headLook ? m_headLook->takeDialogueSpeaker() : nullptr;
  }

}
