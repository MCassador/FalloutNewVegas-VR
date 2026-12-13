#include "../d3d9_device.h"
#include "../d3d9_interfaces.h"

#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_time.h"

#include "vr_d3d9_bridge.h"
#include "vr_panel_compose.h"
#include "vr_upscaler_host.h"   // 08/12 (hostasync0812)
#include "vr_yaw_warp.h"   // 10/12 (yawwarp1012)
#include "vr_modwvr_pacing.h"   // 10/12 (mwpace1012)

#include <vector>

namespace dxvk {

  namespace {

    // 27/10: the panels gathered for the frame, with their textures held until they are handed over
    struct GatheredPanel {
      VrPanelId                  id;
      VrPanelSubmission          panel;
      Com<ID3D9VkInteropTexture> texture;
    };

    bool                       g_gathering = false;
    std::vector<GatheredPanel> g_gathered;
    bool                       g_loggedGathered = false;

  }

  bool VrD3D9Bridge::queryGraphicsBinding(
          IDirect3DDevice9*     device,
          VrGraphicsBinding&    binding) {
    Com<ID3D9VkInteropDevice> interop;

    if (FAILED(device->QueryInterface(__uuidof(ID3D9VkInteropDevice),
        reinterpret_cast<void**>(&interop)))) {
      Logger::err("VR: Device does not expose the Vulkan interop interface");
      return false;
    }

    // The device always comes from this DLL. Its loader is the one DXVK picked
    // at startup, which is winevulkan.dll rather than vulkan-1.dll under Wine.
    binding.getInstanceProcAddr = static_cast<D3D9DeviceEx*>(device)
      ->GetDXVKDevice()->vki()->getLoaderProc();

    interop->GetVulkanHandles(&binding.instance, &binding.physicalDevice, &binding.device);
    interop->GetSubmissionQueue(&binding.queue, &binding.queueIndex, &binding.queueFamilyIndex);

    // 01/12 (OpenXR backend X1): the queue's lock for a backend thread that uses it from the first frame (no reference
    // held: the device outlives the session, which ends at detachDevice)
    ID3D9VkInteropDevice* queue = interop.ptr();
    binding.lockQueue   = [queue] { queue->LockSubmissionQueue(); };
    binding.unlockQueue = [queue] { queue->ReleaseSubmissionQueue(); };
    return true;
  }


  void VrD3D9Bridge::beginFrame(
          IDirect3DDevice9*     device,
          IVRBackend&           backend) {
    Com<ID3D9VkInteropDevice> interop;

    if (FAILED(device->QueryInterface(__uuidof(ID3D9VkInteropDevice),
        reinterpret_cast<void**>(&interop))))
      return;

    interop->LockSubmissionQueue();
    backend.beginFrame();
    interop->ReleaseSubmissionQueue();
  }


  void VrD3D9Bridge::submitEmptyFrame(
          IDirect3DDevice9*     device,
          IVRBackend&           backend,
          int64_t               displayTime) {
    Com<ID3D9VkInteropDevice> interop;

    if (FAILED(device->QueryInterface(__uuidof(ID3D9VkInteropDevice),
        reinterpret_cast<void**>(&interop))))
      return;

    interop->LockSubmissionQueue();
    backend.submitEmptyFrame(displayTime);
    interop->ReleaseSubmissionQueue();
    vrModwvrPacingAfterSubmit();   // 10/12 (mwpace1012, d3d9.vrModwvrPacing): the next slot waited for, as MODWVR's game thread
  }


