#pragma once

#include <chrono>

#include <mutex>
#include <array>
#include <memory>

#include "../d3d9_include.h"

#include "../../util/com/com_pointer.h"
#include "../../util/util_time.h"

#include "vr_activate_target.h"
#include "vr_aircraft.h"
#include "vr_body.h"
#include "vr_vats_label.h"
#include "vr_loot_panel.h"
#include "vr_quick_menu.h"
#include "vr_net_lobby_screen.h"
#include "vr_pvp_screen.h"
#include "vr_body_match.h"
#include "vr_backend.h"
#include "vr_comfort_settings.h"
#include "vr_controls.h"
#include "vr_culling_camera.h"
#include "vr_developer_mode.h"
#include "vr_game_camera.h"
#include "vr_game_state.h"
#include "vr_game_timer.h"
#include "vr_hand_activate_pick.h"
#include "vr_hand_hud.h"
#include "vr_hud_layers.h"
#include "vr_hud_meters.h"
#include "vr_charge_ring.h"
#include "vr_console_terminal.h"
#include "vr_hand_throw.h"
#include "vr_holster.h"
#include "vr_holster_modwvr.h"
#include "vr_holsters8.h"
#include "vr_offhand.h"
#include "vr_ammo_label.h"
#include "vr_net_tags.h"
#include "vr_pvp_feedback.h"
#include "vr_teammate_guard.h"
#include "vr_cabin_panel.h"
#include "vr_titan_map.h"
#include "vr_game_images.h"
#include "vr_quick_wheel.h"
#include "vr_melee_swing.h"
#include "vr_menu_scenes.h"
#include "vr_manual_reload.h"
#include "vr_part_highlight.h"
#include "vr_npc_gaze.h"
#include "vr_painter.h"
#include "vr_pipboy_animation.h"
#include "vr_weapon_drawn.h"
#include "vr_pipboy_control.h"
#include "vr_physics_grab.h"
#include "vr_pipboy_gaze.h"
#include "vr_pipboy_size.h"
#include "vr_power_attack_rules.h"
#include "vr_pipboy_render.h"
#include "vr_preview_window.h"
#include "vr_prompt_icon.h"
#include "vr_render_passes.h"
#include "vr_occlusion_culling.h"
#include "vr_sky_anchor.h"
#include "vr_tile_texture_retry.h"
#include "vr_weapon_hand.h"

namespace dxvk {

  /// 12/11 (d3d9.vrFreelookLean, True): the eyes lean sideways with the head tilted; the old extra turn past 45 degrees is removed
  void vrSetFreelookLean(bool on);

  /// 13/11 (d3d9.vrCullFromEyes True, d3d9.vrCullFromEyesMargin 5 degrees): the game's visibility pass (terrain, multibound
  /// groups, occlusion planes) culls from the eyes' base while it is far from the game's camera (aircraft, seats, cinema)
  void vrSetCullFromEyes(bool on, float extraMarginDegrees);
  /// 17/11 (d3d9.vrPvpSpectate): down in a PvP match, the view follows a living teammate (the trigger switches)
  void vrSetPvpSpectate(bool on);
  /// 03/12 (user: "a MARK button for the visual bugs", d3d9.vrMarkButton, True): both grips held, then Y, writes one
  /// 'VR: ===== MARK #N' block to the log (debounced 1 s) and pulses both controllers
  void vrMarkConfigure(bool on);
  /// The marks written this session, logged once (\p why: the quit seen, the renderer gone)
  void vrMarkLogTotal(const char* why);

  /**
   * \brief What a swap chain does with a present
   */
  enum class VrPresentMode {
    /// Present as the game asked
    Game,
    /// Present without waiting for the window's vertical blank. The VR
    /// runtime already paced the frame, and waiting for the desktop
    /// display would cap the game at the monitor's refresh rate.
    Immediate,
    /// Drop the present (first eye's frame)
    Drop,
    /// 08/12 (desk0812, d3d9.vrDesktopPresent False): the second eye's frame not shown in the desktop window; its work flushed
    DropFlush,
  };

  /**
   * \brief Where the panels are placed
   *
   * Set by \c d3d9.vrPanelDistance, \c d3d9.vrPanelWidth,
   * \c d3d9.vrHudDistance, \c d3d9.vrHudWidth, \c d3d9.vrHudHeight and
   * \c d3d9.vrHudMessagesOffset in dxvk.conf. The panel of the main menu and the loading screens covers
   * about 53 degrees horizontally. The HUD panel is wider, so that the
   * messages at its edges stay readable, and sits slightly below eye level.
   * Menus opened in game use the HUD distance and width.
   */
  struct VrPanelConfig {
    /// Distance of the menu panel from the head when it appears, in metres
    float distance    = 2.0f;
    /// Width of the menu panel, in metres
    float width       = 2.0f;
    /// Distance of the HUD panel in front of the head, in metres
    float hudDistance = 1.0f;
    /// Width of the HUD panel, in metres
    float hudWidth    = 1.5f;
    /// Height of the HUD panel's centre relative to the eyes, in metres
    float hudHeight   = -0.15f;
    /// How far the messages and objectives, drawn by the game in the top
    /// left corner, are moved towards the centre of the HUD panel, in metres
    float hudMessagesOffset = 0.25f;
  };

  /**
   * \brief Renders the game's frame once per eye
   *
   * Takes over the call to Main::Swap in the game's main loop, which draws
   * the world, the HUD and presents. Everything before it, the game logic,
   * still runs once per frame. For each eye the world camera is moved to the
   * eye's pose and field of view and the game draws a whole frame. The 3D
   * image is copied into the eye texture just before the game draws the HUD
   * over it, so the eye textures hold the scene without the interface.
   *
   * The game positions the camera again at several points while it draws,
   * so two more hooks keep the eye pose in place.
   *
   * In game, the HUD messages, objectives and subtitles are shown on a
   * panel that follows the head. The left eye's interface pass, whose image
   * is never shown, draws them alone into the panel's texture instead of the
   * backbuffer, with the other HUD groups hidden. The right eye's pass draws
   * the health bar, the compass, the action points, the ammunition and the
   * interaction prompt alone in the same way; they are cut out of its image
   * and shown on the hands: the health bar and compass, with the action
   * points and ammunition below them, on the back of the right hand while
   * the player looks at it, the prompt above the fingertip nearest the
   * target. The game window
   * then shows no HUD. Menus opened in game
   * (pause, dialogue, containers, ...) are drawn the same way, without the
   * HUD, and shown on the menu panel. Meanwhile the right eye's pass, which
   * the headset does not show either, draws the head HUD groups the game
   * keeps showing (messages during a dialogue) without the menus, so the
   * game window shows no interface then. Menus with a 3D scene of their own
   * (lockpicking, casino games) get it drawn first, on an opaque
   * background. The Pip-Boy is drawn over the live world, see
   * VrPipBoyRender.
   *
   * The main menu and the loading screens have no 3D scene. There, the game
   * draws a single frame, and the whole presented image, interface included,
   * is shown on the backend's panel. The panel is placed in front of the
   * head when it appears and then stays where it is.
   */
  class VrStereoRenderer {

  public:

    ~VrStereoRenderer();

    /**
     * \brief Hooks the game's frame
     *
     * \param [in] backend Backend that provides poses and receives frames
     * \param [in] device D3D9 device the game renders with
     * \param [in] showPreview Show both eyes in a window of their own
     * \param [in] panel Placement of the panel for menus and loading screens
     * \param [in] turn How the turning stick turns the player
     * \param [in] weaponInHand Draw the weapon in the right hand and shoot along it
     * \param [in] timer How the game's frame timer is driven
     * \param [in] passes Which render passes both eyes share
     * \param [in] developer What the developer mode gives after each loading screen
     * \param [in] swing How fast a melee weapon is swung to hit
     * \returns \c nullptr if the executable is not the supported version
     */
    static std::unique_ptr<VrStereoRenderer> install(
            IVRBackend&           backend,
            IDirect3DDevice9*     device,
            bool                  showPreview,
      const VrPanelConfig&        panel,
      const VrTurnConfig&         turn,
            bool                  weaponInHand,
      const VrGameTimerConfig&    timer,
      const VrRenderPassConfig&   passes,
      const VrDeveloperConfig&    developer,
      const VrSwingConfig&        swing);

    /**
     * \brief Called when the game presents, before the image is shown
     *
     * The game presents after every frame. The left eye's present is
     * dropped, so the window shows the right eye and the game's frame
     * state machine still sees a completed frame. Frames drawn once, such
     * as the main menu's, are copied to the panel here, with the interface.
     * This also catches the frames the game draws outside of its main loop
     * while it loads.
     *
     * The game also plays movies, such as the intro of a new game, in a
     * loop of its own that presents every movie frame and polls the
     * gamepad to let the player skip the movie. The controllers are read
     * here for those frames, see \ref updateBlockedInput.
     *
     * Frames drawn by the game's main loop were paced by the runtime, so
     * they are presented without waiting for the desktop display.
     *
     * \param [in] swapchain Swap chain being presented
     * \returns What the swap chain does with the present
     */
    VrPresentMode onPresent(IDirect3DSwapChain9* swapchain);

