#pragma once

// 05/12 (dlss-helper-analise.md): the 64-bit upscaler host (C:\src\fnvvr-upscaler-host, MIT, a separate program) driven from
// the game. The host runs AMD FSR 4 / NVIDIA DLSS outside our 32-bit process; this file is only the client: the shared block,
// the pictures and fences it shares with DXVK's Vulkan device, the watchdog. No NVIDIA or AMD code is loaded here.
//
// d3d9.vrUpscalerHost: 0 off (default, nothing of this runs) / 1 round trip only (stage 0: the eye as FSR 1 finished it goes
// to the host and back; the picture in the headset is NOT changed, only logs) / 2 FSR in the host / 3 DLSS in the host (later).

#include <cstdint>
#include <string>

#include "../d3d9_include.h"
#include "../d3d9_interfaces.h"   // (Vulkan types for the stage-1 calls)

namespace dxvk {

  void vrUpscalerHostConfigure(uint32_t mode, float ratio);

  uint32_t vrUpscalerHostMode();

  // Stage 0: called after the eye was finished by the normal path (FSR 1), for eyes 0 and 1 of a frame in that order.
  // Never waits on the host; any failure turns the host off for the session (FSR 1 stays as it was).
  void vrUpscalerHostEye(IDirect3DDevice9* device, uint32_t eye, IDirect3DSurface9* finished);

  // ---- 05/12 stage 1: the temporal upscaler in the host (FSR 4 / FSR 3.1.x through AMD's FidelityFX API, or DLSS), driven by vr_fsr2's
  // inputs (crop colour, clean depth, motion, reactive). kind: 0 off, 1 FSR (AMD), 2 DLSS (NVIDIA). quality 0 Quality / 1 Balanced / 2 Performance.
  void vrUpscalerHostSetTemporal(uint32_t kind, uint32_t quality);

  // 05/12 quality round: the host's FSR on an async compute queue (before the host starts)
  void vrUpscalerHostSetComputeQueue(bool on);

  // 08/12 (fgfix0812): GPU timestamps around each eye's round trip ('VR: Stats hostgpu'; d3d9.vrUpscalerHostGpuTimes)
  void vrUpscalerHostSetGpuTimes(bool on);

  // 05/12 round 4: true while the external upscaler draws the eyes
  bool vrUpscalerHostTemporalActive();

  uint32_t vrUpscalerHostTemporalKind();   // 0 = not configured or turned off for the session

  // 05/12 stage 1b: the upscaler draws its own debug view instead of the picture (d3d9.vrUpscalerHostDebugView; for a screenshot)
  void vrUpscalerHostSetDebugView(bool on);

  // Starts the host (first call) and polls it; true once it runs with pictures of these sizes. False while it starts (FSR 1 draws
  // meanwhile) and after a failure (then vrUpscalerHostTemporalKind() is 0 and why says it once).
  bool vrUpscalerHostTemporalReady(IDirect3DDevice9* device, uint32_t rw, uint32_t rh, uint32_t ow, uint32_t oh, std::string& why);

  struct VrHostEyeInputs {
    VkImage colour = VK_NULL_HANDLE, depth = VK_NULL_HANDLE, motion = VK_NULL_HANDLE, reactive = VK_NULL_HANDLE;
    VkImageLayout colourLayout = VK_IMAGE_LAYOUT_UNDEFINED, depthLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                  motionLayout = VK_IMAGE_LAYOUT_UNDEFINED, reactiveLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage output = VK_NULL_HANDLE;   // where the host's result goes (TRANSFER_DST usage), left in GENERAL
    VkImageLayout outputLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    uint32_t rw = 0, rh = 0, ow = 0, oh = 0;
    float jitterX = 0, jitterY = 0, mvScaleX = 1, mvScaleY = 1, nearZ = 8, farZ = 350000, fovY = 1.6f, frameMs = 13.9f, sharpness = 0;
    bool reset = false;
    // 08/12 (fsr4-0812, "Imagem: como o MODWVR (FSR 4)"): the upscaled window in render pixels (winW 0 = the whole eye); the host draws
    // the rest of the output with its own cheap edge pass (MODWVR's Fov Render through the external upscaler)
    uint32_t winX = 0, winY = 0, winW = 0, winH = 0;
    // 08/12 (edges0812): the camera this eye's scene was drawn with (the motion pass's 'drawn'): axes and place in the game's world, the
    // drawn columns' lens (tangents, unjittered), the depth's planes - the host steadies the edges by depth + camera (MODWVR's psPeriA)
    bool  camOn = false;
    float camForward[3] = { }, camRight[3] = { }, camUp[3] = { }, camPos[3] = { }, camLens[4] = { }, camNear = 0, camFar = 0;
  };