  bool VrD3D9Bridge::submitStereoFrame(
          IDirect3DDevice9*     device,
          IVRBackend&           backend,
          IDirect3DTexture9*    eyes[VrEyeCount],
    const std::array<VrEyeView, VrEyeCount>& views,
          int64_t               displayTime) {
    Com<ID3D9VkInteropDevice> interop;

    if (FAILED(device->QueryInterface(__uuidof(ID3D9VkInteropDevice),
        reinterpret_cast<void**>(&interop))))
      return false;

    // 08/12 (fgpanel0812, d3d9.vrFrameGenPanelsAfter): with the frame gen on, the eyes copied BEFORE our panels (the generator's picture)
    // and the panels drawn into an overlay set too, composed again over each generated frame (the real frame below is unchanged)
    IDirect3DTexture9* world[VrEyeCount] = { };
    int32_t overlaySet = -1;

    // 11/12 (hudquad1012, d3d9.vrModwvrHudQuad): the head-locked HUD left out of the eyes and the frame gen's overlays: the OpenXR backend
    // shows it as a quad layer of its own (MODWVR's); with the key off or the quad refused by the runtime it is composed as before
    const bool hudQuad = backend.composesPanels() && vrHudQuadActive();
    vrComposeSetHudQuad(hudQuad);

    // 10/12 (yawwarp1012, d3d9.vrRepeatYawWarp): the eyes copied as the game drew them, before any of our panels, lasers or tunnels: the
    // backend finds the panels' pixels by comparing (they are never warped with the world)
    if (backend.composesPanels())
      vrYawWarpBeforePanels(device, eyes);

    if (backend.composesPanels() && vrComposeAfterWanted())
      overlaySet = vrComposeDrawAfter(device, eyes, views, world);

    // 28/10: the panels drawn into the eyes, the runtime's overlays unusable
    if (backend.composesPanels())
      vrComposeDraw(device, eyes, views);

    VrFrameSubmission frame;
    frame.views       = views;
    frame.displayTime = displayTime;
    frame.panelMask   = backend.composesPanels() ? vrComposeLastMask() : 0;   // 09/12 (fgmath0912)

    // The textures must outlive the submission, hold references to
    // their interop interfaces until the backend is done.
    Com<ID3D9VkInteropTexture> textures[VrEyeCount];
    Com<ID3D9VkInteropTexture> worldTextures[VrEyeCount];

    for (uint32_t i = 0; i < VrEyeCount; i++) {
      if (!queryImage(eyes[i], textures[i], frame.images[i]))
        return false;
    }

    // 11/12 (hudquad1012): the HUD panel's picture for the backend's quad (copied into its ring with the eyes)
    Com<ID3D9VkInteropTexture> hudTexture;
    IDirect3DTexture9* hudPanel = hudQuad ? vrComposeHudTexture() : nullptr;

    if (hudPanel && queryImage(hudPanel, hudTexture, frame.hud))
      frame.hudShown = true;

    if (overlaySet >= 0 && world[0] && world[1] && queryImage(world[0], worldTextures[0], frame.world[0]) && queryImage(world[1], worldTextures[1], frame.world[1])) {
      frame.hasWorld   = true;
      frame.overlaySet = overlaySet;
    }

    // 08/12 (hostasync0812): the external upscaler's frame these eyes were posted as (async: the eyes are not the picture; the backend shows
    // the host's output with the overlay set over it)
    if (vrUpscalerHostAsyncTake(frame.hostFrame, frame.hostSlot))
      frame.overlaySet = overlaySet;

    // Rendering has to reach the queue before the backend reads the images.
    // Locking the submission queue waits for DXVK's submission thread to
    // drain, so everything issued so far is already queued ahead of us.
    // 27/10: the hand-off may be done later on the backend's own thread, the queue locked there
    Com<ID3D9VkInteropDevice> queue = interop;
    frame.lockQueue   = [queue] { queue->LockSubmissionQueue(); };
    frame.unlockQueue = [queue] { queue->ReleaseSubmissionQueue(); };

    frame.syncMs = flushAndLock(interop.ptr());
    bool result = backend.submitFrame(frame);
    interop->ReleaseSubmissionQueue();
    // 10/12 (mwpace1012, d3d9.vrModwvrPacing): the game thread waits for the next slot (MODWVR's Present: xrEndFrame, then xrWaitFrame
    // blocks it), with the queue let go; its time update then knows the next display time
    vrModwvrPacingAfterSubmit();
    return result;
  }