    /**
     * \brief Changes how the turning stick turns
     *
     * Called from the game's options page, on the game's thread.
     */
    void showCabinPrompt(const std::string& text, const VrInputState& input, VrHand hand);
    void updateParachute(const VrInputState& input, VrGameStateKind state, float dt);
    void updateParachuteCamera(VrGameStateKind state, float dt);
    void setParachuteView(uintptr_t player, bool third);
    void setParachuteAnim(uintptr_t player, int32_t anim);
    void updateParachuteRiders(VrGameStateKind state, float dt);

    /// 09/11: a passenger that jumped with him
    struct VrChuteRider {
      uintptr_t reference = 0;
      bool      creature  = false;
      bool      open      = false;
      bool      hasZ      = false;
      bool      byPlace   = false;
      int32_t   anim      = 0;
      float     flown     = 0.0f;
      uint32_t  place     = 0;
      float     lastZ     = 0.0f;
      float     speed     = 0.0f;
      float     height    = 1000.0f;
      float     rayWait   = 0.0f;
      float     turnWait  = 0.0f;
      float     openTime  = 0.0f;
      float     fall      = 0.0f;
      float     moveX     = 0.0f;
      float     moveY     = 0.0f;
      // 09/11: the test pilot shot down, on his own: not at the player's side, his own heading
      bool      alone     = false;
      float     heading   = 0.0f;
    };

    std::vector<VrChuteRider> m_chuteRiders;
    bool       m_chuteRidersRecover = true;

    void setTurnConfig(const VrTurnConfig& turn) {
      m_controls.setTurnConfig(turn);
      m_vertibirdTurn.setConfig(turn);
    }

    /**
     * \brief Changes how large the Pip-Boy grows while it is open
     *
     * Called from the game's options page, on the game's thread.
     *
     * \param [in] scale Size as a factor of the game's size, 1 to keep it
     */
    void setPipBoyScale(float scale) {
      m_pipBoyScale = scale;
    }

    /**
     * \brief Turns the reload with the hands on or off
     *
     * \param [in] enabled Off, every weapon is reloaded as in the game
     */
    void setManualReload(bool enabled) {
      m_manualReloadWanted  = enabled;
      m_manualReloadApplied = enabled;

      if (m_manualReload)
        m_manualReload->setEnabled(enabled);
    }

    /**
     * \brief Changes how the player sneaks
     *
     * Called from the game's options page, on the game's thread.
     */
    void setSneakConfig(const VrSneakConfig& config) {
      m_controls.setSneakConfig(config);
      m_sneakButtonMode = !config.physical && !config.seated;
    }

  private:

    static constexpr uint32_t NoEye = ~0u;

    /**
     * \brief What an eye's interface pass draws for the headset
     */
    enum class InterfaceLayer {
      None,
      /// HUD messages, objectives and subtitles, for the panel in front of the head
      Hud,
      /// Health bar, compass and interaction prompt, for the hand panels
      HandHud,
      /// Menus opened in game, for the menu panel
      Menu,
    };

    VrStereoRenderer(IVRBackend& backend, IDirect3DDevice9* device,
      bool showPreview, const VrPanelConfig& panel);

    IVRBackend&        m_backend;
    IDirect3DDevice9*  m_device;
    bool               m_showPreview;
    VrPanelConfig      m_panelConfig;

    Com<IDirect3DTexture9> m_eyeTextures[VrEyeCount];
    std::unique_ptr<VrPreviewWindow> m_preview;

    // The game composes its final 3D image into the backbuffer
    Com<IDirect3DSurface9> m_gameTarget;

    // The eye the game is drawing, or NoEye outside of the per-eye frames
    uint32_t            m_eye         = NoEye;
    const VrEyeView*    m_eyeView     = nullptr;
    bool                m_eyeCopied[VrEyeCount] = { };

    // The camera the game draws with, as the game placed it for this frame.
    // It is restored after the eyes.
    VrGameCamera        m_renderCamera;
    VrGameCameraState   m_gameCamera  = { };
    VrGameCameraPose    m_gameCameraPose;

    // Logged on every change, so tools that drive the game can follow it
    VrGameState         m_gameState;
    VrGameStateKind     m_lastGameState = VrGameStateKind::Unknown;

    // HUD panel in front of the head and menus opened in game, drawn by the
    // left eye's interface pass. While a menu is open, the right eye's pass
    // draws the HUD elements the game still shows.
    VrHudLayers            m_hudLayers;
    VrTileTextureRetry     m_tileTextureRetry;
    VrHudMeters            m_hudMeters;
    bool              m_hudMetersAvailable = false;
    VrHudMetersPlaced m_hudMetersPlaced;
    Com<IDirect3DTexture9> m_hudTexture;
    Com<IDirect3DTexture9> m_hudPanelTexture;
    Com<IDirect3DTexture9> m_menuTexture;
    InterfaceLayer m_layer = InterfaceLayer::None;

    // Health bar, compass, action points, ammunition and interaction prompt,
    // drawn by the right eye's interface pass in game and cut out into the
    // hand panels' textures
    VrActivateTarget       m_activateTarget;
    Com<IDirect3DTexture9> m_handHudTexture;
    Com<IDirect3DTexture9> m_wristTexture;
    Com<IDirect3DTexture9> m_promptTexture;
    VrWristGaze            m_wristGaze;
    VrPromptHand           m_promptHand;
    VrHand                 m_promptAt = VrHand::Right;
    VrPromptIcon           m_promptIcon;
    bool   m_handHudAvailable = false;
    bool   m_promptAvailable  = false;
    bool   m_handHudRendered  = false;
    bool   m_wristShown       = false;
    bool   m_promptShown      = false;
    bool   m_loggedHandHudCrops = false;
    bool   m_loggedWrist      = false;
    bool   m_loggedPrompt     = false;
    bool   m_loggedLeftPrompt = false;
    bool   m_loggedHandHudFailure = false;
    bool   m_hudAvailable  = false;
    bool   m_hudRendered   = false;
    bool   m_menuRendered  = false;
    bool   m_hudIsolated   = false;
    bool   m_hudShown      = false;

    // The Pip-Boy is not on the panel, but the menus the game draws over
    // it, such as message boxes, are: the panel is shown only while the
    // left eye's pass finds one
    bool   m_overPipBoy    = false;
    bool   m_menuDrawn     = false;
    bool   m_interfaceFailed = false;
    bool   m_loggedHudFailure = false;

    // The game's blurred, frozen menu background is turned off, so that the
    // world stays live and in stereo behind menus opened in game
    bool   m_menuBackgroundFound = false;
    bool   m_loggedMenuBackground = false;

    // That branch of the game also draws the 3D scenes of menus such as
    // lockpicking, so they are drawn into the menu panel instead
    VrMenuScenes            m_menuScenes;
    Com<IDirect3DSurface9>     m_menuDepth;
    Com<IDirect3DStateBlock9>  m_menuSceneState;
    bool   m_menuDepthFailed = false;
    bool   m_loggedMenuDepthChange = false;

    // Controller input for the game, and the head driving the player's look
    VrControls          m_controls;

    // The first-person weapon, drawn in the hand when it is installed
    std::unique_ptr<VrWeaponHand> m_weaponHand;
    std::unique_ptr<class VrSteadyAim> m_steadyAim;

    // Hits dealt by swinging the melee weapon in the hand
    std::unique_ptr<VrMeleeSwing> m_meleeSwing;

    // Grenades, mines and thrown weapons armed and thrown by hand
    std::unique_ptr<VrHandThrow>  m_handThrow;

    // Draws the images of the panels below, which it outlives
    std::unique_ptr<VrPainter>    m_painter;

    // Power attacks charged by holding the trigger, and their ring beside
    // the hand
    std::unique_ptr<VrPowerAttackRules> m_powerRules;
    std::unique_ptr<VrChargeRing>       m_chargeRing;
    std::unique_ptr<VrPaintPanel>       m_gunsight;
    std::unique_ptr<VrPaintPanel>       m_planeHud;    // 20/11: the aircraft's instruments in its cockpit
    float                               m_planeHudWait = 0.0f;
    bool                                m_planeHudOn = false;   // 20/11: rejected ("horrible"); the model's needles instead
    bool                                m_gunsightPainted = false;
    bool                                m_aircraftCulled  = false;
    VrGameCameraPose                    m_aircraftAim     = { };
    bool                                m_hasAircraftAim  = false;