  // 08/12 (fsr4-0812): the edge pass's sharpening (0..1) for the windowed mode; set before the host starts
  void vrUpscalerHostSetEdges(bool on, float sharpen);

  // 08/12 (edges0812, d3d9.vrUpscalerHostEdgesDepth): the edges' steady pass by DEPTH + the camera (MODWVR's psPeriA; each eye's camera sent
  // after the block) - True, the default; False = by the motion vectors (the old way). Set before the host starts
  void vrUpscalerHostSetEdgesDepth(bool on);
  // 08/12 (hostslow0812, d3d9.vrUpscalerHostQueuePriority, a test): the host's D3D12 queue priority: -1 the host's own (NORMAL with the async
  // way, HIGH the old way; as before), 0 NORMAL, 1 (or 100) HIGH. Read when the host starts
  void vrUpscalerHostSetQueuePriority(int32_t prio);

  // One eye: copies the inputs into the host's slot at the end of `cmd` (the caller's recording), ends and submits it on DXVK's queue
  // (signals IN), posts the eye to the host, and returns a NEW command buffer (index `slot` of the caller's ring, already begun) in which
  // the host's result has been copied into in.output. The caller records the rest and submits it with vrUpscalerHostTemporalSubmit.
  // VK_NULL_HANDLE = failed (the host is off for the session; `cmd` is ended and not submitted).
  VkCommandBuffer vrUpscalerHostTemporalEye(IDirect3DDevice9* device, uint32_t eye, uint32_t slot, VkCommandBuffer cmd, const VrHostEyeInputs& in);

  // The caller's final submission of that eye: waits on the GPU for the host's OUT and signals CONSUMED (both added to `submit`)
  void vrUpscalerHostTemporalSubmit(uint32_t eye, VkSubmitInfo& submit);

  // ---- 08/12 (hostasync0812, d3d9.vrUpscalerHostAsync): MODWVR's async way. The game never waits for the host in the same frame: one post
  // a frame with both eyes; the OpenXR fill thread shows the host's output once it sees it done (vr_openxr_backend + vr_host_present).
  void vrUpscalerHostSetAsync(bool on);                 // the key, before the host starts
  void vrUpscalerHostAsyncSetPresenter(bool ready);     // the OpenXR backend: its own queue and compose pass ready (before the host starts)
  bool vrUpscalerHostAsyncWanted();
  bool vrUpscalerHostAsyncOn();                         // engaged for the session (then the same-frame calls above are never used)
  // eye 0: the frame's slot checked (MODWVR 0x105f77c0, up to 12 ms); false = this frame by FSR 1 (both eyes). `eligible` false (a colour
  // pass, an eye of another size, a post effect drawn into the eye) = FSR 1 too, `why` noted for the line
  bool vrUpscalerHostAsyncBegin(bool eligible, const char* why);
  bool vrUpscalerHostAsyncFrameOn();
  // one eye's inputs copied into the slot at the end of `cmd` (recorded only; the caller submits it, nothing comes back into its eye)
  bool vrUpscalerHostAsyncEye(uint32_t eye, VkCommandBuffer cmd, const VrHostEyeInputs& in);
  // eye 1's submit signals IN = the frame (added to `submit`); after the submit, eye 1 posts the frame (both eyes, one record)
  void vrUpscalerHostAsyncSubmit(uint32_t eye, VkSubmitInfo& submit);
  void vrUpscalerHostAsyncPosted(uint32_t eye, bool submitted);
  // the bridge: the frame posted since the last call (0: this frame was not drawn by the host)
  bool vrUpscalerHostAsyncTake(uint64_t& frame, uint32_t& slot);
  // the presenter (the OpenXR fill thread): the host's OUT seen done and the slot still holding the frame; the read begun (the outputs of
  // both eyes, in GENERAL, owned by VK_QUEUE_FAMILY_EXTERNAL) and ended (the presenter's queue semaphore and value after the read;
  // how: 0 failed, 1 copied, 2 composed with overlays)
  VkSemaphore vrUpscalerHostAsyncOutSemaphore();
  bool vrUpscalerHostAsyncOutDone(uint64_t frame, uint32_t slot);
  bool vrUpscalerHostAsyncGone(uint64_t frame, uint32_t slot);      // its slot claimed by a newer frame (never shown: dropped)
  bool vrUpscalerHostAsyncBeginRead(uint64_t frame, uint32_t slot, VkImage outputs[2]);
  // 08/12 (asyncfix0812, d3d9.vrUpscalerHostAsyncColour): the VR menu's colour pass done by the fill thread's compose (the game's thread
  // tells it each frame before vrUpscalerHostAsyncBegin; the slot keeps the frame's); its key, and the colour of a frame being read
  void vrUpscalerHostAsyncSetColourWanted(bool on);
  bool vrUpscalerHostAsyncColourWanted();
  void vrUpscalerHostAsyncSetColour(bool on, float cool, float saturation);
  bool vrUpscalerHostAsyncColourOf(uint32_t slot, float colour[2]);
  void vrUpscalerHostAsyncEndRead(uint32_t slot, VkSemaphore sem, uint64_t value, uint32_t how);
  // 0: a wait for OUT (ms) by the presenter's done thread, 1: a frame done on the game's queue but not by the host yet, 2: the frame gen's picture from the host
  void vrUpscalerHostAsyncNote(uint32_t what, double ms);
  uint32_t vrUpscalerHostAsyncFamily();