  bool VrD3D9Bridge::submitPanel(
          IDirect3DDevice9*     device,
          IVRBackend&           backend,
          VrPanelId             id,
          IDirect3DTexture9*    texture,
    const VrPose&               pose,
          float                 width,
          VrPanelAnchor         anchor,
          bool                  premultiplied) {
    Com<ID3D9VkInteropDevice> interop;

    if (FAILED(device->QueryInterface(__uuidof(ID3D9VkInteropDevice),
        reinterpret_cast<void**>(&interop))))
      return false;

    // 28/10: kept to be drawn into the eyes
    if (backend.composesPanels()) {
      vrComposeSetPanel(id, texture, pose, width, anchor, premultiplied);
      return true;
    }

    VrPanelSubmission panel;
    panel.pose   = pose;
    panel.width  = width;
    panel.anchor = anchor;
    panel.premultiplied = premultiplied;

    Com<ID3D9VkInteropTexture> textureInterop;

    if (!queryImage(texture, textureInterop, panel.image))
      return false;

    // 27/10: gathered, handed over by endPanels with the others
    if (g_gathering) {
      g_gathered.push_back({ id, panel, textureInterop });
      return true;
    }

    // See submitStereoFrame
    panel.syncMs = flushAndLock(interop.ptr());
    bool result = backend.submitPanel(id, panel);
    interop->ReleaseSubmissionQueue();
    return result;
  }


  void VrD3D9Bridge::hidePanel(
          IVRBackend&           backend,
          VrPanelId             id) {
    if (backend.composesPanels())
      vrComposeHidePanel(id);
    else
      backend.hidePanel(id);
  }


  void VrD3D9Bridge::beginPanels() {
    g_gathering = true;
    g_gathered.clear();
  }


  void VrD3D9Bridge::endPanels(
          IDirect3DDevice9*     device,
          IVRBackend&           backend) {
    g_gathering = false;

    if (g_gathered.empty())
      return;

    Com<ID3D9VkInteropDevice> interop;

    if (FAILED(device->QueryInterface(__uuidof(ID3D9VkInteropDevice),
        reinterpret_cast<void**>(&interop)))) {
      g_gathered.clear();
      return;
    }

    // Their images were all made before: one flush gets them to the queue
    double syncMs = flushAndLock(interop.ptr());
    uint32_t rejected = 0;

    for (size_t i = 0; i < g_gathered.size(); i++) {
      GatheredPanel& gathered = g_gathered[i];
      gathered.panel.syncMs = i ? 0.0 : syncMs;

      if (!backend.submitPanel(gathered.id, gathered.panel))
        rejected++;
    }

    interop->ReleaseSubmissionQueue();

    if (!g_loggedGathered) {
      g_loggedGathered = true;
      Logger::info(str::format("VR: The frame's panels are handed over together (", g_gathered.size(),
        " in the first frame, one flush, ", rejected, " rejected)"));
    }

    g_gathered.clear();
  }


  bool VrD3D9Bridge::queryImage(
          IDirect3DTexture9*    texture,
          Com<ID3D9VkInteropTexture>& interop,
          VrEyeImage&           image) {
    if (!texture || FAILED(texture->QueryInterface(__uuidof(ID3D9VkInteropTexture),
        reinterpret_cast<void**>(&interop))))
      return false;

    VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };

    if (FAILED(interop->GetVulkanImageInfo(&image.image, &image.layout, &info)))
      return false;

    image.format     = info.format;
    image.extent     = { info.extent.width, info.extent.height };
    image.arrayLayer = 0;
    return true;
  }


  double VrD3D9Bridge::flushAndLock(
          ID3D9VkInteropDevice* interop) {
    auto start = high_resolution_clock::now();

    interop->FlushRenderingCommands();
    interop->LockSubmissionQueue();

    return std::chrono::duration<double, std::milli>(high_resolution_clock::now() - start).count();
  }

}