    /// 26/10: flying, the gunsight over the guns' line and the player's own model culled
    void updateAircraftView(VrGameStateKind state);
    VrGameImages                        m_gameImages;
    std::unique_ptr<VrQuickWheel>       m_quickWheel;
    std::unique_ptr<VrAmmoLabel>        m_ammoLabel;
    std::unique_ptr<VrHolsterLabels>    m_holsterLabels;
    // 12/11 (co-op): the other players' name tags and down plates, and ours when we are down
    std::unique_ptr<VrNetTags>          m_netTags;
    std::unique_ptr<VrPvpFeedback>      m_pvpFeedback;   // 16/11: PvP hit/kill markers, death card, teammate outline
    void updateNetTags(VrGameStateKind state);
    // 02/11: the bullet time's limb aimed at, its name and hit chance
    std::unique_ptr<VrVatsLabel>        m_vatsLabel;
    // 07/11: the loot panel (MODWVR's), and whether it takes the take buttons and the right stick this frame
    std::unique_ptr<VrLootPanel>        m_lootPanel;
    bool                                m_lootTakes = false;
    void updateLootPanel(VrInputState& input, VrGameStateKind state);
    void updateLobbyScreen(VrInputState& input, VrGameStateKind state);
    // 02/11: the VR menu in tabs (Y+B), and the buttons held since it opened or closed
    std::unique_ptr<VrQuickMenu>        m_quickMenu;
    bool                                m_quickMenuCombo = false;
    // 03/12 (user: "a MARK button for the visual bugs"; d3d9.vrMarkButton): both grips held, then Y = one marked block in the log.
    // m_markTaking: Y kept from everything until let go; m_markPending: the block is written later this frame (writeMark);
    // m_markLines: the lines only the body block knows (seats, body, hands), gathered there
    bool                                m_markYWas    = false;
    bool                                m_markTaking  = false;
    bool                                m_markPending = false;
    uint32_t                            m_markNo      = 0;
    std::chrono::steady_clock::time_point m_markAt   = { };
    std::string                         m_markInput;
    std::vector<std::string>            m_markLines;
    // the frame time, smoothed (ms), and the worst in the last 2 s window
    std::chrono::steady_clock::time_point m_markFrameWas = { };
    float                               m_markFrameMs = 0.0f;
    float                               m_markWorstMs = 0.0f;
    float                               m_markWorstNow = 0.0f;
    float                               m_markWindow  = 0.0f;
    void updateMarkChord(VrInputState& input, VrGameStateKind state);
    void writeMark(const VrInputState& input, VrGameStateKind state);
    // 11/11: the co-op rooms' screen; the controls held when it closed, kept from the game until let go
    std::unique_ptr<VrNetLobbyScreen>   m_lobbyScreen;
    // 15/11 (PvP stage 1): the PvP screen and the match's scoreboard (vr_pvp_screen.cpp)
    std::unique_ptr<VrPvpScreen>        m_pvpScreen;
    bool                                m_pvpYWas = false;
    uint32_t                            m_lobbyEat = 0;
    // 11/11: the quick wheel on the right grip + trigger: held this frame, the trigger last frame, the two kept from the
    // game until both are let go
    bool                                m_wheelChord   = false;
    bool                                m_wheelTrigWas = false;
    bool                                m_wheelEat     = false;
    // 19/11 (d3d9.vrWheelBothHands): the left hand's grip + trigger opens the wheel at the left hand
    bool                                m_wheelChordLeft = false;
    bool                                m_wheelTrigWasLeft = false;
    bool                                m_wheelEatLeft = false;
    uint32_t                            m_wheelHand    = 1;
    // 19/11: each hand's raw grip the last frame (a sticky second weapon is put back by its squeeze at a holster)
    bool                                m_offhandGripWas[2] = { };
    // 02/11: the eyes on the bullet time's last marked shot's camera
    bool                                m_bulletCinema = false;
    VrGameCameraPose                    m_ownCameraPose = { };
    std::unique_ptr<VrTitanMap>         m_titanMap;
    std::unique_ptr<VrCabinPanel>       m_cabinPanel;
    std::unique_ptr<VrPaintPanel>       m_cabinPrompt;
    std::unique_ptr<VrPaintList>        m_cabinPromptList;
    std::string                         m_cabinPromptText;
    bool                                m_cabinPromptShown = false;
    VrCabinView                         m_cabinView;
    uint32_t                            m_cabinFrame = 0;
    uint32_t                            m_cabinRadarFrame = 0;
    uint32_t                            m_cabinMapFrame = 0;
    uint32_t                            m_cabinMapZoom = 1;
    int32_t                             m_cabinHovered = -1;
    int32_t                             m_cabinPressed = -1;
    uint32_t                            m_cabinPressedFrames = 0;
    bool                                m_cabinTouching[2] = { };
    bool                                m_cabinLaserHeld = false;
    bool                                m_cabinLaserWas = false;
    // The left hand held ammunition at the last frame, and the reload
    // button was down
    bool                                m_ammoInHand     = false;
    bool                                m_ammoButtonDown = false;
    VrPowerCharge       m_powerCharge;
    VrPowerRefusal      m_powerRefusal;
    uint32_t            m_loggedPowerHits = 0;

    // The game's console, typed in on a terminal with the lasers
    std::unique_ptr<VrConsoleTerminal> m_terminal;

    // The activation target, picked along the hands instead of the view
    std::unique_ptr<VrHandActivatePick> m_handPick;
    VrVector3           m_eyePosition;
    bool                m_warthogEjectTookA = false;   // 29/11 (vr_warthog_diag): our magazine eject kept this frame's A from the game

    // The sky, centred on the eye being drawn when it is installed
    std::unique_ptr<VrSkyAnchor> m_skyAnchor;

    // The game's visibility pass, which runs before the frame is drawn,
    // culls for the latest head pose and both eyes' field of view
    std::unique_ptr<VrCullingCamera> m_cullingCamera;
    VrFov               m_cullingFov;
    bool                m_hasCullingFov = false;

    // 13/11 (user: flying the Vertibird, his or the friend's, parts of the map vanish): while the eyes are drawn far from
    // the game's camera (aircraft cockpit, a seat in the other player's aircraft, a cinema camera), the visibility pass
    // culls from the eyes' last base instead (d3d9.vrCullFromEyes), one frame ahead along its motion, a wider margin
    bool                m_cullFromEyes = false;
    VrGameCameraPose    m_cullPose = { };
    VrGameCameraPose    m_cullPoseLast = { };
    bool                m_hasCullPoseLast = false;
    VrFov               m_cullingFovWide;
    uint32_t            m_cullFromEyesPasses = 0;
    uint32_t            m_cullFromEyesLogs = 0;
    float               m_cullFromEyesLogClock = 0.0f;

    // The Pip-Boy over the live world. Its screen pass moves the camera into
    // the first-person drawing space, offset from the world by this shift.
    std::unique_ptr<VrPipBoyRender> m_pipBoyRender;

    // The Pip-Boy opens and closes without the arm animations
    std::unique_ptr<VrPipBoyAnimation> m_pipBoyAnimation;

    // The player's weapon stays drawn, without the draw and holster animations
    std::unique_ptr<VrWeaponDrawn> m_weaponDrawn;
    VrHolsterHand       m_holster;
    // 07/11 (user: MODWVR's draw from the back and passing between the hands): its holsters and hands
    VrModwvrHolster      m_modwvrHolster;
    /// 14/11: MODWVR 1.1.5's eight numbered holsters and hold A / X (vr_holsters8.cpp); the hands' A / X as pressed this frame (X, A)
    VrHolsters8         m_holsters8;
    bool                m_holsterKey[2]  = { };
    /// 14/11: Filthy Casual TTR's snacks / empty bottles (vr_filthy_snacks.cpp): the grips as pressed at the frame's start, the holster's
    /// hold A / X use this frame, and the physics grab's grip / free hand for the empty bottle
    bool                m_snackRawGrip[2] = { };
    bool                m_snackUsed[2]    = { };
    bool                m_snackGrip[2]    = { };
    bool                m_snackFree[2]    = { };
    bool                m_holsterKeyWas  = false;
    bool                m_holsterAWas    = false;
    bool                m_ttSupport      = false;
    uint32_t            m_ttSupportFrames = 0;
    bool                m_ttSupportGripWas = false;
    bool                m_ttWasOut       = false;
    // 07/11: MODWVR's pouch on the chest (game world), for its spare drawn there
    VrVector3           m_pouchAt;
    VrVector3           m_pouchForward;
    bool                m_hasPouchAt     = false;
    // 11/11: the magazine editor's place at the holster (the left hip, game world); its draw for a magazine waits
    // until (GetTickCount64)
    VrVector3           m_editHolsterAt;
    bool                m_hasEditHolster = false;
    bool                m_editHolsterOn  = false;
    bool                m_editTriggerWas = false;
    uint64_t            m_editTakeUntil  = 0;

    // The idle camera off and the kill camera in first person
    std::unique_ptr<VrComfortSettings> m_comfortSettings;

    // The other actors look at the head
    std::unique_ptr<VrNpcGaze> m_npcGaze;

    // Reloading with the hands
    std::unique_ptr<VrManualReload> m_manualReload;

    // World objects held with the hands
    std::unique_ptr<VrPhysicsGrab> m_physicsGrab;

    // Keeps each drawn hand on the object it holds
    std::array<VrGrabHandGlue, VrHandCount> m_grabGlue;

    // Closes each drawn hand's fingers on the object it holds
    std::array<VrGrabFingerBlend, VrHandCount> m_grabFingers;

    // Makes the parts of the weapon the reload needs worked glow
    std::unique_ptr<VrPartHighlight> m_partHighlight;

    // God mode, weapons and ammunition, for testing (d3d9.vrDeveloperMode)
    std::unique_ptr<VrDeveloperMode> m_developerMode;

