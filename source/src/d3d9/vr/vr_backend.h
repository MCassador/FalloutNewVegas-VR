#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <vulkan/vulkan_core.h>

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief Vulkan objects a backend needs to submit frames
   */
  struct VrGraphicsBinding {
    /// Entry point of the Vulkan loader DXVK uses (winevulkan.dll under Wine)
    PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
    VkInstance       instance         = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice   = VK_NULL_HANDLE;
    VkDevice         device           = VK_NULL_HANDLE;
    VkQueue          queue            = VK_NULL_HANDLE;
    uint32_t         queueFamilyIndex = 0;
    uint32_t         queueIndex       = 0;
    /// 01/12 (OpenXR backend X1): locks / unlocks DXVK's submission queue, for a backend thread that uses the queue
    /// from the first frame (the OpenVR backend does not use them)
    std::function<void()> lockQueue;
    std::function<void()> unlockQueue;
  };

  /**
   * \brief Vulkan instance extensions a backend requires
   *
   * Must be queried before the Vulkan instance is created so that they can
   * be enabled alongside DXVK's own extensions. Device extensions depend on
   * the physical device, see IVRBackend::queryDeviceExtensions.
   */
  struct VrVulkanRequirements {
    std::vector<std::string> instanceExtensions;
  };

  /**
   * \brief Game-rendered image for one eye
   *
   * The image is owned by the renderer. The backend only reads it during
   * IVRBackend::submitFrame and must not keep references to it afterwards.
   * It is in \c layout when submitFrame is called, and the backend has to
   * leave it in that layout. The Vulkan queue is locked for the duration of
   * the call, so the backend may submit work on it.
   */
  struct VrEyeImage {
    VkImage       image     = VK_NULL_HANDLE;
    VkFormat      format    = VK_FORMAT_UNDEFINED;
    VkImageLayout layout    = VK_IMAGE_LAYOUT_UNDEFINED;
    VrExtent      extent;
    uint32_t      arrayLayer = 0;
  };

  /**
   * \brief Frame handed to the backend for display
   */
  struct VrFrameSubmission {
    std::array<VrEyeImage, VrEyeCount>    images;
    std::array<VrEyeView, VrEyeCount>     views;
    int64_t                               displayTime = 0;
    /// Milliseconds the caller spent getting the rendering to the queue
    /// just before the call, for the backend's frame statistics
    double                                syncMs      = 0.0;
    /// 27/10: locks and unlocks DXVK's submission queue, for a hand-off
    /// done later on the backend's own thread (empty: done in the call)
    std::function<void()>                 lockQueue;
    std::function<void()>                 unlockQueue;
    /// 08/12 (fgpanel0812, d3d9.vrFrameGenPanelsAfter): the eyes as the game drew them, before our panels and lasers (a copy): the frame
    /// gen's picture is taken from these, and the panels are composed again over each generated frame (vr_panel_compose's overlay set)
    std::array<VrEyeImage, VrEyeCount>    world = { };
    bool                                  hasWorld   = false;
    int32_t                               overlaySet = -1;
    /// 08/12 (hostasync0812, d3d9.vrUpscalerHostAsync): the external upscaler's frame these eyes are (0: none, the eyes hold the picture).
    /// With one, the eyes are NOT the picture: the backend shows the host's output of that frame (its slot) with the overlay set over it
    uint64_t                              hostFrame  = 0;
    uint32_t                              hostSlot   = 0;
    /// 09/12 (fgmath0912, d3d9.vrFrameGenBakedPanelRefuse): the panels vr_panel_compose drew INTO the eyes this frame (vrComposeLastMask)
    uint64_t                              panelMask  = 0;
    /// 11/12 (hudquad1012, d3d9.vrModwvrHudQuad): the head-locked HUD's picture (VrPanelId::HudHead), NOT drawn into the eyes: the OpenXR
    /// backend shows it as a quad layer of its own in VIEW space (MODWVR's 'hud' / 'hud-upper'). hudShown false: no HUD this frame
    VrEyeImage                            hud = { };
    bool                                  hudShown   = false;
  };

  /**
   * \brief Flat panels a backend can show at the same time
   */
  enum class VrPanelId : uint32_t {
    /// Screens without a 3D scene, such as the main menu
    Menu,
    /// HUD messages, objectives and subtitles, in front of the head
    HudHead,
    /// Health bar and compass, on the back of the right hand
    HudWrist,
    /// Interaction prompt, at the fingertip nearest the target
    HudPrompt,
    /// Charge of a power attack, beside the right hand
    HudCharge,
    /// Ammunition held by the left hand while it reloads, above it
    HudAmmo,
    /// The quick wheel of hotkeys, in front of the right hand
    QuickWheel,
    /// The console's terminal and keyboard, in front of the player
    Terminal,
    /// Piloting, the map screen on BT's left console
    TitanMap,
    /// Flying an aircraft, the gunsight where its guns converge
    Gunsight,
    /// 28/10: a message in front of the head (the calibration's steps, skipping the intro)
    Notice,
    /// 29/10: the Pip-Boy's screen in front of the player instead of on the wrist
    PipBoyFront,
    /// 02/11: the bullet time's limb aimed at, its name and hit chance (as V.A.T.S.'s)
    VatsLabel,
    /// 02/11: the VR menu in tabs (Y+B)
    QuickMenu,
    /// 07/11: the loot of a container or a body, at it (as MODWVR's)
    LootPanel,
    /// 09/11: what a thing in the Vertibird's cabin is and what A does, at the fingertip as the game's prompt
    CabinPrompt,
    /// 11/11: the co-op rooms' screen (a RobCo terminal), in front of the head
    LobbyScreen,
    /// 12/11: the other co-op players' name tags over their heads (down: its countdown and our revive's bar), one each
    NetTag1,
    NetTag2,
    NetTag3,
    /// 12/11: we are down (co-op): our bleed-out countdown and the friend's revive, in front of the head
    NetDown,
    /// 12/11: the co-op's text chat screen (quick phrases, the keyboard), in front of the head
    NetChat,
    /// 12/11: the co-op's chat lines heard, a few seconds in front of the view, low
    NetChatFeed,
    /// 12/11: the Pip-Boys carried, to switch to ("[ Trocar Pip-Boy ]" equipped from Apparel), in front of the head
    PipBoySelect,
    /// 12/11: the co-op session's host panel (players, ping, go to, kick, mic, end the room), in front of the head
    HostPanel,
    /// 14/11: the numbers at MODWVR 1.1.5's eight numbered holsters (vr_holsters8.cpp), one small panel each
    HolsterNum1, HolsterNum2, HolsterNum3, HolsterNum4, HolsterNum5, HolsterNum6, HolsterNum7, HolsterNum8,
    /// 15/11 (PvP stage 1): the PvP screen (browser, create, lobby), in front of the head
    PvpScreen,
    /// 15/11: the match's scoreboard, shown while the Wait button is used for it in a match
    PvpScoreboard,
    /// 16/11: the match's small HUD (clock, score, streak, kill feed), above the view
    PvpHud,
    /// 16/11 (vr_pvp_feedback): the hit / kill marker where our shot hit; the death card; the plate over our killer
    PvpMarker,
    PvpDeathCard,
    PvpKillerTag,
    /// 16/11 King of the Hill: the zone's ring on the ground and its label over it
    PvpZone,
    PvpZoneLabel,
    /// 17/11 Capture the Flag: each team's flag (upright) and base (a ring on the ground)
    PvpFlagNcr,
    PvpFlagLegion,
    PvpBaseNcr,
    PvpBaseLegion,
    /// 17/11: a soft glow round a protected teammate (his spawn protection), one each for up to three
    PvpGlow1, PvpGlow2, PvpGlow3,
    /// 17/11: the big banner in front (the start / round countdown, who won the round)
    PvpBanner,
    /// 20/11: the aircraft's instruments (the P-51 mod's HUD data) on its dashboard
    PlaneHud,
    /// 30/11: the vehicle menu (vr_vehicle_menu.cpp): its list (category buttons + vehicles) and the chosen one's card
    VehicleMenu,
    VehicleCard,
    /// 02/12: another module's late menu (New Vegas Drivables' F10, vr_foreign_menu.cpp), in front of the player
    ForeignMenu,
    /// 06/12: the power armour's dashboard (vr_power_armor.cpp), low in front of the drawn chest
    PowerArmorDash,
  };

  constexpr uint32_t VrPanelCount = 54;

  /**
   * \brief What a panel's pose is relative to
   */
  enum class VrPanelAnchor : uint32_t {
    /// Tracking space: the panel stays fixed in the room
    Room,
    /// The head: the panel moves with it, without latency
    Head,
  };

  /**
   * \brief Flat image shown in front of the user
   *
   * The panel is a rectangle centred on \c pose and facing along its +Z
   * axis. The pose is in tracking space or relative to the head, see
   * \c anchor. The panel is \c width metres wide, and its height follows the
   * aspect ratio of the image. The image follows the rules of VrEyeImage,
   * and its alpha channel is used for blending, its colours premultiplied
   * by it or not.
   */
  struct VrPanelSubmission {
    VrEyeImage    image;
    VrPose        pose;
    float         width  = 0.0f;
    VrPanelAnchor anchor = VrPanelAnchor::Room;
    /// The image's colours are premultiplied by its alpha
    bool          premultiplied = false;
    /// See VrFrameSubmission::syncMs
    double        syncMs = 0.0;
  };

  /**
   * \brief Laser drawn from a controller
   *
   * The laser starts at \c origin and goes along its -Z axis for \c length
   * metres. Both are in tracking space. An active laser is drawn brighter.
   */
  struct VrPointerSubmission {
    VrPose origin;
    float  length = 0.0f;
    bool   active = false;
  };

  /**
   * \brief Abstract VR runtime
   *
   * All game-facing VR code talks to this interface. The implementation is
   * selected once at startup, see vr_backend_factory.h.
   *
   * Expected call order:
   *  1. queryVulkanRequirements, before creating the Vulkan instance
   *  2. queryDeviceExtensions for each adapter, and selectPhysicalDevice
   *  3. beginSession, once the device exists
   *  4. per frame: waitFrame, beginFrame, pollInput, locateViews, then
   *     submitFrame or submitEmptyFrame
   *  5. endSession
   *
   * submitPanel and hidePanel may be called at any time during the session.
   * beginFrame, submitFrame, submitEmptyFrame and submitPanel are called with
   * the device queue locked, so they may use it.
   *
   * Methods are called from the render/game thread only.
   */
  class IVRBackend {

  public:

    virtual ~IVRBackend() { }

    /**
     * \brief Short backend name used in logs, e.g. "OpenVR"
     */
    virtual const char* name() const = 0;

    virtual VrVulkanRequirements queryVulkanRequirements() = 0;

    /**
     * \brief Vulkan device extensions the runtime needs on a GPU
     *
     * \param [in] physicalDevice Physical device of the instance created
     *    with the extensions from queryVulkanRequirements
     */
    virtual std::vector<std::string> queryDeviceExtensions(VkPhysicalDevice physicalDevice) = 0;

    /**
     * \brief Selects the GPU the runtime wants to use
     *
     * \param [in] instance Vulkan instance created with the extensions
     *    returned by queryVulkanRequirements
     * \returns The physical device, or VK_NULL_HANDLE if the runtime has
     *    no preference or the query failed
     */
    virtual VkPhysicalDevice selectPhysicalDevice(VkInstance instance) = 0;

    /**
     * \brief Creates the session on the given Vulkan device
     * \returns \c true on success
     */
    virtual bool beginSession(const VrGraphicsBinding& binding) = 0;

    virtual void endSession() = 0;

    /**
     * \brief 12/11 (user: closing the game with the window's X, the headset stayed frozen on its last frame): the VR session
     *        ended at once for a game that is quitting, from a thread that is not under the loader's lock; no more frames after
     *
     * Once called the backend answers every later call as a session that is not running. Calling it again does nothing.
     */
    virtual void endForExit() { endSession(); }

    virtual VrSessionState sessionState() const = 0;

    /**
     * \brief Size of the render target for each eye, in pixels
     *
     * Valid once the session has begun.
     */
    virtual VrExtent recommendedEyeExtent() const = 0;

    /**
     * \brief Blocks until the next frame should start
     *
     * Paces the game loop to the headset's refresh rate.
     */
    virtual VrFrameTiming waitFrame() = 0;

    /**
     * \brief Marks the start of the frame's GPU work
     *
     * Called once after each waitFrame, before any rendering of the frame
     * reaches the queue.
     */
    virtual void beginFrame() = 0;

    /**
     * \brief Samples head and controller state for a display time
     *
     * \param [in] displayTime Predicted display time from waitFrame
     */
    virtual VrInputState pollInput(int64_t displayTime) = 0;

    /**
     * \brief Chooses which actions the next pollInput reports
     *
     * Stays in effect until it is called again. The initial context is Game.
     */
    virtual void setInputContext(VrInputContext context) = 0;

    /**
     * \brief Computes the per-eye pose and field of view
     *
     * \param [in] displayTime Predicted display time from waitFrame
     * \returns Views for the left and right eye, in tracking space
     */
    virtual std::array<VrEyeView, VrEyeCount> locateViews(int64_t displayTime) = 0;

    /**
     * \brief Presents a rendered stereo frame
     *
     * Only valid for frames where waitFrame returned shouldRender.
     * Frames that are not rendered must still be closed with
     * submitEmptyFrame so the runtime can keep its frame loop in sync.
     * Either call tells the runtime that the frame's rendering is done.
     */
    virtual bool submitFrame(const VrFrameSubmission& frame) = 0;

    virtual void submitEmptyFrame(int64_t displayTime) = 0;

    /**
     * \brief Shows a flat panel, or updates it if it is shown
     *
     * The panel is drawn over the stereo frames and stays visible with its
     * last image until hidePanel is called for it. It does not depend on the
     * frame loop: it may be submitted while no stereo frames are rendered,
     * for example while the game loads. Panels are independent of each other.
     * HudHead is drawn over Menu, and the hand panels over HudHead.
     */
    virtual bool submitPanel(VrPanelId id, const VrPanelSubmission& panel) = 0;

    virtual void hidePanel(VrPanelId id) = 0;

    /**
     * \brief Shows the laser of a hand, or moves it if it is shown
     *
     * Like panels, the laser is drawn over the stereo frames until
     * hidePointer is called for the hand.
     */
    virtual void showPointer(VrHand hand, const VrPointerSubmission& pointer) = 0;

    virtual void hidePointer(VrHand hand) = 0;

    /**
     * \brief 28/10: whether the panels are to be drawn into the eye images (the runtime's overlays unusable, as
     *    OpenComposite's), see vr_panel_compose.h
     */
    virtual bool composesPanels() const { return false; }

    /**
     * \brief Triggers controller vibration
     *
     * \param [in] amplitude Strength in [0, 1]
     * \param [in] durationNs Duration in nanoseconds
     */
    virtual void applyHaptic(VrHand hand, float amplitude, int64_t durationNs) = 0;

    /**
     * \brief 27/10: the part of an eye's image the lens never shows, as triangles (three points each, the image's
     *    0..1 coordinates, the top left at 0, 0); none by default
     */
    virtual std::vector<VrVector2> hiddenArea(VrEye eye) const {
      return { };
    }

  };

}