  // ---- 09/12 (hostgpuwait0912, d3d9.vrUpscalerHostAsyncGpuWait / d3d9.vrUpscalerHostAsyncGpuWaitDepth): the async way with the game's
  // queue waiting ON THE GPU for the host's OUT of the frame `depth` posts back, right after it posts a frame's inputs (a wait-only batch
  // after eye 1's submit: the game's next work cannot run ahead of the host whatever window is in front). The keys, before the host starts
  void vrUpscalerHostSetAsyncGpuWait(bool on, int32_t depth);
  // eye 1, right after its submit succeeded (DXVK's submission queue still locked by the caller): the wait-only batch on `queue`
  void vrUpscalerHostAsyncGpuWait(VkQueue queue);
  // the fill thread, once per pick: the host's frames it has had one chance to show (OUT read now; `notReady` = the oldest host frame in
  // its ring not shown yet whose game part is not done, 0 none) - the game's ring does not reclaim a done frame before that
  void vrUpscalerHostAsyncFillPass(uint64_t notReady);

  // ---- 10/12 (hostasync1012): the async way WITHOUT the Frame Gen / the GPU wait. The keys, before the host starts:
  // d3d9.vrUpscalerHostAsyncKeep (True): the ring never takes back the newest done host frame before the fill thread's one look at it (a newer
  // done frame or 25 ms frees it); d3d9.vrUpscalerHostAsyncDepth (3 = as before; 1..3): the game posts at most this many frames ahead of the
  // host's OUT (checked on the CPU at eye 0, never a GPU wait); d3d9.vrUpscalerHostAsyncSlotWaitMs (12): then FSR 1 for that frame
  void vrUpscalerHostSetAsyncKeep(bool keep, int32_t depth, float slotWaitMs);
  // the fill thread, once per headset slot while the async way is on: 0 the last picture again, 1 a new host frame, 2 a new frame not from
  // the host (FSR 1 fallback), 3 a host frame dropped unseen (its slot taken back before it was ever shown)
  void vrUpscalerHostAsyncNoteSlot(uint32_t kind);
  // a read-only view of the async way for other systems (e.g. the frame pacing); false (and zeros) = not running
  struct VrHostAsyncState {
    bool     on = false;
    uint64_t posted = 0;          // the last frame posted to the host
    uint64_t out = 0;             // the host's OUT (the last frame it finished)
    uint32_t inFlight = 0;        // posted - out
    uint32_t depthCap = 0;        // d3d9.vrUpscalerHostAsyncDepth
    double   lastPostShowMs = 0;  // post -> read by the fill thread, the last host frame shown
    double   hostGpuMs = 0;       // the host's own GPU ms (its 5-s average)
  };
  bool vrUpscalerHostAsyncState(VrHostAsyncState& state);

}