    // The game's frame timer, measured against real time
    std::unique_ptr<VrGameTimer> m_gameTimer;
    std::unique_ptr<VrRenderPasses> m_renderPasses;
    // 25/11: upstream v1.0's occlusion culling (d3d9.vrOcclusionCulling), see vr_occlusion_culling.h
    std::unique_ptr<VrOcclusionCulling> m_occlusion;

    VrVector3           m_screenShift;
    bool                m_screenPass = false;

    // The Pip-Boy opens when the player looks at the left forearm, and
    // closes through the menu's back button on the next frame when the
    // player looks away. A menu drawn over it on the previous frame keeps
    // it open.
    VrPipBoyControl     m_pipBoyControl;
    VrPipBoyGaze        m_pipBoyGaze;
    bool                m_pipBoyGazeAvailable = false;
    bool                m_closePipBoy = false;
    // The game's Pip-Boy control is blocked until the back button that
    // closed the Pip-Boy has been released and seen by the game
    uint32_t            m_pipBoyBackFrames = 0;
    bool                m_menuOverPipBoy = false;
    bool                m_loggedPipBoyGaze = false;
    /// 14/11: the right trigger (Attack) was pressed last frame, for the Pip-Boy's button gate (vrPipBoyOpenNeedsButton)
    bool                m_pipOpenAttackWas = false;
    /// 14/11: the right trigger as pulled this frame (before any mask), the previous frame's, and the pull being taken from the game
    /// because the hand is at the wrist (no shot); see renderFrame
    bool                m_pipOpenRawAttack = false;
    bool                m_pipOpenRawWas    = false;
    bool                m_pipOpenEat       = false;
    /// 23/11 (d3d9.vrPipBoyNoFire): the right trigger taken from the game until this time (ms, steady clock): the hand at the wrist / the lid, the Pip-Boy up, and 0.3 s after
    int64_t             m_pipNoFireUntil   = 0;
    bool                m_pipNoFireLogged  = false;
    /// 16/11: the grips (left TwoHandGrip, right Grab) and triggers (left Magazine, right Attack) as the player pulled them, before the left-hand
    /// weapon's swap and every mask: the second gun (vr_offhand.cpp) reads these
    bool                m_dwRawGrip[2]    = { };
    bool                m_dwRawTrigger[2] = { };
    /// 14/11: the purple balls were placed this frame (renderFrame), so renderEye places them again before each eye
    bool                m_slotBallsThisFrame = false;
    bool                m_loggedPipBoyGazeAway = false;
    bool                m_rightHandAtPipBoy = false;
    // 12/11: the Pip-Boy editor: the right hand holds the Pip-Boy; its grip and A as on the last frame; the grip pressed
    // away from the Pip-Boy (left to the game until let go); the right grip and A kept from the game
    bool                m_pipAdjHolding = false;
    bool                m_pipAdjGrabWas = false;
    bool                m_pipAdjAWas = false;
    bool                m_pipAdjGrabElsewhere = false;
    bool                m_pipAdjTaken = false;
    // 12/11 (user: walking with the Pip-Boy open): the right hand is near its screen (the Pip-Boy takes the controls) / away (they walk)
    bool                m_pipHandNear = false;
    bool                m_pipHandAway = false;
    float               m_pipInputLog = 0.0f;
    uint32_t            m_pipWalkAsked = 0;
    uint32_t            m_pipWalkMoved = 0;
    uint32_t            m_pipWalkFrames = 0;
    bool                m_pipWalkHas = false;
    VrVector3           m_pipWalkLast = { };
    // 12/11: the held Pip-Boy (Type=Handheld): the way in use, in the left hand, the left grip as on the last frame, how
    // long it has been let go, the hip (tracking space, a left controller hanging there) and the body's heading for it
    bool                m_hhActive = false;
    bool                m_hhInHand = false;
    bool                m_hhGripWas = false;
    bool                m_hhHasHip = false;
    bool                m_hhYawSet = false;
    float               m_hhLetGo = 0.0f;
    float               m_hhBodyYaw = 0.0f;
    float               m_hhDiagWait = 0.0f;
    uint32_t            m_hhDiagLogs = 0;
    uint32_t            m_hhGazeLogs = 0;
    VrPose              m_hhHip;
    // 12/11: a held Pip-Boy's opening and closing timed: when it came near the eyes, its open and close asked
    bool                m_hhNearSet = false;
    bool                m_hhOpenAsked = false;
    bool                m_hhCloseAsked = false;
    uint32_t            m_hhTimeLogs = 0;
    bool                m_loggedSelectClose = false;
    high_resolution_clock::time_point m_hhNearAt;
    high_resolution_clock::time_point m_hhOpenAskedAt;
    high_resolution_clock::time_point m_hhCloseAskedAt;
    // 12/11: the Pip-Boy editor at a held Pip-Boy in the hand: B as on the last frame; this frame's finger editing
    // (the editor's right hand at it), A's next finger, B's reset, the right stick
    bool                m_pipAdjBWas = false;
    bool                m_pipFingerEdit = false;
    bool                m_pipFingerNext = false;
    bool                m_pipFingerReset = false;
    float               m_pipFingerStick = 0.0f;
    // Size the Pip-Boy grows to while it is open, for players who cannot
    // read it at the game's size
    VrPipBoyGrowth      m_pipBoyGrowth;
    float               m_pipBoyScale = 1.0f;
    bool                m_loggedPipBoyLight = false;

    // Thread that runs the game's main loop, and whether Main::Swap ran
    // since the previous present. A present on that thread without a swap
    // comes from a loop of the game that blocks the main loop.
    DWORD  m_mainThread    = 0;
    bool   m_swapped       = false;
    // Whether the runtime paced the current frame of the main loop
    bool   m_paced         = false;
    bool   m_loggedImmediatePresent = false;
    high_resolution_clock::time_point m_blockedInputTime;
    bool   m_blockedInput  = false;
    bool   m_loggedBlockedInput = false;
    // 28/10: held while the main loop makes a frame; a present without a swap (the loading screens) hands one in
    // only when it is free
    std::mutex m_frameLock;
    uint32_t   m_blockedFrames = 0;
    // 28/10: frames the main loop handed in; none from elsewhere before 60 of them
    uint32_t   m_mainFrames    = 0;
    DWORD      m_loggedBlockedThread = 0;
    // 28/10: the main menu's panel following the head
    high_resolution_clock::time_point m_panelFollowTime;
    bool       m_panelTurning = false;

    // 28/10: the calibration, the notice in front of the head, and holding the grip to skip a movie
    VrCalibration                 m_calibration;
    std::unique_ptr<VrNotice>     m_notice;
    bool                          m_noticeShown = false;
    float                         m_skipHeld     = 0.0f;
    float                         m_skipPressFor = 0.0f;
    bool                          m_loggedBodyHeight = false;
    bool                          m_loggedHolsterBlocked = false;
    // 02/11 (user, Hard Bullet: the weapon held while the grip is squeezed, let go it falls): the melee weapon in the
    // hand, whether its grip has been squeezed since it came to the hand, how long it has been open, the drop script
    const uint8_t*                m_gripHoldForm = nullptr;
    bool                          m_gripHoldArmed = false;
    float                         m_gripOpenFor = 0.0f;
    std::chrono::steady_clock::time_point m_gripHoldLast = { };
    void*                         m_dropScript = nullptr;
    bool                          m_dropTried = false;
    uint32_t                      m_gripHoldLogs = 0;
    // 28/10: the right grip last frame (the stuck knife's presses)
    bool                          m_rightGripWas = false;
    // 28/10: the right grip held this long, the right hand's speed (game units a second), where it was, the knife
    // called back during this hold
    float                         m_rightGripFor = 0.0f;
    VrVector3                     m_rightHandSpeed = { };
    VrVector3                     m_rightHandWas = { };
    bool                          m_hasRightHandWas = false;
    bool                          m_knifeCalled = false;
    bool                          m_throwLaser  = false;
    // 28/10 (user: the grip held longer, more force, more chance to blow a part up): the throw's charge (0 to 1),
    // below 0 when none is being held
    float                         m_throwCharge = -1.0f;
    // 28/10 (user: as V.A.T.S.: mark where it goes, then throw): the point marked, against its bone
    uintptr_t                     m_throwMarkBone = 0;
    VrVector3                     m_throwMarkIn   = { };
    // 28/10 (user: for an NPC walking): the point marked's speed (game units a second), where it was
    VrVector3                     m_throwMarkSpeed = { };
    VrVector3                     m_throwMarkWas   = { };
    bool                          m_hasThrowMarkWas = false;
    // 28/10: the weapon equipped last frame
    const uint8_t*                m_lastEquipped = nullptr;

    // Latest tracked head pose, used to place the panel
    VrPose m_headPose;
    bool   m_hasHeadPose   = false;

