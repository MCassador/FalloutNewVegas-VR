#pragma once

#include <memory>

#include "vr_backend.h"

namespace dxvk {

  // 05/12 round 6b: Virtual Desktop SSW compatible, live (the VR menu row)
  void vrOpenXrSetSswCompatible(bool on);

  /**
   * \brief 01/12 (stage X1, d3d9.vrBackend = openxr): VR backend talking to the OpenXR runtime directly (Virtual Desktop's
   *    VDXR, its 32-bit runtime), with no OpenComposite in between
   *
   * The runtime's DLL is loaded and negotiated with by hand (no loader, so no API layers either), on DXVK's own Vulkan
   * instance and device (XR_KHR_vulkan_enable). A fill thread of ours owns the frame loop from the first frame: it is the
   * only caller of xrWaitFrame / xrBeginFrame / xrEndFrame and of the swapchains (VDXR needs the swapchains used in step
   * with its frame loop). The game's waitFrame takes the fill thread's latest slot; its submitFrame copies the eyes into
   * a ring of our own images, and the fill thread copies the newest into the swapchains and ends the slot with the poses
   * the game rendered with (no new frame: the last one again). Panels and lasers are drawn into the eyes
   * (composesPanels), as under OpenComposite. Controllers are read through OpenXR actions bound to the Touch
   * controllers as fnvvr's SteamVR bindings bind them, with OpenComposite's own conversion of the grip pose into the
   * SteamVR controller pose (and its pose/tip and finger curls), so the hands sit where they sit today.
   *
   * Everything here needs the headset to be verified. OpenVR stays the default (d3d9.vrBackend = openvr).
   */
  /// 01/12 (X2, d3d9.vrOpenXrFrameGen, code default False): MODWVR 1.2's frame gen (half mode, vr_framegen.cpp) fills the fill thread's slots
  /// that get no new game frame, in gameplay only; the eyes are captured for it while it is on
  void vrSetOpenXrFrameGen(bool on, const char* by);
  bool vrOpenXrFrameGen();

  /// 07/12 (fgmenu0712; "the frame gen flickers after one of our menus closes"): one of our menus / panels with pointers open, set by the
  /// renderer each frame; the fill thread writes 'VR: FG menu watch' lines (the 3 s before an opening, each of the 10 s after a closing)
  /// and 'VR: Stats fg' counts our_menu_slots and depth_switches. Measurement only: nothing of the frame gen changes
  void vrFrameGenNoteOurMenu(bool open);
  bool vrFrameGenOurMenuOpen();

  class VrOpenXrBackend : public IVRBackend {

  public:

    VrOpenXrBackend();
    ~VrOpenXrBackend();

    const char* name() const override;

    VrVulkanRequirements queryVulkanRequirements() override;

    std::vector<std::string> queryDeviceExtensions(VkPhysicalDevice physicalDevice) override;

    VkPhysicalDevice selectPhysicalDevice(VkInstance instance) override;

    bool beginSession(const VrGraphicsBinding& binding) override;

    void endSession() override;
    void endForExit() override;

    VrSessionState sessionState() const override;

    VrExtent recommendedEyeExtent() const override;

    VrFrameTiming waitFrame() override;

    void beginFrame() override;

    VrInputState pollInput(int64_t displayTime) override;

    void setInputContext(VrInputContext context) override;

    std::array<VrEyeView, VrEyeCount> locateViews(int64_t displayTime) override;

    bool submitFrame(const VrFrameSubmission& frame) override;

    void submitEmptyFrame(int64_t displayTime) override;

    bool submitPanel(VrPanelId id, const VrPanelSubmission& panel) override;

    void hidePanel(VrPanelId id) override;

    void showPointer(VrHand hand, const VrPointerSubmission& pointer) override;

    void hidePointer(VrHand hand) override;

    bool composesPanels() const override { return true; }

    void applyHaptic(VrHand hand, float amplitude, int64_t durationNs) override;

    std::vector<VrVector2> hiddenArea(VrEye eye) const override;

  private:

    struct Impl;
    std::unique_ptr<Impl> m;

  };

}