    // 17/11 (user: "walking backwards the holster spheres trail behind"; the log coldre-atras): the body's bones the holsters follow, taken when the body was posed (a frame
    // before the holsters' update) as an offset from the head in tracking space (metres) with the bone's own axes there: the holsters put it at the head as it is now, so the
    // world's movement (the thumbstick's locomotion) between the two frames cannot leave them behind
    struct AnchorTrack {
      bool      known = false;
      VrVector3 fromHead = { };
      VrVector3 axis[3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
      // 18/11: tracking metres in one of the body's own metres (its scale over the world's: MODWVR's offsets are x U = units per metre x the player's scale)
      float     metre = 1.0f;
      // 18/11 (holsters8-body.json): the bone's world scale (a joint shrunk away is near 0)
      float     scale = 1.0f;
    };
    AnchorTrack m_anchorTrack[10];
    // 18/11 (fnvvr\holsters8-body.json for the holster editor): the body's main joints (VrPlayerBody::jointWorld) and the game's ground under it, taken only while an export waits
    AnchorTrack m_jointTrack[16];
    AnchorTrack m_groundTrack;
    bool        m_holsters8Ran = false;

    // The panel shows the whole frame. The staging texture is only used
    // when the backbuffer has an alpha channel, see copyPanelImage.
    Com<IDirect3DTexture9> m_panelTexture;
    Com<IDirect3DTexture9> m_panelStaging;
    VrPose m_panelPose;
    float  m_panelWidth    = 0.0f;

    // The actor a dialogue focused on this frame, and the one the menu
    // panel was placed for: a dialogue's panel is placed between the head
    // and the speaker's head
    void*  m_dialogueSpeaker = nullptr;
    void*  m_panelSpeaker    = nullptr;
    bool   m_loggedSpeakerPanel = false;
    VrPanelPlacement m_menuPanel;
    bool   m_panelShown    = false;
    bool   m_panelPlacedWithHead = false;
    bool   m_panelShowsMenu = false;
    bool   m_panelFailed   = false;
    bool   m_loggedPanelFailure = false;

    VrPose m_reference;
    bool   m_hasReference  = false;
    /// 26/10: the head's last pose, a jump of it is a recentre
    VrPose m_lastHead;
    bool   m_hasLastHead   = false;
    bool   m_texturesFailed = false;
    bool   m_loggedStart   = false;
    bool   m_loggedFailure = false;

    // Geometry logs, to compare headsets whose image looks distorted. The
    // game's own frustum changes during dialogue zooms, so only the first
    // changes are logged
    constexpr static uint32_t MaxGameFrustumLogs = 8;
    float    m_loggedGameFrustum[4] = { };
    uint32_t m_gameFrustumLogs      = 0;
    uint32_t m_loggedTargetWidth    = 0;
    uint32_t m_loggedTargetHeight   = 0;
    bool     m_loggedEyeFrustum     = false;
    bool     m_warnedEyeFrustum     = false;

    static void __fastcall swapHook(
            void*                 main,
            void*                 unused);

    static void __fastcall renderInterfaceHook(
            void*                 interfaceManager,
            void*                 unused,
            void*                 arg0,
            uint32_t              arg1);

    static void __cdecl interfaceCullHook(
            void*                 camera,
            void*                 sceneGraph,
            void*                 data);

    static void __fastcall accumTaskHook(
            void*                 manager,
            void*                 unused,
            uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4,
            uint32_t a5, uint32_t a6, uint32_t a7, uint32_t a8);

    static void __fastcall placeCameraHook(
            void*                 main,
            void*                 unused);

    static void __fastcall cameraUpdateHook(
            void*                 camera,
            void*                 unused,
            void*                 updateData);

    void renderFrame(void* main);

    void disableStaticMenuBackground();

    void renderPanelFrame(void* main, VrGameStateKind state);
    // 05/12 round 5 (perf-0512, d3d9.vrTitanMenuPreload): the shots' tracers and BT's world model read on a main-menu frame
    void titanMenuPreload();
    void parachuteMenuPreload();   // 05/12 round 7 (perf-0512)

    void trackHead(const VrInputState& input);

    void updateBlockedInput();
    // 28/10: the body matched to the calibration (the eyes' height, the hands' reach, the aim angle)
    void updateBodyMatch(VrInputState& input, VrGameStateKind state);

    // 29/10: seated or standing, found from the head's height
    void updatePosture(const VrInputState& input, bool recentred, float dt);
    float                         m_postureOther = 0.0f;
    // 28/10: the calibration's steps, or skipping a movie, in front of the head
    void updateNotice(const VrInputState& input, float dt);
    bool submitBlockedFrame();
    void followPanel(float distance);

    VrGameStateKind readGameState();

    bool createEyeTextures();

    void renderEye(
            uint32_t              eye,
      const VrEyeView&            view,
            void*                 main);

    /// 27/10: the scope's own view, drawn by the game from the eyepiece (vr_scope.h), not presented
    void renderScopeView(const VrGameCameraPose& pose, const VrGameFrustum& frustum, void* main);
    /// 20/11: d3d9.vrScopeHealPass: after the scope's own view, the world culled from the left eye's camera (its scene not drawn)
    void renderHealPass(const VrEyeView& view, void* main);
    bool             m_loggedScopePort = false;
    bool             m_scopePass = false;
    bool             m_healPass  = false;   // 20/11: inside the healing pass (not presented)
    VrGameCameraPose m_scopePose;
    VrGameFrustum    m_scopeFrustum;
    VrEyeView        m_scopeEyeView;

    void applyEyePose();

    void setScreenPass(const VrVector3* shift);

    void updateWeaponHand(const VrInputState& input, VrGameStateKind state,
      const VrGameCameraPose& gameCamera, float dt);

    void updateHandPick(const VrInputState& input, VrGameStateKind state);

    void updateNpcGaze();

    void updateMeleeSwing(const VrInputState& input, VrGameStateKind state, float dt);

    void updateHandThrow(const VrInputState& input, VrGameStateKind state, float dt);

    // 08/11: the Stimpak at the neck: a free hand's grip there takes one out; the trigger held, once it has been away from
    // the body, driven into the body fast enough it is used. Its grip and trigger are nobody else's meanwhile
    void updateStimGrips(VrInputState& input, VrGameStateKind state);
    /// 14/11: Filthy Casual TTR's snacks / empty bottles (vr_filthy_snacks.cpp), after the holsters
    void updateSnacks(const VrInputState& input, VrGameStateKind state);
    /// 14/11: Filthy Casual TTR's creature rides (vr_creature_ride.cpp): the hands / sticks for its tick, what it takes from the game
    void updateCreatureRide(VrInputState& input, VrGameStateKind state);
    void updateStimpak(const VrInputState& input, VrGameStateKind state, float dt);
    void stimScripts();

    struct VrStimSample {
      float     at;
      VrVector3 tip;
      VrVector3 back;
      float     tipSpeed;
      float     backSpeed;
    };

    static constexpr uint32_t StimSamples = 24;

    void*        m_stimCount    = nullptr;
    void*        m_stimUse      = nullptr;
    bool         m_stimScripts  = false;
    int32_t      m_stimHand     = -1;
    bool         m_stimTaken[2]   = { false, false };
    bool         m_stimGripWas[2] = { false, false };
    bool         m_stimTrigger[2] = { false, false };
    bool         m_stimArmed    = false;
    bool         m_stimAway     = false;
    bool         m_stimWasIn    = false;
    bool         m_stimInjecting = false;
    float        m_stimInjectFor = 0.0f;
    float        m_stimFar      = 0.0f;
    float        m_stimClock    = 0.0f;
    VrStimSample m_stimHistory[StimSamples] = { };
    uint32_t     m_stimHistoryCount = 0;
    uint32_t     m_stimHistoryNext  = 0;
    uint32_t     m_stimLogs     = 0;

    void updateManualReload(const VrInputState& input, VrGameStateKind state, float dt);

    void updateTitanControls(const VrInputState& input, VrGameStateKind state, float dt);

    /// 25/10: the flight mods' aircraft piloted with the controllers (their scripts' keys and mouse)
    void updateAircraftControls(const VrInputState& input, VrGameStateKind state, float dt);

    static constexpr uint32_t TitanKeyCount     = 7;
    static constexpr float TitanStickThreshold  = 0.35f;
    static constexpr float TitanRunThreshold    = 0.85f;
    static constexpr float TitanRunRelease      = 0.5f;

    // TitanFallout's Follow hotkey (DIK_NUMPAD8, its default), pressed this often with nobody in the Titan
    static constexpr WORD  TitanFollowScanCode  = 0x48;  // DIK_NUMPAD8, TitanFallout's Follow hotkey

    bool  m_titanRun        = false;
    bool  m_titanRunClick   = false;
    float m_titanRest       = 0.0f;
    bool  m_titanFireDown   = false;

    // The map screen on the left console: pointed at by the left hand, its trigger held since it opened the Pip-Boy
    // there, the Pip-Boy open there (and for how long)
    bool             m_titanMapPointed   = false;
    VrVector2        m_titanMapPoint     = { };
    // 25/10: the pilot's sprint out of the Titan (the left stick's click while moving), the click it took, the stick's
    // rest that ends it
    bool             m_playerSprint      = false;
    bool             m_wasPiloting       = false;
    bool             m_titanKeysCleared  = false;
    bool             m_sprintClick       = false;
    bool             m_sprintSwallow     = false;
    float            m_sprintRest        = 0.0f;
    // 07/11: the right stick's moves (up flicked jumps, held while walking runs, down crouches)
    float            m_stickUpFor        = 0.0f;
    float            m_jumpPressFor      = 0.0f;
    float            m_sneakPressFor     = 0.0f;
    bool             m_stickSprint       = false;
    // 09/12 (andar0912, vr_modwvr_move.cpp): MODWVR's sprint click (held time, -1 none; since let go), the right stick's sprint, last frame
    // in a vehicle's / seat's camera, on foot this frame
    float            m_mwClickHeld       = -1.0f;
    float            m_mwClickSince      = 0.0f;
    bool             m_mwClickCandidate  = false;
    bool             m_mwStickSprintWas  = false;
    bool             m_mwStickSprint     = false;
    bool             m_mwVehicleLast     = false;
    bool             m_mwOnFoot          = false;
    // 12/11: lying, the pace held to a crawl and no jump or sprint (logged once)
    bool             m_lieCrawl          = false;
    bool             m_sprintFromStick   = false;
    bool             m_stickDownWas      = false;
    bool             m_loggedFistOnHand  = false;
    /// 10/11: the right stick's stage: standing (0), crouched (1), lying (2)
    uint32_t         m_stickStage        = 0;
    bool             m_sneakFromStick    = false;
    bool             m_sneakButtonMode   = true;
    // 08/11: where the feet were last frame (walking, no one is seated by a script)
    VrVector3        m_standFeet;
    bool             m_hasStandFeet      = false;
    // 07/11: lying down by the right stick pushed down twice
    bool             m_stickLie          = false;
    float            m_stickClock        = 0.0f;
    float            m_lastDownPush      = -10.0f;
    uint32_t         m_stickMoveLogs     = 0;
    void updateRightStickMoves(VrInputState& input, VrGameStateKind state, float dt);

    void updatePlayerSprint(VrInputState& input, VrGameStateKind state, float dt);

    /**
     * \brief 28/10: the eyes, the hands and the body a step on towards a person the player is blocked by
     */
    void updateNearStep(const VrInputState& input, VrGameStateKind state, float dt);

    // 27/10: FNVVRMC's climbing: a grip with its hand on a wall, a rock, a ledge or the ground holds on there, the
    // body moved so the hand stays where it grabbed
    void updateClimbGrips(VrInputState& input, VrGameStateKind state);
    void updateClimb(const VrInputState& input, VrGameStateKind state, float dt);
    bool      m_climbGripWas[2]   = { };
    bool      m_climbHand[2]      = { };
    bool      m_climbAnchorSet[2] = { };
    VrVector3 m_climbAnchor[2];
    VrVector3 m_climbVelocity;
    bool      m_climbing          = false;
    bool      m_climbCameraLive   = false;
    uint32_t  m_climbLogs         = 0;

    bool             m_titanMapTrigger[2] = { };
    bool             m_titanMapHeld[2]    = { };
    bool             m_titanPipOnConsole = false;
    float            m_titanPipTime      = 0.0f;
    VrPanelPlacement m_titanPipPanel;
    // 29/10: the Pip-Boy's screen in front of the player (VR menu's "Tela do Pip-Boy"), placed when it opens
    static constexpr float PipBoyFrontDistance = 0.85f;
    static constexpr float PipBoyFrontWidth    = 0.9f;
    static constexpr float PipBoyFrontDown     = 0.08f;
    bool             m_pipFrontShown  = false;
    bool             m_loggedPipBoyStick = false;
    bool             m_pipFrontPlaced = false;
    VrPose           m_pipFrontPose;
    VrPanelPlacement m_pipFrontPanel;
    static constexpr float TitanFollowEvery     = 3.0f;
    static constexpr float TitanFollowHold      = 0.3f;

    float m_titanFollowTime   = 0.0f;
    bool  m_titanFollowDown   = false;
    bool  m_loggedTitanFollow = false;
    static constexpr uint32_t TitanRepressFrames = 3;

    uint32_t m_titanRepress = 0;

    static constexpr float TitanExitHoldTime = 0.6f;

    // The HUD on the cockpit's glass: metres ahead of the eyes and below them, and its size to the wrist's
    static constexpr float TitanHudForward = 0.62f;
    static constexpr float TitanHudDrop    = 0.30f;
    static constexpr float TitanHudSize    = 1.8f;

    bool m_loggedTitanHud = false;
    bool m_titanReloadDown = false;

    // 25/10: the aircraft (P-51, Bronco), its keys held for its script, the mouse's fraction of a pixel to go
    static constexpr uint32_t AircraftKeyCount = 11;
    static constexpr float    AircraftMouseRate = 900.0f;  // pixels a second, the right stick pushed to its end
    static constexpr float    AircraftSightDistance = 250.0f;  // metres ahead along the guns' line
    static constexpr float    AircraftSightSize     = 0.045f;  // width for its distance
    VrAircraft m_aircraft;
    VrPlayerBody m_body;
    bool         m_loggedBodyHands = false;
    float        m_bodyDiagWait    = 0.0f;
    static constexpr float BodyWristBehindGrip = 0.07f;  // metres
    static constexpr float BodyForearm         = 0.25f;  // metres, the layer's left forearm from its wrist
    bool       m_aircraftKeys[AircraftKeyCount] = { };
    // 08/11: the XRE Vertibird: the keys its script reads, how much of a press each stick's axis has saved up
    void updateVertibirdControls(const VrInputState& input, VrGameStateKind state);
    // 08/11: the XRE Smart Arms' guided missiles: whether its plugin is loaded (-1 not asked yet), the mouse buttons held
    void updateGuidedMissiles(const VrInputState& input, VrGameStateKind state);
    int32_t    m_smartArms = -1;
    bool       m_smartAim  = false;
    bool       m_smartFire = false;
    uint32_t   m_smartLogs = 0;
    static constexpr uint32_t VertibirdKeyCount = 21;
    bool       m_vertibirdKeys[VertibirdKeyCount] = { };
    uint32_t   m_vertibirdPanelKeys[VertibirdKeyCount] = { };
    bool       m_vertibirdPanelLand = false;
    float      m_vertibirdShare[4] = { };
    uint32_t   m_vertibirdExitHold = 0;
    uint32_t   m_vertibirdKeyLogs  = 0;
    bool       m_vertibirdFlying   = false;
    bool       m_vertibirdBWas     = false;
    bool       m_vertibirdOutArmed = false;
    bool       m_vertibirdGoingDown = false;
    float      m_vertibirdDt = 0.011f;
    VrVector3  m_vertibirdHeadForward = { 0.0f, 1.0f, 0.0f };
    VrVector3  m_vertibirdHeadAt = { };
    VrTurnInput m_vertibirdTurn { VrTurnConfig() };
    VrVector3  m_vertibirdWalkWay = { };
    VrVector3  m_vertibirdLegsWay = { 0.0f, 1.0f, 0.0f };
    float      m_vertibirdWalkSpeed = 0.0f;
    int32_t    m_vertibirdItem = -1;
    bool       m_vertibirdAWas = false;
    bool       m_vertibirdStickWas = false;
    bool       m_heliChase = false;            // 21/11: the helicopters' third-person view (asked)
    float      m_sightDistance = 0.0f;         // 21/11: the gunsight's eased distance
    bool       m_heliChaseOn = false;          // ... and in use this frame
    VrVector3  m_heliChaseForward = { 0.0f, 1.0f, 0.0f };
    VrGameCameraPose m_heliSeatPose = { };     // the cockpit's pose meanwhile (the body is posed from it)
    // 29/11 stage 3 (vr_warthog_diag): the Warthog's third-person view, its seat (the body posed from it) and its smoothed heading
    VrVector3        m_warthogLastEyes = { };   // 29/11 stage 16: the hands-after-switch diag in the car's frame
    bool             m_warthogChaseOn = false;
    bool             m_warthogBodyWas = false;
    float            m_warthogHandsDiag = 0.0f;   // 29/11 stage 11
    VrVector3        m_warthogChaseAnchor = { };  // 29/11 stage 12: the third-person view's gliding anchor
    VrGameCameraPose m_warthogSeatPose = { };
    VrVector3        m_warthogChaseForward = { 0.0f, 1.0f, 0.0f };
    // 12/11: held as he sat down (walked in with the left stick pushed, boarded with A): not passed on until let go
    bool       m_vertibirdClimbHeld = false;
    bool       m_vertibirdAHeld = false;
    bool       m_vertibirdTakeOffSaid = false;
    // 12/11: riding in another player's aircraft, standing in his cabin (for the log on each change)
    bool       m_rideStandingWas = false;
    bool       m_rideMenuSeatWas = false;
    int32_t    m_chuteState = 0;
    bool m_rotorSoundOn = false;
    bool       m_chuteHasZ = false;
    bool       m_chuteBWas = false;
    bool       m_chuteRestoreGravity = false;
    bool       m_chuteStickWas = false;
    bool       m_chuteAsking = false;
    int32_t    m_chuteAnim = 0;
    float      m_chuteEjectIn = 0.0f;
    bool       m_chuteViewThird = false;
    bool       m_chuteHasCamYaw = false;
    float      m_chuteAfter = 0.0f;
    VrVector3  m_chuteAt = { };
    float      m_chuteBodyYaw = 0.0f;
    float      m_chuteCamYaw = 0.0f;
    float      m_chuteLogWait = 0.0f;
    float      m_chuteLastZ = 0.0f;
    float      m_chuteSpeed = 0.0f;
    float      m_chuteDownFor = 0.0f;
    float      m_chuteRayWait = 0.0f;
    float      m_chuteHeight = 0.0f;
    float      m_chuteTime = 0.0f;
    float      m_chuteFall = 0.0f;
    float      m_chuteForward = 0.0f;
    float      m_chuteSide = 0.0f;
    float      m_chuteHeading = 0.0f;
    float      m_chuteGravity = 1.0f;
    bool       m_chuteArmed[2] = { };
    bool       m_chuteGripWas[2] = { };
    float      m_chuteArmY[2] = { };
    float      m_chuteArmTime[2] = { };
    int32_t    m_vertibirdBladesId = -1;
    bool       m_aircraftFire     = false;
    bool       m_wasFlying        = false;
    float      m_aircraftExitHold = 0.0f;
    VrVector2  m_aircraftMouse    = { };
    float      m_aircraftShare[4] = { };   // 21/11: the left stick's pulsed keys (W, S, A, D)
    bool       m_handStickHeld    = false;   // 20/11: d3d9.vrAircraftHandStick
    bool       m_heliAWas         = false;   // 05/12 build B: A's press for the personal helicopters' weapon switch
    VrVector3  m_handStickStart   = { };
    VrVector3  m_handStickForward = { };
    float      m_handStickLogTime = 0.0f;
    float      m_startCockpitTime = 0.0f;   // 20/11: d3d9.vrAircraftStartCockpit
    int32_t    m_startCockpitStep = 0;      // 0 waiting, 1 V held, 2 done
    bool       m_planeSeatedWas   = false;
    bool       m_planeChaseOn     = false;   // 22/11: the P-51's chase view with the body seated (d3d9.vrPlaneChaseBody), this frame
    bool       m_planeChaseSeatedWas = false;
    VrGameCameraPose m_planeChaseSeatPose = { };   // ... its pilot seat (the body is posed from it, as the helicopters')
    float      m_planePutAwayWait = 0.0f;
    bool       m_pipOpenAttackWasLogged = false;
    bool       m_aircraftMissileWas = false;
    bool       m_aircraftPipBoyWas = false;
    bool       m_planeMenuSaid = false;
    uint32_t   m_aircraftKeyLogs  = 0;
    bool m_titanActivateDown = false;
    static constexpr float TitanJumpTapTime  = 0.35f;

    bool  m_titanExitArmed = false;
    float m_titanExitHold  = 0.0f;

    // 25/10 (user: B sometimes does not get him out; log: B dropped for a frame while held, the hold started
    // again and Space was let go too soon for the script): B let go this briefly still counts as held, and
    // getting out holds Space for TitanExitPress, again after TitanExitGap while still in, TitanExitTries times
    static constexpr float    TitanExitDebounce = 0.2f;
    static constexpr float    TitanExitPress    = 0.6f;
    static constexpr float    TitanExitGap      = 0.3f;
    static constexpr uint32_t TitanExitTries    = 4;
    float    m_titanExitLetGo  = 0.0f;

    // 25/10 (user: BT's dodges on the grips): a grip tapped (pressed for less than TitanDashTap) dashes the Titan
    // the way the move stick points, or to the grip's side; held longer it stays BT's closed fist
    static constexpr float TitanDashTap = 0.25f;
    std::array<float, 2> m_dashGrip = { -1.0f, -1.0f };
    // 27/10 (user: V.A.T.S. in BT showing the shots on the NPCs, from outside, in several styles, one on the bullet):
    // piloting, while V.A.T.S. plays its shots, the eyes at a camera of one of the styles (see updateTitanCinema),
    // each time the next; a new target when the game's aim turns this far (radians)
    enum class CinemaStyle : uint32_t { Bullet, Close, Shoulder, Count };
    static constexpr float TitanCinemaRecut = 0.35f;
    bool     m_cinema          = false;
    CinemaStyle m_cinemaStyle  = CinemaStyle::Bullet;
    uint32_t m_cinemaCount     = 0;
    float    m_cinemaSide      = 1.0f;
    VrVector3 m_cinemaAim      = { };
    VrVector3 m_cinemaEyes     = { };
    VrVector3 m_cinemaTarget   = { };
    // the bullet's: since the shot (s, below 0 before it), from and to, and the time after V.A.T.S. ended
    float    m_bulletTime      = -1.0f;
    VrVector3 m_bulletFrom     = { };
    VrVector3 m_bulletTo       = { };
    float    m_cinemaAfter     = 0.0f;
    VrGameCameraPose m_cinemaPose;
    // 27/10: BT's eyes and aim while V.A.T.S.'s targets are chosen (its camera goes its own way as it plays)
    VrVector3 m_vatsEyes       = { };
    VrVector3 m_vatsAim        = { };
    bool     m_hasVatsAim      = false;

    void updateTitanCinema(VrGameStateKind state, float dt);

    // 27/10: the frame's real time (see frameSeconds): when the last frame started
    high_resolution_clock::time_point m_frameClock;
    bool     m_hasFrameClock   = false;

    /** The time since the last frame (s), within 1 ms and a tenth of a second; the headset's period at first */
    float frameSeconds(const VrFrameTiming& timing);

    // 27/10 (user: a small zoom aiming with BT's gun, as in Titanfall, on the whole view): A turns it on and off
    // while piloting (but for an execution); the view this much closer, eased over this (s); steadied, from where the
    // head has been looking over this (s)
    static constexpr float TitanZoom       = 1.3f;
    static constexpr float TitanZoomTime   = 0.15f;
    static constexpr float TitanZoomFollow = 2.0f;  // 27/10: 0.35 s still swept the world on a turn
    bool     m_titanZoom       = false;
    // 13/11 (d3d9.vrTitanThirdPerson): the third-person view asked (A) and in use, its heading and place followed
    bool      m_titanThird      = false;
    bool      m_titanThirdOn    = false;
    bool      m_titanThirdHas   = false;
    float     m_titanThirdYaw   = 0.0f;
    VrVector3 m_titanThirdAt    = { };
    bool     m_titanZoomClick  = false;
    float    m_titanZoomBlend  = 0.0f;
    bool     m_zoomAnchored    = false;
    VrQuaternion m_zoomAnchor;
    VrPose   m_zoomHead;

    /** The eye's frustum, narrowed by the Titan's zoom */
    VrGameFrustum eyeFrustum() const;
    float    m_titanExitPulse  = 0.0f;
    float    m_titanExitWait   = 0.0f;
    uint32_t m_titanExitTry    = 0;

    // A jump of the player within these metres, with this much climb or drop, is ridden over this many seconds
    static constexpr float TeleportRideMin   = 1.2f;
    static constexpr float TeleportRideMax   = 8.0f;
    static constexpr float TeleportRideClimb = 0.8f;
    static constexpr float TeleportRideTime  = 2.0f;
    static constexpr float TeleportRideFront = 2.6f;  // metres before the Titan the ride goes round by

    VrVector3 m_rideVia = { };

    VrVector3 m_lastCamera    = { };
    bool      m_hasLastCamera = false;
    VrVector3 m_rideStart     = { };
    VrVector3 m_rideOffset    = { };
    // 06/11: the eyes brought down to the game's camera while seated
    bool      m_seatedWas     = false;
    float     m_seatTarget    = 0.0f;
    float     m_seatOffset    = 0.0f;
    float     m_standCamera   = 0.0f;
    float     m_cameraHigh    = 0.0f;
    bool      m_lowCamera     = false;
    // 28/10: the blade's tip last frame, for its speed (a thrust impales a part cut off)
    VrVector3 m_bladeTipWas   = { };
    bool      m_hasBladeTipWas = false;
    // 01/11: the freelook logged once
    bool      m_loggedFreelook = false;
    float     m_impaledDepthWas = 0.0f;
    VrVector3 m_bladeCameraWas = { };
    VrVector3 m_bladeFlick = { };
    uint32_t  m_bladeFlickFrames = 0;
    // 31/10: frames the blade has been drawn back fast with something on it
    uint32_t m_bladeBackFrames = 0;
    std::chrono::steady_clock::time_point m_bladeTipAt = { };
    // 28/10: the step towards a person the player is blocked by (game units), and where the player was
    VrVector3 m_nearStep      = { };
    // 06/11: the eyes held back from a person standing too near
    VrVector3 m_nearPush      = { };
    uint32_t  m_nearPushLogs  = 0;
    // 17/11 (ASSISTIR O ALIADO, d3d9.vrPvpSpectate): down in a match: the eyes follow a living teammate (3 m behind, 1.2 m over)
    bool      m_specOn = false;
    uint8_t   m_specId = 0xFF;
    VrVector3 m_specAt = { };
    VrVector3 m_specHead0 = { };
    bool      m_specTriggerWas = false;
    VrVector3 m_settleOffset  = { };   // 05/11: from where he really is to where the eyes and the hands follow
    VrVector3 m_nearLast      = { };
    bool      m_hasNearLast   = false;
    bool      m_loggedNear    = false;
    bool      m_closeSlow     = true;
    float     m_rideTime      = 0.0f;
    bool      m_riding        = false;
    // 25/10: getting in (the ride up): the eyes go to BT's hand while it plays Titanfall's embark
    bool      m_rideEmbark    = false;
    // 25/10 (log: landing a jump lower, BT was put back up 2.3 m and the eyes rode as getting in): piloting, the
    // eyes ride only around getting in or out
    bool      m_rideTitanWas  = false;
    float     m_rideTitanTime = 10.0f;
    VrVector3 m_rideFrom      = { };
    static constexpr float EmbarkGrab    = 0.5f;   // s to reach BT's hand
    // 25/10 (user: the embark bugged, a plate in front getting in): the eyes leave BT's hand as it starts to rise
    // to the chest, and come into the cockpit round by the front of the hatch (not through the chest)
    static constexpr float EmbarkRelease = 1.15f;  // s, from here into the cockpit
    static constexpr float EmbarkFront   = 1.6f;   // m before the cockpit the way goes by
    VrVector3 m_rideLeave    = { };
    bool      m_rideLeft     = false;
    static constexpr float EmbarkOnHand  = 0.9f;   // m the eyes above BT's wrist

    bool     m_titanKeys[TitanKeyCount] = { };
    // 12/11 (friend's game: B held, Space pressed four times, never out; Shift held, no run): the DirectInput key pressed
    // for each of the Titan script's controls (W S A D Shift Space Q), the game's keyboard binding of the control it
    // stands for, looked at again every m_titanScanWait; the line logged of them; TitanFallout's Follow hotkey (its
    // global TitanFollowHotkey); TitanFallout.esp's load index (-1 not looked for, -2 not loaded); the logs of a key
    // pressed while the game window was not the active one
    uint32_t    m_titanScan[TitanKeyCount] = { 0x11, 0x1F, 0x1E, 0x20, 0x2A, 0x39, 0x10 };
    float       m_titanScanWait      = 0.0f;
    std::string m_titanScanText;
    uint32_t    m_titanFollowScan    = TitanFollowScanCode;
    int32_t     m_titanFalloutIndex  = -1;
    uint32_t    m_titanFocusLogs     = 0;

    bool     m_manualReloadWanted  = true;
    bool     m_manualReloadApplied = true;
    // 17/11: the hands' reload with its roles swapped this frame (the main gun in the left hand, the right hand takes the magazine)
    bool     m_reloadSwapped       = false;
    // 20/11 (d3d9.vrReloadLeftHandGun): the right hand within the magazine's reach of the well of the gun in the left hand (reserved: no support)
    bool     m_rightAtLeftGunWell  = false;
    uint32_t m_titanMissileLogs    = 0;
    uint32_t m_titanLogs           = 0;
    float    m_titanLogTime        = 0.0f;
    bool     m_titanLogged         = false;
    VrVector3 m_titanLogPosition   = { };
    void updateHolster(const VrInputState& input, VrGameStateKind state);

    void updateModwvrHolster(const VrInputState& input, VrGameStateKind state);
    // 18/11: the holsters' bones into their input; the places alone when the holsters' update did not run this frame
    void fillHolsterBones(VrHolsters8Input& h8, const VrVector3& head) const;
    void updateHolsterPlaces(const VrInputState& input, VrGameStateKind state);

    /// 07/11: that hand's grip is the holster's (it draws, or holds the weapon)
    bool handAtHolster(VrHand hand) const;
    /// 14/11: a place or holster this hand carries (its 3 s hold armed): A / X of that hand turns it off (updatePlaceRemoval)
    bool placeCarriedBy(uint32_t hand) const;
    void updatePlaceRemoval(const VrInputState& input);
    bool m_removeKeyWas[2] = { };

    void updatePhysicsGrab(const VrInputState& input, VrGameStateKind state);

    bool leftGripOnWeapon(const VrInputState& input) const;

    bool rightNearLeftGunWell(const VrControllerState* controllers);

    void updateQuickWheel(const VrInputState& input, VrGameStateKind state);

    void updateAmmoChoice(const VrInputState& input, VrGameStateKind state);

    void hideQuickPanels();

    bool updatePowerCharge(const VrInputState& input, int32_t& cost);

    void updateControls(const VrInputState& input, VrGameStateKind state, bool stereo, float dt);

    VrGameCameraPose handInGame(const VrControllerState& controller) const;

    /// 13/11: a point of the tracking space (m) in the game world (the purple balls of VrBodySlot)
    VrVector3 trackingPointInGame(const VrVector3& point) const;

    /// 13/11: MODWVR 1.1.4's hold-3-s move of the stim at the neck and of the ammo pouch (VrBodySlot)
    VrSlotHold m_neckHold[2] = { };
    /// 14/11: the places' resize by the other hand's grip while one is carried (vr_body_slots.h)
    VrSlotResize m_neckResize[2] = { };
    VrSlotResize m_pouchResize;
    VrSlotResize m_hhResize;
    bool         m_hhRightGripWas = false;
    bool         m_pouchRightWas  = false;
    VrSlotHold m_pouchHold   = { };
    /// 13/11: and of the held Pip-Boy's resting place
    VrSlotHold m_hhHold      = { };
    bool       m_pouchGripWas = false;
    bool       m_neckGripWas[2] = { };

    bool cullingView(VrGameCameraPose& pose, VrGameFrustum& frustum);

    bool sharedPassView(VrGameCameraPose& pose, VrGameFrustum& frustum);

    void updatePipBoyGaze(
      const VrInputState&         input,
            VrGameStateKind       state,
            float                 dt);

    /// 12/11: the right hand's distance to the open Pip-Boy's screen decides whether the Pip-Boy takes the controls (see VrControls::setPipBoyHandAway)
    void updatePipBoyHandInput(const VrInputState& input, bool open, float dt);

    bool isRightHandAtPipBoy(
      const VrInputState&         input,
            VrGameStateKind       state);

    /// 12/11: the Pip-Boy editor: the right grip at the Pip-Boy holds it, A puts its own place back; both kept from
    /// the game meanwhile
    void updatePipBoyAdjust(
            VrInputState&         input,
            VrGameStateKind       state);

    /// 12/11: a held Pip-Boy (Type=Handheld): on the left hip until the left grip there takes it, back when let go;
    /// the left grip kept from the game while it holds it
    void updatePipBoyHandheld(
            VrInputState&         input,
            VrGameStateKind       state,
            float                 dt);

    /**
     * \brief Logs the frustum the game set for its camera when it changes
     */
    void logGameFrustum();

    /**
     * \brief Logs the viewport and sizes of the eye copy, and warns when the
     *    frustum the eye is drawn with is not the one written for it
     */
    void logEyeCapture();

    void captureEye();

    /// 02/12: an eye's interface drawn: the late window of vr_foreign_menu.cpp opens (eyes only, not the scope / healing views)
    void openForeignWindow();

    bool copyRenderTarget(uint32_t eye);

    InterfaceLayer chooseLayer(VrGameStateKind state) const;

    InterfaceLayer eyeLayer() const;

    bool renderLayer(
            void*                 interfaceManager,
            void*                 arg0,
            uint32_t              arg1);

    void renderMenuScenes();

    void makeMenuSceneOpaque(bool depthTested);

    bool createMenuSceneResources();

    void isolateHud();

    bool createInterfaceTextures();

    bool composeHud();

    void submitHud();

    void submitMenu();

    void hideHud();

    void submitHandHud(const VrInputState& input, float dt);

    /**
     * \brief Part of a hand panel's image, cut out of the hand HUD's image
     *
     * Both rectangles are in pixels; the target is in the panel's image.
     */
    struct HandPanelPart {
      RECT source;
      RECT target;
    };

    bool showHandPanel(
            VrPanelId             id,
      const HandPanelPart*        parts,
            size_t                count,
            float                 metresPerPixel,
      const VrPose&               pose,
            Com<IDirect3DTexture9>& texture);

    void hideHandPanel(VrPanelId id, bool& shown);

    void hideHandHud();

    void updatePanel(IDirect3DSwapChain9* swapchain);

    void placePanel(float distance);

    void placeMenuPanel();

    /**
     * \brief Where the menu panel is, \c nullptr while it is hidden
     */
    const VrPanelPlacement* menuPanel();

    /**
     * \brief Piloting in game, the map screen on BT's left console; hidden otherwise
     */
    void updateTitanMap(VrGameStateKind state);

    /**
     * \brief Piloting, the map screen's place in tracking space (facing +Z), the whole of it
     */
    bool titanMapPanel(VrPanelPlacement& panel) const;

    /// A panel given in the game's axes and units, in tracking space
    bool gamePanel(const VrVector3& centre, const VrVector3& normal, const VrVector3& right, float width, float height, VrPanelPlacement& panel) const;

    /// 08/11: the Vertibird's instrument panel: drawn, and its buttons
    void updateCabinPanel(VrGameStateKind state);
    void updateCabinButtons(VrInputState& input, VrGameStateKind state);
    void pressCabinButton(int32_t index);

    /**
     * \brief Piloting, the hands' lasers on the map screen: their triggers open the Pip-Boy there, and are taken
     *    from the game while they do
     */
    void updateTitanMapPointing(VrInputState& input, VrGameStateKind state);

    void hidePanel();

    bool createPanelTextures(const D3DSURFACE_DESC& desc);

    bool copyPanelImage(IDirect3DSurface9* backBuffer);

  };

}
