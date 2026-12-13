#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

#include "../../util/log/log.h"
#include "../../util/util_string.h"
#include "../../util/com/com_pointer.h"
#include "../d3d9_interfaces.h"
#include "../d3d9_device.h"

#include "vr_framegen.h"
#include "vr_panel_compose.h"   // 08/12 (fgpanel0812)
#include "vr_frame_diag.h"   // 08/12 (framediag0812)
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_actor_mask.h"   // 08/12 (fgmarks0812)

#include "framegen/fg_cskey.h"
#include "framegen/fg_csdisp.h"
#include "framegen/fg_csgen.h"
#include "framegen/fg_csblit.h"
#include "framegen/fg_csdepth.h"
#include "framegen/fg_csdepthms.h"
#include "framegen/fg_csdepthhalf.h"
#include "framegen/fg_csdepthhalfms.h"
#include "framegen/fg_csvel.h"   // 08/12 (fgmarks0812)
#include "framegen/fg_csvelfull.h"   // 08/12 (fullgrid0812)
#include "framegen/fg_csvelms.h"       // 10/12 (npcfg1012): the same with the game's MSAA depth
#include "framegen/fg_csvelfullms.h"   // 10/12 (npcfg1012)
#include "../../util/config/config.h"   // 08/12 (fullgrid0812: d3d9.vrFrameGenFullGrid read at the generator's start)

namespace dxvk {

  namespace {

    constexpr float UnitsPerMetre = 69.99125f;

    // Bindings as framegen/build_shaders.sh shifts them: b0 -> 0, t0..t3 -> 10..13, u0 -> 20, s0 -> 30
    constexpr uint32_t BindUbo = 0, BindTex0 = 10, BindUav = 20, BindSampler = 30;

    struct Vk {
      PFN_vkGetDeviceProcAddr getDeviceProcAddr = nullptr;
      PFN_vkGetPhysicalDeviceMemoryProperties memoryProperties = nullptr;
      PFN_vkGetPhysicalDeviceProperties deviceProperties = nullptr;
#define FG_FN(name) PFN_vk##name name = nullptr;
      FG_FN(CreateImage) FG_FN(DestroyImage) FG_FN(GetImageMemoryRequirements) FG_FN(AllocateMemory) FG_FN(FreeMemory) FG_FN(BindImageMemory)
      FG_FN(CreateBuffer) FG_FN(DestroyBuffer) FG_FN(GetBufferMemoryRequirements) FG_FN(BindBufferMemory) FG_FN(MapMemory)
      FG_FN(CreateImageView) FG_FN(DestroyImageView) FG_FN(CreateSampler) FG_FN(CreateShaderModule) FG_FN(DestroyShaderModule)
      FG_FN(CreateDescriptorSetLayout) FG_FN(CreatePipelineLayout) FG_FN(CreateComputePipelines) FG_FN(CreateDescriptorPool)
      FG_FN(AllocateDescriptorSets) FG_FN(UpdateDescriptorSets) FG_FN(CreateCommandPool) FG_FN(AllocateCommandBuffers)
      FG_FN(BeginCommandBuffer) FG_FN(EndCommandBuffer) FG_FN(ResetCommandBuffer) FG_FN(QueueSubmit) FG_FN(CreateFence)
      FG_FN(WaitForFences) FG_FN(ResetFences) FG_FN(CmdPipelineBarrier) FG_FN(CmdCopyImage) FG_FN(CmdClearColorImage)
      FG_FN(CmdBindPipeline) FG_FN(CmdBindDescriptorSets) FG_FN(CmdDispatch) FG_FN(CreateQueryPool) FG_FN(CmdResetQueryPool)
      FG_FN(CmdWriteTimestamp) FG_FN(GetQueryPoolResults) FG_FN(GetFenceStatus)
#undef FG_FN
    } fgvk;

    struct Image {
      VkImage        image  = VK_NULL_HANDLE;
      VkDeviceMemory memory = VK_NULL_HANDLE;
      VkImageView    view   = VK_NULL_HANDLE;
      VkFormat       format = VK_FORMAT_UNDEFINED;
      uint32_t       width = 0, height = 0;
      VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    };

    struct Ubo {
      VkBuffer       buffer = VK_NULL_HANDLE;
      VkDeviceMemory memory = VK_NULL_HANDLE;
      void*          mapped = nullptr;
    };

    // MODWVR's cbuffer G (csKey's, psGen's: 31 float4 in his order)
    struct GBlock {
      float fr[4], pfr[4], gfr[4], jnf[4], slice[4];
      float g0[4], g1[4], g2[4], r0[4], r1[4], r2[4];
      float h0[3][4], h1[3][4], bm[3][4];
      float capA0[4], capB0[4], capA1[4], capB1[4];
      float bodyC[4], bodyU[4];
      float size[4], crop[4], ocrop[4], misc[4];
      float gcrop[4];
    };
    static_assert(sizeof(GBlock) == 31 * 16, "MODWVR's cbuffer G");

    // His genblit's cbuffer B (+ ours: sz.zw the output size, ord)
    struct BBlock {
      float oc[4], cr[4], sz[4], ord[4];
      // 08/12 (fgpanel0812): the overlay's views' tangents (left right up down), the generated view's, the turn from the generated view to the
      // overlay's (rows), flags (x: the head's overlay, y: the others')
      float ofov[4], nfov[4], m0[4], m1[4], m2[4], ovf[4];
    };

    struct Eye {
      Image depthCopy;      // the game's depth, copied as it is (its format and samples)
      Image depthRaw;       // R32_UINT, the raw depth his csKey reads
      Image key, disp;      // R32_UINT
      Image gen;            // R32G32_SFLOAT (his R16G16_FLOAT: glslang declares rg32f)
      Image colour;         // the finished eye, copied
      Image out;            // R32_UINT: 8-bit colour packed, copied into the swapchain
      VkImageView depthView = VK_NULL_HANDLE;   // depthCopy's depth aspect
      Ubo   g, b;
      VkDescriptorSet setDepth = VK_NULL_HANDLE, setKey = VK_NULL_HANDLE, setDisp = VK_NULL_HANDLE, setGen = VK_NULL_HANDLE, setBlit = VK_NULL_HANDLE;
      VkCommandBuffer captureCmd = VK_NULL_HANDLE;
      VkFence         captureFence = VK_NULL_HANDLE;
      VrFgEyeCapture  info;
      uint64_t        frame = 0;
      LARGE_INTEGER   when = { };
      bool            valid = false;
      bool            setsWritten = false;
      // 02/12: the colour replaced by the eye as submitted (with our panels, HUD and lasers drawn into it), so a generated frame shows what
      // the real one shows (the capture's own copy is taken before them: menus flickered between real and generated frames)
      bool            finalColour = false;
      // 08/12 (fgpanel0812, d3d9.vrFrameGenPanelsAfter): the colour is the eye before our panels; they come from this overlay set (-1: none,
      // the colour as submitted)
      int32_t         overlaySet = -1;
      // 02/12: our D3D9 depth surface the depth is copied into by DXVK, and its Vulkan image (read by the generator at its run)
      Com<IDirect3DSurface9>     depthD3d;
      Com<ID3D9VkInteropTexture> depthD3dTex;
      D3DSURFACE_DESC            depthD3dDesc = { };
      VkImage                    depthSrc = VK_NULL_HANDLE;
      VkImageLayout              depthSrcLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      // 08/12 (fgmarks0812, d3d9.vrFrameGenObjectMotion): the eye's object-motion picture (the actor mask, A16B16G16R16F) copied by DXVK in
      // order at the eye's end into a texture of ours, its Vulkan image; the camera and lens this eye was drawn with one frame before
      Com<IDirect3DTexture9>     velD3d;
      Com<IDirect3DSurface9>     velD3dSurf;
      Com<ID3D9VkInteropTexture> velD3dTex;
      D3DSURFACE_DESC            velD3dDesc = { };
      VkImage                    velSrc = VK_NULL_HANDLE;
      VkImageLayout              velSrcLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      VkFormat                   velSrcFormat = VK_FORMAT_UNDEFINED;
      bool                       velValid = false;
      bool                       prevValid = false;   // (the capture before was this eye's previous game frame)
      bool                       prevLensSet = false;
      VrGameCameraState          prevCam = { };
      float                      prevLens[4] = { };
      double                     prevSpan = 0.0;   // s from the eye's capture before
      // (the work eye's: the full-size copy, the half-size picture csKey reads, the reduce pass's set)
      Image                      velCopy, velHalf;
      VkDescriptorSet            setVel = VK_NULL_HANDLE;
    };

    std::mutex g_mutex;
    VkQueue     g_altQueue = VK_NULL_HANDLE;
    bool        g_backStep = false;      // 06/12 round 4 (d3d9.vrFrameGenBackStep)
    VkSemaphore g_altWait = VK_NULL_HANDLE, g_altSignal = VK_NULL_HANDLE;
    bool       g_ready = false, g_failed = false;
    Com<ID3D9VkInteropDevice> g_interop;
    VkInstance       g_instance = VK_NULL_HANDLE;
    VkPhysicalDevice g_physical = VK_NULL_HANDLE;
    VkDevice         g_device   = VK_NULL_HANDLE;
    VkQueue          g_queue    = VK_NULL_HANDLE;
    uint32_t         g_family   = 0;
    VkPhysicalDeviceMemoryProperties g_memory = { };
    float            g_timestampNs = 1.0f;

    VkDescriptorSetLayout g_setLayout = VK_NULL_HANDLE;
    VkPipelineLayout      g_pipeLayout = VK_NULL_HANDLE;
    VkPipeline            g_pipeKey = VK_NULL_HANDLE, g_pipeDisp = VK_NULL_HANDLE, g_pipeGen = VK_NULL_HANDLE, g_pipeBlit = VK_NULL_HANDLE;
    VkPipeline            g_pipeDepth = VK_NULL_HANDLE, g_pipeDepthMs = VK_NULL_HANDLE;
    VkDescriptorPool      g_descPool = VK_NULL_HANDLE;
    VkSampler             g_sampler = VK_NULL_HANDLE;
    VkCommandPool         g_cmdPool = VK_NULL_HANDLE;
    VkCommandBuffer       g_renderCmd = VK_NULL_HANDLE;
    VkFence               g_renderFence = VK_NULL_HANDLE;
    VkQueryPool           g_queries = VK_NULL_HANDLE;
    bool                  g_queriesPending = false;
    Image                 g_vel;   // csKey's velocity picture: unused (no NPC velocity yet), bound as a 1x1
    bool                  g_velReady = false;
    // 08/12 (fgmarks0812): d3d9.vrFrameGenCapsulesModwvr, d3d9.vrFrameGenObjectMotion; the reduce pass; 'VR: Stats fgmarks'
    std::atomic<bool>     g_capModwvr { true }, g_objMotion { true };
    // 08/12 (marks1649-0812, d3d9.vrFrameGenNearDraw): MODWVR's near draw = our first-person mark (velIn.w 2) on foot: the capsules and the body
    // cylinder only for the arms', gun's and body's pixels (never the world's behind them), no own motion for those (his: h0/h1/bm alone)
    std::atomic<bool>     g_nearDraw { true };
    VkPipeline            g_pipeVel = VK_NULL_HANDLE;
    VkPipeline            g_pipeVelMs = VK_NULL_HANDLE;   // 10/12 (npcfg1012, d3d9.vrObjectMotionFsr1): csVel reading the game's MSAA depth
    struct LastCam { bool valid = false, lensSet = false; VrGameCameraState cam = { }; float lens[4] = { }; LARGE_INTEGER when = { }; uint64_t frame = 0; };
    LastCam               g_lastCam[2];
    struct MarkSums {
      uint32_t pairs = 0, foot = 0, velEyes = 0, noCopy = 0, noPrev = 0, sizeOff = 0, msDepth = 0, capLong = 0, capShort = 0;
      uint32_t copied = 0, copyFailed = 0, madeFailed = 0, noMask = 0;
      uint32_t nearEyes = 0;   // 08/12 (marks1649-0812): eyes given the near draw from the first-person mark
      uint32_t velEyesMs = 0;  // 10/12 (npcfg1012): of vel_eyes, those on the game's MSAA depth (FSR 1 + MSAA)
      double   miscSum = 0.0, miscMost = 0.0, spanMsSum = 0.0;
      // 08/12 (fullgrid0812): the pairs' GPU time read in the window (ms, both eyes): all, and by part (as VrFgStats::partMs)
      uint32_t gpuN = 0;
      double   gpuSum = 0.0, gpuMost = 0.0, partSum[6] = { };
    } g_mk;
    LARGE_INTEGER         g_mkLast = { };
    bool                  g_mkTold = false;
    // 08/12 (fullgrid0812, d3d9.vrFrameGenFullGrid; user: the generated frames tremble against MODWVR's at the same pixel load): csKey / csDisp /
    // psGen on a grid of the drawn size, as MODWVR's helper (his size = the eye as drawn, crop / gcrop in drawn px, misc.y 48 at 0x14000a9a0;
    // his velIn not reduced) - false: half the drawn size each way (the nearest depth of each 2x2, the vectors halved, misc.y 32), as before.
    // Read once when the generator starts (a change needs a restart)
    bool                  g_fullGrid = true;
    uint32_t              g_gridToldW = 0, g_gridToldH = 0;

    // 01/12 (X2): two sets of the two eyes: the capture writes one while the other keeps the last COMPLETE pair, so a frame being drawn
    // (its left eye captured, not its right) never takes the shown frame's picture away; the generator reads the set of the frame asked for
    // 02/12 (631b log: 'the shown frame's two eyes are no longer captured' ~300 / 5 s): as many capture sets as the OpenXR ring holds frames
    // (5: the GPU backlog's pending frames plus the shown one), only their inputs each (the depth copy and the picture, ~107 MB an eye at
    // 4288x3215 / 2987x3215); the work pictures are shared by the sets (g_work, one per eye). The set holding the SHOWN frame
    // (vrFrameGenProtect) and the newest complete pair are never written over
    constexpr uint32_t SetCount = 5;
    Eye      g_sets[SetCount][2];
    Eye      g_work[2];
    int32_t  g_write = 0, g_complete = -1;
    std::atomic<uint64_t> g_protect { 0 };
    // 02/12 (user: 'the frame gen looks awful'; MODWVR's 'fillhalf' is a test command, his frames are drawn at the FULL size with 'ps'):
    // d3d9.vrOpenXrFrameGenFull: the generated pair drawn at the eye's full size (ord.y 1) instead of half each way upscaled by the runtime
    std::atomic<bool> g_fullOut { false };
    uint64_t g_capturesSkipped = 0;
    std::atomic<uint64_t> g_completeFrame { 0 };
    uint64_t g_frame = 0;

    // The game camera's own motion: the last two finished frames' base camera
    // 02/12 (user: 'frames out of place' flying, driving, running fast): the whole turn of the base camera kept (its axes), the game's own
    // step of that frame (BSTimer +0x10, real seconds, the step its movement was made with) and how far it moved from the frame before
    struct BaseSample { bool valid = false; VrVector3 position = { }; float yaw = 0.0f; LARGE_INTEGER when = { };
                        VrVector3 right = { }, forward = { }, up = { }; float step = 0.0f; float moved = 0.0f; };
    BaseSample g_base[2];
    // 02/12 (log a0df: in the car the two-frame turn rate up to 261 deg/s, the car's own log tens): the last 4 samples, a vehicle's motion
    // taken over the last 3 intervals (d3d9.vrFrameGenVehicleSmooth)
    BaseSample g_hist[4];
    std::atomic<bool> g_vehicleSmooth { true };

    // 02/12 (d3d9.vrFrameGenVehicleTurn, d3d9.vrFrameGenGameStep, d3d9.vrFrameGenFastJump)
    std::atomic<bool> g_vehicleTurn { true };
    std::atomic<bool> g_gameStep    { true };
    std::atomic<bool> g_fastJump    { true };

    // 07/12 (fgveic0712, d3d9.vrFrameGenFollowVehicle / d3d9.vrFrameGenFollowScale): the followed vehicle's last 4 samples (third person)
    std::atomic<bool>  g_follow { true };
    std::atomic<float> g_followScale { 1.0f };
    struct FollowSample { bool valid = false; VrVector3 position = { }; float yaw = 0.0f; LARGE_INTEGER when = { }; };
    FollowSample g_followHist[4];

    // 07/12 (fgveic0712): 'VR: Stats fg_motion': the game camera each slot presented (position, heading, display time, situation;
    // bucket 4 = a menu / panel up), the second difference's sums by situation, the slots by kind, the followed vehicle's own move
    struct PresentedCam { bool valid = false; VrVector3 position = { }; float yaw = 0.0f; int64_t at = 0; uint32_t bucket = 0;
                          // 07/12 (fgveic0712b): the moment the shown game camera belongs to (QPC seconds: a real frame's capture, a
                          // generated one's shown frame's capture + its dt); the slot's kind (0 real on time, 1 real early, 2 real late,
                          // 3 generated, 4 repeated); a generated one's dt, a real one's display time less the one it was drawn for (ms)
                          double cam = 0.0; uint32_t kind = 0; double dtMs = 0.0, offMs = 0.0;
                          std::string why;   // 07/12 (fgveic0712c): a repeat's reason (the slot's skip)
                        };
    PresentedCam g_present[3];
    PresentedCam g_lastGenCam;
    struct ShakeSums { uint32_t n = 0; double cmSq = 0.0, cmMost = 0.0, degSq = 0.0, degMost = 0.0, pxSq = 0.0, pxMost = 0.0; };
    ShakeSums g_shake[5];
    uint32_t  g_slotKinds[4] = { };
    uint32_t  g_followPairs = 0, g_followOnPairs = 0;
    double    g_followCmSum = 0.0, g_followCmMost = 0.0, g_followPxSum = 0.0, g_followPxMost = 0.0;
    double    g_pxPerDeg = 0.0;

    // 08/12 (fgmodwvr0812): the hand capsules' window ('VR: Stats fg_fill' cap_*)
    std::atomic<uint64_t> g_capPairs { 0 }, g_capRefused { 0 };
    // 09/12 (fgmath0912, d3d9.vrFrameGenFillMotion): MODWVR's player motion in the fill mode ('VR: Stats fg_fill' mwm_*): pairs made that way,
    // those with the head only (the move >= 64 units or the turn >= 0.15 rad, or no interval), those whose ratio hit 4.0, pairs the old rules
    // would have refused (jump / snap turn / 0.2 s gap) made now
    std::atomic<uint64_t> g_mwmPairs { 0 }, g_mwmHeadOnly { 0 }, g_mwmCapped { 0 }, g_mwmWasRefused { 0 };
    std::atomic<uint64_t> g_bakedRefused { 0 };   // 09/12 (fgmath0912, d3d9.vrFrameGenBakedPanelRefuse): pairs refused (menu baked in)
    // 09/12 (fgmath0912, d3d9.vrFrameGenFillFullGrid): the grid forced full for the fill mode at the generator's start
    bool                  g_fillFullGrid = false;
    std::mutex            g_capMutex;
    uint64_t              g_capHands = 0;
    double                g_capCm = 0.0, g_capCmMost = 0.0, g_capDeg = 0.0, g_capDegMost = 0.0;

    // 07/12 (fgveic0712b; the 2120 log: in 18 vehicle windows the camera's shake per metre per second went with the window's early + late
    // real frames, r 0.77; 5335 at 33 m/s with 5 of them: 9 cm, 6575 at 20 m/s with 109: 46 cm): the timeline. Each slot's 'lag' change
    // (the display's step less the shown camera's step, ms): 0 when the world moves as the clock does; by the slot's kind, on foot / in a
    // vehicle; the shake's cm by the newest slot's kind; real frame to real frame alone (the game's own pacing against the slots)
    struct LagSums { uint32_t n = 0; double msSq = 0.0, msMost = 0.0, cmSq = 0.0; uint32_t cmN = 0; };
    LagSums   g_lag[2][5];
    LagSums   g_realPace[2];
    PresentedCam g_lastReal[2];
    std::string  g_joltText;
    uint32_t     g_joltEvents = 0;
    int64_t      g_joltLastAt = 0;
    // 07/12 (fgveic0712c): in a vehicle a shown slot whose camera is EARLIER than the slot before's (the world stepped back): all, those
    // whose newest slot is a late real frame, the most (ms)
    uint32_t     g_camBack = 0, g_camBackLate = 0;
    double       g_camBackMost = 0.0;

    // 08/12 (fgmath0812, 'VR: Stats fg_err'; user: 'the same rubbish' in a vehicle with the pacing right): each generated pair's predicted
    // game camera (its source frame's base carried on by the speed and the turn over dt) kept until the NEXT real frame is shown; then the
    // truth for the pair's display time is the camera between the two real frames (linear in display time, the turn as a slerp) and the
    // error is measured: cm, the whole turn's deg, its part along the motion (+ = ahead = the next real steps back), px
    struct ErrRec { bool valid = false; uint64_t frame = 0; uint32_t phase = 0, bucket = 0; int64_t fromNs = 0, atNs = 0;
                    VrVector3 srcPos = { }, srcR = { }, srcF = { }, srcU = { }, predPos = { }, predR = { }, predF = { }, predU = { };
                    bool altValid = false; VrVector3 altPos = { }; };   // 08/12 (fgveicmont0812): the speed by the other time base
    ErrRec   g_errPend[16];
    struct ErrSums { uint32_t n = 0, ahead = 0, behind = 0, back = 0, yawAhead = 0, yawBehind = 0;
                     double cmSq = 0.0, cmMost = 0.0, alongSum = 0.0, degSq = 0.0, degMost = 0.0, yawSum = 0.0,
                            pxFarSq = 0.0, pxFarMost = 0.0, px5Sq = 0.0, px5Most = 0.0, dtSum = 0.0; };
    ErrSums  g_err[2][2];   // [on foot, vehicle][gen1 (and other), gen2]
    uint32_t g_errBeyond = 0, g_errLost = 0, g_errNoTruth = 0;
    // 08/12 (fgveicmont0812, 'VR: Stats fgveicmont' tb_*; measurement only): the same pairs' position error had the speed been divided by
    // the other time base (on foot the capture spacing instead of the game's step; in a vehicle the game's steps instead of the spacing),
    // and how steady each base makes the speed over the last 3 intervals (coefficient of variation, moving > 2 m/s)
    struct TbSums { uint32_t n = 0, cvN = 0; double cmSq = 0.0, altCmSq = 0.0, alongSum = 0.0, altAlongSum = 0.0, cvSpan = 0.0, cvStep = 0.0, offSum = 0.0; };
    TbSums   g_tb[2];   // [on foot, vehicle]
    // 08/12 (fgmath0812, d3d9.vrFrameGenMenuReturnClean): captures up to this frame are refused as a source (made with a menu up)
    uint64_t g_refuseUpTo = 0;
    uint32_t g_refusedPairs = 0;
    // 08/12 (fgpanel0812): pairs with the panels composed after (all / with the head's overlay / with the others'), refused for a missing set
    uint32_t g_paPairs = 0, g_paHead = 0, g_paOther = 0, g_paMissing = 0;

    // 08/12 (fgfsr4-0812, d3d9.vrFrameGenTemporalLens): pairs made from eyes the temporal upscaler drew (the depth = the game's whole widened,
    // jittered drawing; the picture = the eye's own columns at the output size): the depth read through its unjittered lens with the jitter
    // told (MODWVR's jnf.xy), the crop = the picture's columns in it, the generated lens widened alike (sums for 'VR: Stats fgfsr4')
    std::atomic<bool> g_temporalLens { true };
    std::mutex g_tlMutex;
    struct TlSums {
      uint32_t pairs = 0, oldPairs = 0, noLens = 0, bad = 0, fsr1Pairs = 0;   // (08/12 asyncfix0812: fsr1Pairs = of pairs, from FSR 1's columns)
      double   jitMost = 0.0, lensPxMost = 0.0, jitSum = 0.0;
      uint32_t jitN = 0;
      float    crop[4] = { }; uint32_t depthW = 0, depthH = 0, outW = 0, outH = 0;
    } g_tl;
    bool g_tlTold = false;

    // the motion seen by the generator, for the per-second line
    struct MotionSums {
      uint32_t pairs = 0, byStep = 0, bySpan = 0, fullTurn = 0;
      float    speedMost = 0.0f, turnMost = 0.0f, tiltMost = 0.0f;   // m/s, deg/s (whole), deg/s (off the vertical: pitch and roll)
      double   stepSpanOff = 0.0;                                     // sum of |step - span| / span
      uint32_t jumpsLetThrough = 0; float jumpMost = 0.0f;            // m
      uint32_t jumpsRefused = 0;    float jumpRefusedMost = 0.0f;     // m
      uint32_t smoothed = 0; double twoFrameTurnSq = 0.0, smoothTurnSq = 0.0; float twoFrameTurnMost = 0.0f, smoothTurnMost = 0.0f;   // deg/s
    } g_motion;
    VrFgStats  g_stats;

    bool fail(const char* why) {
      g_failed = true;
      Logger::warn(str::format("VR: Frame Gen L3: ", why, ": no generated frames this session (inserted frames stay repeats)"));
      return false;
    }

    template<typename Fn>
    bool load(Fn& fn, const char* name) {
      fn = reinterpret_cast<Fn>(fgvk.getDeviceProcAddr(g_device, name));
      return fn != nullptr;
    }

    uint32_t memoryType(uint32_t bits, VkMemoryPropertyFlags flags) {
      for (uint32_t i = 0; i < g_memory.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (g_memory.memoryTypes[i].propertyFlags & flags) == flags)
          return i;
      }

      return UINT32_MAX;
    }

    bool createImage(Image& img, VkFormat format, uint32_t w, uint32_t h, VkImageUsageFlags usage, VkImageAspectFlags aspect,
        VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT) {
      VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
      info.imageType   = VK_IMAGE_TYPE_2D;
      info.format      = format;
      info.extent      = { w, h, 1 };
      info.mipLevels   = 1;
      info.arrayLayers = 1;
      info.samples     = samples;
      info.tiling      = VK_IMAGE_TILING_OPTIMAL;
      info.usage       = usage;
      info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

      if (fgvk.CreateImage(g_device, &info, nullptr, &img.image) != VK_SUCCESS)
        return false;

      VkMemoryRequirements req = { };
      fgvk.GetImageMemoryRequirements(g_device, img.image, &req);
      VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      alloc.allocationSize  = req.size;
      alloc.memoryTypeIndex = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

      if (alloc.memoryTypeIndex == UINT32_MAX || fgvk.AllocateMemory(g_device, &alloc, nullptr, &img.memory) != VK_SUCCESS
       || fgvk.BindImageMemory(g_device, img.image, img.memory, 0) != VK_SUCCESS)
        return false;

      VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
      view.image    = img.image;
      view.viewType = VK_IMAGE_VIEW_TYPE_2D;
      view.format   = format;
      view.subresourceRange = { aspect, 0, 1, 0, 1 };

      if (fgvk.CreateImageView(g_device, &view, nullptr, &img.view) != VK_SUCCESS)
        return false;

      img.format = format;
      img.width  = w;
      img.height = h;
      img.samples = samples;
      return true;
    }

    void destroyImage(Image& img) {
      if (img.view)
        fgvk.DestroyImageView(g_device, img.view, nullptr);

      if (img.image)
        fgvk.DestroyImage(g_device, img.image, nullptr);

      if (img.memory)
        fgvk.FreeMemory(g_device, img.memory, nullptr);

      img = Image();
    }

    bool createUbo(Ubo& ubo, VkDeviceSize size) {
      VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
      info.size  = size;
      info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;

      if (fgvk.CreateBuffer(g_device, &info, nullptr, &ubo.buffer) != VK_SUCCESS)
        return false;

      VkMemoryRequirements req = { };
      fgvk.GetBufferMemoryRequirements(g_device, ubo.buffer, &req);
      VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      alloc.allocationSize  = req.size;
      alloc.memoryTypeIndex = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

      return alloc.memoryTypeIndex != UINT32_MAX && fgvk.AllocateMemory(g_device, &alloc, nullptr, &ubo.memory) == VK_SUCCESS
          && fgvk.BindBufferMemory(g_device, ubo.buffer, ubo.memory, 0) == VK_SUCCESS
          && fgvk.MapMemory(g_device, ubo.memory, 0, VK_WHOLE_SIZE, 0, &ubo.mapped) == VK_SUCCESS;
    }

    VkPipeline createPipeline(const uint32_t* code, size_t bytes) {
      VkShaderModuleCreateInfo info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
      info.codeSize = bytes;
      info.pCode    = code;
      VkShaderModule module = VK_NULL_HANDLE;

      if (fgvk.CreateShaderModule(g_device, &info, nullptr, &module) != VK_SUCCESS)
        return VK_NULL_HANDLE;

      VkComputePipelineCreateInfo pipe = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
      pipe.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      pipe.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
      pipe.stage.module = module;
      pipe.stage.pName  = "main";
      pipe.layout       = g_pipeLayout;
      VkPipeline pipeline = VK_NULL_HANDLE;

      if (fgvk.CreateComputePipelines(g_device, VK_NULL_HANDLE, 1, &pipe, nullptr, &pipeline) != VK_SUCCESS)
        pipeline = VK_NULL_HANDLE;

      fgvk.DestroyShaderModule(g_device, module, nullptr);
      return pipeline;
    }

    void barrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to,
        VkPipelineStageFlags srcStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VkPipelineStageFlags dstStage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT) {
      VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
      b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
      b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      b.oldLayout = from;
      b.newLayout = to;
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = image;
      b.subresourceRange = { aspect, 0, 1, 0, 1 };
      fgvk.CmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    bool initialise(IDirect3DDevice9* device) {
      if (g_ready)
        return true;

      if (g_failed)
        return false;

      if (FAILED(device->QueryInterface(__uuidof(ID3D9VkInteropDevice), reinterpret_cast<void**>(&g_interop))))
        return fail("the device has no Vulkan interop");

      g_interop->GetVulkanHandles(&g_instance, &g_physical, &g_device);
      uint32_t queueIndex = 0;
      g_interop->GetSubmissionQueue(&g_queue, &queueIndex, &g_family);

      HMODULE loader = GetModuleHandleA("vulkan-1.dll");
      fgvk.getDeviceProcAddr = loader ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(reinterpret_cast<void*>(GetProcAddress(loader, "vkGetDeviceProcAddr"))) : nullptr;
      fgvk.memoryProperties  = loader ? reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(reinterpret_cast<void*>(GetProcAddress(loader, "vkGetPhysicalDeviceMemoryProperties"))) : nullptr;
      fgvk.deviceProperties  = loader ? reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(reinterpret_cast<void*>(GetProcAddress(loader, "vkGetPhysicalDeviceProperties"))) : nullptr;

      if (!fgvk.getDeviceProcAddr || !fgvk.memoryProperties || !fgvk.deviceProperties || !g_device || !g_queue)
        return fail("the Vulkan loader or device is not reachable");

      bool ok = true;
#define FG_LOAD(name) ok = load(fgvk.name, "vk" #name) && ok;
      FG_LOAD(CreateImage) FG_LOAD(DestroyImage) FG_LOAD(GetImageMemoryRequirements) FG_LOAD(AllocateMemory) FG_LOAD(FreeMemory) FG_LOAD(BindImageMemory)
      FG_LOAD(CreateBuffer) FG_LOAD(DestroyBuffer) FG_LOAD(GetBufferMemoryRequirements) FG_LOAD(BindBufferMemory) FG_LOAD(MapMemory)
      FG_LOAD(CreateImageView) FG_LOAD(DestroyImageView) FG_LOAD(CreateSampler) FG_LOAD(CreateShaderModule) FG_LOAD(DestroyShaderModule)
      FG_LOAD(CreateDescriptorSetLayout) FG_LOAD(CreatePipelineLayout) FG_LOAD(CreateComputePipelines) FG_LOAD(CreateDescriptorPool)
      FG_LOAD(AllocateDescriptorSets) FG_LOAD(UpdateDescriptorSets) FG_LOAD(CreateCommandPool) FG_LOAD(AllocateCommandBuffers)
      FG_LOAD(BeginCommandBuffer) FG_LOAD(EndCommandBuffer) FG_LOAD(ResetCommandBuffer) FG_LOAD(QueueSubmit) FG_LOAD(CreateFence)
      FG_LOAD(WaitForFences) FG_LOAD(ResetFences) FG_LOAD(CmdPipelineBarrier) FG_LOAD(CmdCopyImage) FG_LOAD(CmdClearColorImage)
      FG_LOAD(CmdBindPipeline) FG_LOAD(CmdBindDescriptorSets) FG_LOAD(CmdDispatch) FG_LOAD(CreateQueryPool) FG_LOAD(CmdResetQueryPool)
      FG_LOAD(CmdWriteTimestamp) FG_LOAD(GetQueryPoolResults) FG_LOAD(GetFenceStatus)
#undef FG_LOAD

      if (!ok)
        return fail("a Vulkan function is missing");

      fgvk.memoryProperties(g_physical, &g_memory);
      VkPhysicalDeviceProperties props = { };
      fgvk.deviceProperties(g_physical, &props);
      g_timestampNs = props.limits.timestampPeriod > 0.0f ? props.limits.timestampPeriod : 1.0f;

      // One layout for every pass: his cbuffer, four textures, one storage picture, one sampler
      VkDescriptorSetLayoutBinding bindings[7] = { };
      bindings[0] = { BindUbo, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };

      for (uint32_t i = 0; i < 4; i++)
        bindings[1 + i] = { BindTex0 + i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };

      bindings[5] = { BindUav, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
      bindings[6] = { BindSampler, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr };
      VkDescriptorSetLayoutCreateInfo setInfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
      setInfo.bindingCount = 7;
      setInfo.pBindings = bindings;

      if (fgvk.CreateDescriptorSetLayout(g_device, &setInfo, nullptr, &g_setLayout) != VK_SUCCESS)
        return fail("no descriptor set layout");

      VkPipelineLayoutCreateInfo layoutInfo = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
      layoutInfo.setLayoutCount = 1;
      layoutInfo.pSetLayouts = &g_setLayout;

      if (fgvk.CreatePipelineLayout(g_device, &layoutInfo, nullptr, &g_pipeLayout) != VK_SUCCESS)
        return fail("no pipeline layout");

      g_pipeKey     = createPipeline(fg_cskey, sizeof(fg_cskey));
      g_pipeDisp    = createPipeline(fg_csdisp, sizeof(fg_csdisp));
      g_pipeGen     = createPipeline(fg_csgen, sizeof(fg_csgen));
      g_pipeBlit    = createPipeline(fg_csblit, sizeof(fg_csblit));
      // 08/12 (fullgrid0812, d3d9.vrFrameGenFullGrid): the grid MODWVR's passes run on (see g_fullGrid)
      g_fullGrid = Config::getUserConfig(true).getOption<bool>("d3d9.vrFrameGenFullGrid", true);
      // 09/12 (fgmath0912, d3d9.vrFrameGenFillFullGrid, True): with MODWVR's fill mode (d3d9.vrFrameGenModwvr) the grid is always the drawn
      // size, as his helper runs csKey / csDisp / psGen (one key per drawn pixel, no 2x2 nearest-depth reduce, no halved velocity), whatever
      // d3d9.vrFrameGenFullGrid says. False = d3d9.vrFrameGenFullGrid alone as before
      {
        const Config& uc = Config::getUserConfig(true);
        const bool fillGridKey = uc.getOption<bool>("d3d9.vrFrameGenFillFullGrid", true);
        const bool fillMode = uc.getOption<bool>("d3d9.vrFrameGenModwvr", false);
        g_fillFullGrid = fillGridKey && fillMode && !g_fullGrid;
        Logger::info(str::format("VR: Frame Gen (fgmath0912): d3d9.vrFrameGenFillFullGrid = ", fillGridKey ? "True" : "False", ", fill mode ",
          fillMode ? "on" : "off", ", d3d9.vrFrameGenFullGrid = ", g_fullGrid ? "True" : "False", ": ", g_fillFullGrid
            ? "the grid FORCED to the drawn size (MODWVR's helper; 'VR: Stats fg_fill' fill_full_grid=1)"
            : g_fullGrid ? "the grid already the drawn size" : "the half grid kept"));

        if (g_fillFullGrid)
          g_fullGrid = true;
      }

      if (g_fullGrid) {
        // (his: the depth read as drawn, one sample a pixel; the object-motion picture as it is)
        g_pipeDepth   = createPipeline(fg_csdepth, sizeof(fg_csdepth));
        g_pipeDepthMs = createPipeline(fg_csdepthms, sizeof(fg_csdepthms));
        g_pipeVel     = createPipeline(fg_csvelfull, sizeof(fg_csvelfull));
        g_pipeVelMs   = createPipeline(fg_csvelfullms, sizeof(fg_csvelfullms));   // 10/12 (npcfg1012)
      } else {
        // 01/12 (V2): MODWVR's half mode - his passes on the depth reduced 2x2 (the nearest of four), the picture made at half the size each way
        g_pipeDepth   = createPipeline(fg_csdepthhalf, sizeof(fg_csdepthhalf));
        g_pipeDepthMs = createPipeline(fg_csdepthhalfms, sizeof(fg_csdepthhalfms));
        // 08/12 (fgmarks0812): the object-motion picture reduced to the half-size depth (optional: without it, no own motion)
        g_pipeVel     = createPipeline(fg_csvel, sizeof(fg_csvel));
        g_pipeVelMs   = createPipeline(fg_csvelms, sizeof(fg_csvelms));   // 10/12 (npcfg1012): the nearest of each 2x2's samples
      }

      if (!g_pipeVel)
        Logger::warn("VR: Frame Gen (fgmarks0812): the object-motion reduce pass could not be made: no own motion (d3d9.vrFrameGenObjectMotion)");

      if (!g_pipeKey || !g_pipeDisp || !g_pipeGen || !g_pipeBlit || !g_pipeDepth || !g_pipeDepthMs)
        return fail("a pipeline of MODWVR's passes could not be made");

      VkDescriptorPoolSize sizes[4] = {
        // 02/12 (the log sessao-pisca-preto: the 4th eye's sets 'could not be made'): two capture sets x two eyes x 5 sets = 20 sets of
        // 1 buffer, 4 pictures, 1 storage, 1 sampler each; the pool held 16 sets (made for one set of eyes), the right eye of set 2 got none
        { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 48 }, { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 192 },
        { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 48 }, { VK_DESCRIPTOR_TYPE_SAMPLER, 48 } };
      VkDescriptorPoolCreateInfo poolInfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
      poolInfo.maxSets = 48;
      poolInfo.poolSizeCount = 4;
      poolInfo.pPoolSizes = sizes;

      if (fgvk.CreateDescriptorPool(g_device, &poolInfo, nullptr, &g_descPool) != VK_SUCCESS)
        return fail("no descriptor pool");

      VkSamplerCreateInfo sampler = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
      sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
      sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
      sampler.maxLod = 0.0f;

      if (fgvk.CreateSampler(g_device, &sampler, nullptr, &g_sampler) != VK_SUCCESS)
        return fail("no sampler");

      VkCommandPoolCreateInfo cmdPool = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
      cmdPool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
      cmdPool.queueFamilyIndex = g_family;

      if (fgvk.CreateCommandPool(g_device, &cmdPool, nullptr, &g_cmdPool) != VK_SUCCESS)
        return fail("no command pool");

      VkCommandBufferAllocateInfo alloc = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
      alloc.commandPool = g_cmdPool;
      alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      alloc.commandBufferCount = 1;
      VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
      fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

      if (fgvk.AllocateCommandBuffers(g_device, &alloc, &g_renderCmd) != VK_SUCCESS || fgvk.CreateFence(g_device, &fenceInfo, nullptr, &g_renderFence) != VK_SUCCESS)
        return fail("no command buffer");

      for (Eye& e : g_work) {
        if (fgvk.AllocateCommandBuffers(g_device, &alloc, &e.captureCmd) != VK_SUCCESS || fgvk.CreateFence(g_device, &fenceInfo, nullptr, &e.captureFence) != VK_SUCCESS
         || !createUbo(e.g, sizeof(GBlock)) || !createUbo(e.b, sizeof(BBlock)))
          return fail("no command buffer or constant buffer for an eye's work");
      }

      for (auto& set : g_sets) for (Eye& e : set) {
        if (fgvk.AllocateCommandBuffers(g_device, &alloc, &e.captureCmd) != VK_SUCCESS || fgvk.CreateFence(g_device, &fenceInfo, nullptr, &e.captureFence) != VK_SUCCESS
         || !createUbo(e.g, sizeof(GBlock)) || !createUbo(e.b, sizeof(BBlock)))
          return fail("no command buffer or constant buffer for an eye");
      }

      VkQueryPoolCreateInfo queries = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
      queries.queryType  = VK_QUERY_TYPE_TIMESTAMP;
      queries.queryCount = 13;   // (02/12: 0 start, 1 end, 2 after the depth, 3..12 each eye's five parts)

      if (fgvk.CreateQueryPool(g_device, &queries, nullptr, &g_queries) != VK_SUCCESS)
        g_queries = VK_NULL_HANDLE;

      if (!createImage(g_vel, VK_FORMAT_R16G16B16A16_SFLOAT, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
        return fail("no velocity stand-in");

      g_ready = true;
      Logger::info(str::format("VR: Frame Gen L3: MODWVR's generator ready on our Vulkan device (csKey, csDisp, psGen, genblit compiled from his HLSL; queue family ",
        g_family, ", timestamps ", g_queries ? "on" : "off", ")"));
      return true;
    }

    void writeSet(VkDescriptorSet set, const Ubo* ubo, VkDeviceSize uboSize, const VkImageView* textures, uint32_t textureCount, VkImageView storage, bool sampler) {
      VkWriteDescriptorSet writes[7] = { };
      VkDescriptorBufferInfo bufferInfo = { ubo ? ubo->buffer : VK_NULL_HANDLE, 0, uboSize };
      VkDescriptorImageInfo images[4] = { };
      VkDescriptorImageInfo storageInfo = { VK_NULL_HANDLE, storage, VK_IMAGE_LAYOUT_GENERAL };
      VkDescriptorImageInfo samplerInfo = { g_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED };
      uint32_t n = 0;

      if (ubo) {
        writes[n] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        writes[n].dstSet = set; writes[n].dstBinding = BindUbo; writes[n].descriptorCount = 1;
        writes[n].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; writes[n].pBufferInfo = &bufferInfo; n++;
      }

      for (uint32_t i = 0; i < textureCount; i++) {
        if (!textures[i])
          continue;

        images[i] = { VK_NULL_HANDLE, textures[i], i == 0 && !ubo ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL };
        writes[n] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        writes[n].dstSet = set; writes[n].dstBinding = BindTex0 + i; writes[n].descriptorCount = 1;
        writes[n].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; writes[n].pImageInfo = &images[i]; n++;
      }

      if (storage) {
        writes[n] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        writes[n].dstSet = set; writes[n].dstBinding = BindUav; writes[n].descriptorCount = 1;
        writes[n].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; writes[n].pImageInfo = &storageInfo; n++;
      }

      if (sampler) {
        writes[n] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        writes[n].dstSet = set; writes[n].dstBinding = BindSampler; writes[n].descriptorCount = 1;
        writes[n].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; writes[n].pImageInfo = &samplerInfo; n++;
      }

      fgvk.UpdateDescriptorSets(g_device, n, writes, 0, nullptr);
    }

    bool allocateSets(Eye& e) {
      if (e.setKey)
        return true;

      VkDescriptorSetLayout layouts[5] = { g_setLayout, g_setLayout, g_setLayout, g_setLayout, g_setLayout };
      VkDescriptorSet sets[5] = { };
      VkDescriptorSetAllocateInfo info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
      info.descriptorPool = g_descPool;
      info.descriptorSetCount = 5;
      info.pSetLayouts = layouts;

      if (fgvk.AllocateDescriptorSets(g_device, &info, sets) != VK_SUCCESS)
        return false;

      e.setDepth = sets[0]; e.setKey = sets[1]; e.setDisp = sets[2]; e.setGen = sets[3]; e.setBlit = sets[4];
      return true;
    }

    // The eye's pictures (re)made for the sizes drawn / shown now; the descriptor sets written for them
    void bindColour(Eye& w, const Eye& e, VkImageView ovHead = VK_NULL_HANDLE, VkImageView ovOther = VK_NULL_HANDLE);

    // 02/12: the input set's picture (e) and the eye's shared work pictures and descriptor sets (w)
    bool prepareEye(Eye& w, Eye& e, const VkImageCreateInfo& depthInfo, const VkImageCreateInfo& eyeInfo) {
      uint32_t W = depthInfo.extent.width, H = depthInfo.extent.height, OW = eyeInfo.extent.width, OH = eyeInfo.extent.height;
      // (08/12 fullgrid0812: the grid of csKey / csDisp / psGen - the drawn size, or half of it each way)
      const uint32_t HW = g_fullGrid ? W : (W + 1) / 2, HH = g_fullGrid ? H : (H + 1) / 2;
      const uint32_t HOW = g_fullOut ? OW : std::max(OW / 2, 1u), HOH = g_fullOut ? OH : std::max(OH / 2, 1u);

      if (!(e.colour.image && e.colour.width == OW && e.colour.height == OH && e.colour.format == eyeInfo.format)) {
        fgvk.WaitForFences(g_device, 1, &g_renderFence, VK_TRUE, 2000000000ull);
        destroyImage(e.colour);

        if (!createImage(e.colour, eyeInfo.format, OW, OH, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
          return fail(str::format("an input set's picture could not be made (", OW, "x", OH, ")").c_str());
      }

      if (w.depthCopy.image && w.depthCopy.width == W && w.depthCopy.height == H && w.depthCopy.format == depthInfo.format
       && w.depthCopy.samples == depthInfo.samples && w.out.width == HOW && w.out.height == HOH
       && w.depthView && w.setDepth && w.setKey && w.setDisp && w.setGen && w.setBlit)
        return true;
      // (02/12: pictures made but their view or sets not: made again, never used without them; the black right eye of sessao-pisca-preto)

      fgvk.WaitForFences(g_device, 1, &g_renderFence, VK_TRUE, 2000000000ull);

      if (w.depthView)
        fgvk.DestroyImageView(g_device, w.depthView, nullptr);

      w.depthView = VK_NULL_HANDLE;
      Image* all[] = { &w.depthCopy, &w.depthRaw, &w.key, &w.disp, &w.gen, &w.out };

      for (Image* img : all)
        destroyImage(*img);

      // 02/12: the depth aspect only (the stencil never read: half the copy)
      VkImageAspectFlags depthAspects = VK_IMAGE_ASPECT_DEPTH_BIT;
      const VkImageUsageFlags work = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
      bool stencil = depthInfo.format == VK_FORMAT_D24_UNORM_S8_UINT || depthInfo.format == VK_FORMAT_D32_SFLOAT_S8_UINT || depthInfo.format == VK_FORMAT_D16_UNORM_S8_UINT;

      if (!createImage(w.depthCopy, depthInfo.format, W, H, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            depthAspects | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0), depthInfo.samples)
       || !createImage(w.depthRaw, VK_FORMAT_R32_UINT, HW, HH, work, VK_IMAGE_ASPECT_COLOR_BIT)
       || !createImage(w.key, VK_FORMAT_R32_UINT, HW, HH, work, VK_IMAGE_ASPECT_COLOR_BIT)
       || !createImage(w.disp, VK_FORMAT_R32_UINT, HW, HH, work, VK_IMAGE_ASPECT_COLOR_BIT)
       || !createImage(w.gen, VK_FORMAT_R32G32_SFLOAT, HW, HH, work, VK_IMAGE_ASPECT_COLOR_BIT)
       || !createImage(w.out, VK_FORMAT_R32_UINT, HOW, HOH, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
        return fail(str::format("its pictures could not be made (depth ", W, "x", H, " format ", uint32_t(depthInfo.format), " x", uint32_t(depthInfo.samples),
          ", eye ", OW, "x", OH, " format ", uint32_t(eyeInfo.format), ")").c_str());

      VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
      view.image = w.depthCopy.image;
      view.viewType = VK_IMAGE_VIEW_TYPE_2D;
      view.format = depthInfo.format;
      view.subresourceRange = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };

      if (fgvk.CreateImageView(g_device, &view, nullptr, &w.depthView) != VK_SUCCESS || !allocateSets(w))
        return fail("the depth's view or the descriptor sets could not be made");

      // csDepth: the depth (its depth aspect) -> raw; csKey: G, depthIn, velIn -> key; csDisp: G, (t0 t1 unused), keyIn -> disp;
      // csGen: G, keyT, dispT, srcCol, depthIn -> gen; csBlit: B, g, f, sampler -> out (the picture bound again at each run: bindColour)
      const VkImageView depthTex[1] = { w.depthView };
      writeSet(w.setDepth, nullptr, 0, depthTex, 1, w.depthRaw.view, false);
      const VkImageView keyTex[3] = { w.depthRaw.view, g_vel.view, VK_NULL_HANDLE };
      writeSet(w.setKey, &w.g, sizeof(GBlock), keyTex, 2, w.key.view, false);
      const VkImageView dispTex[3] = { w.depthRaw.view, g_vel.view, w.key.view };
      writeSet(w.setDisp, &w.g, sizeof(GBlock), dispTex, 3, w.disp.view, false);
      bindColour(w, e);

      Logger::info(str::format("VR: Frame Gen: an eye's work pictures made: drawn ", W, "x", H, " (depth format ", uint32_t(depthInfo.format), ", ", uint32_t(depthInfo.samples),
        " sample(s)), shown ", OW, "x", OH, " (format ", uint32_t(eyeInfo.format), "); ", SetCount, " capture sets"));

      // 08/12 (fullgrid0812): the grid's line (once per size; the grid's pictures: raw depth, key, disp 4 bytes a cell, gen 8, the object
      // motion's 16 when used)
      if (g_gridToldW != HW || g_gridToldH != HH) {
        g_gridToldW = HW;
        g_gridToldH = HH;
        const double cells = double(HW) * double(HH);
        Logger::info(str::format("VR: Frame Gen (fullgrid0812): d3d9.vrFrameGenFullGrid = ", g_fullGrid ? "True" : "False", ": csKey / csDisp / psGen on a grid of ", HW, "x", HH,
          g_fullGrid ? " (the drawn size, as MODWVR's helper; uncovered search 48 px, his misc.y)" : " (half the drawn size each way, the nearest of each 2x2; uncovered search 32 half px)",
          " for an eye drawn ", W, "x", H, "; its pictures ", cells * 20.0 / 1048576.0, " MB an eye + ", cells * 16.0 / 1048576.0,
          " MB with the object motion (both eyes ", cells * 72.0 / 1048576.0, " MB); GPU time by part in 'VR: Stats fgmarks' gpu_*"));
      }
      return true;
    }

    // The input set's picture into the eye's work descriptor sets (the previous run finished: the render checks its fence first)
    void bindColour(Eye& w, const Eye& e, VkImageView ovHead, VkImageView ovOther) {
      const VkImageView genTex[4] = { w.key.view, w.disp.view, e.colour.view, w.depthRaw.view };
      writeSet(w.setGen, &w.g, sizeof(GBlock), genTex, 4, w.gen.view, true);
      // 08/12 (fgpanel0812): t2 / t3 the overlays (none: the 1x1 cleared to 0 = transparent)
      const VkImageView blitTex[4] = { w.gen.view, e.colour.view, ovHead ? ovHead : g_vel.view, ovOther ? ovOther : g_vel.view };
      writeSet(w.setBlit, &w.b, sizeof(BBlock), blitTex, 4, w.out.view, true);
    }

    // 08/12 (fgmarks0812, d3d9.vrFrameGenObjectMotion): the eye's object-motion picture copied (full size, its format) and reduced to the
    // half-size raw depth (R32G32B32A32_SFLOAT: glslang declares rgba32f); its set written at each run (the depth's view can be made again)
    bool prepareVel(Eye& w, VkFormat format) {
      const uint32_t W = w.depthCopy.width, H = w.depthCopy.height, HW = w.depthRaw.width, HH = w.depthRaw.height;

      if (w.velCopy.image && w.velCopy.width == W && w.velCopy.height == H && w.velCopy.format == format
       && w.velHalf.image && w.velHalf.width == HW && w.velHalf.height == HH && w.setVel)
        return true;

      fgvk.WaitForFences(g_device, 1, &g_renderFence, VK_TRUE, 2000000000ull);
      destroyImage(w.velCopy);
      destroyImage(w.velHalf);

      if (!w.setVel) {
        VkDescriptorSetAllocateInfo info = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        info.descriptorPool = g_descPool;
        info.descriptorSetCount = 1;
        info.pSetLayouts = &g_setLayout;

        if (fgvk.AllocateDescriptorSets(g_device, &info, &w.setVel) != VK_SUCCESS) {
          w.setVel = VK_NULL_HANDLE;
          return false;
        }
      }

      if (!createImage(w.velCopy, format, W, H, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT)
       || !createImage(w.velHalf, VK_FORMAT_R32G32B32A32_SFLOAT, HW, HH, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_IMAGE_ASPECT_COLOR_BIT)) {
        destroyImage(w.velCopy);
        destroyImage(w.velHalf);
        return false;
      }

      Logger::info(str::format("VR: Frame Gen (fgmarks0812): an eye's object-motion pictures made: copy ", W, "x", H, " (format ", uint32_t(format), "), ",
        g_fullGrid ? "full grid " : "half ", HW, "x", HH));
      return true;
    }

    // 08/12 (fgpanel0812): views of the overlays' pictures (DXVK's; never destroyed in a session: vr_panel_compose keeps the old ones)
    struct OverlayViewEntry { VkImage image = VK_NULL_HANDLE; VkImageView view = VK_NULL_HANDLE; uint32_t used = 0; };
    OverlayViewEntry g_ovViews[32];
    uint32_t         g_ovViewClock = 0;

    VkImageView overlayView(VkImage image, VkFormat format) {
      g_ovViewClock++;
      OverlayViewEntry* free = nullptr;

      for (OverlayViewEntry& v : g_ovViews) {
        if (v.image == image && v.view) {
          v.used = g_ovViewClock;
          return v.view;
        }

        if (!free || v.used < free->used)
          free = &v;
      }

      if (free->view) {
        fgvk.WaitForFences(g_device, 1, &g_renderFence, VK_TRUE, 2000000000ull);   // (the run before may read it)
        fgvk.DestroyImageView(g_device, free->view, nullptr);
        *free = OverlayViewEntry();
      }

      VkImageViewCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
      info.image = image;
      info.viewType = VK_IMAGE_VIEW_TYPE_2D;
      info.format = format;
      info.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

      if (format == VK_FORMAT_UNDEFINED || fgvk.CreateImageView(g_device, &info, nullptr, &free->view) != VK_SUCCESS) {
        free->view = VK_NULL_HANDLE;
        return VK_NULL_HANDLE;
      }

      free->image = image;
      free->used = g_ovViewClock;
      return free->view;
    }

    // Columns right, forward, up of the game's camera (its rotation: forward col 0, up col 1, right col 2)
    void axesOf(const VrGameCameraState& c, VrVector3& right, VrVector3& forward, VrVector3& up) {
      forward = { c.rotation[0], c.rotation[3], c.rotation[6] };
      up      = { c.rotation[1], c.rotation[4], c.rotation[7] };
      right   = { c.rotation[2], c.rotation[5], c.rotation[8] };
    }

    // 3x3 as rows
    struct M3 { float m[3][3]; };

    M3 fromQuat(const float q[4]) {
      float x = q[0], y = q[1], z = q[2], w = q[3];
      M3 r = { { { 1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w) },
                 { 2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w) },
                 { 2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y) } } };
      return r;
    }

    M3 mul(const M3& a, const M3& b) {
      M3 r = { };
      for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) for (int k = 0; k < 3; k++) r.m[i][j] += a.m[i][k] * b.m[k][j];
      return r;
    }

    M3 transpose(const M3& a) {
      M3 r = { };
      for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) r.m[i][j] = a.m[j][i];
      return r;
    }

    VrVector3 apply(const M3& a, const VrVector3& v) {
      return { a.m[0][0] * v.x + a.m[0][1] * v.y + a.m[0][2] * v.z, a.m[1][0] * v.x + a.m[1][1] * v.y + a.m[1][2] * v.z, a.m[2][0] * v.x + a.m[2][1] * v.y + a.m[2][2] * v.z };
    }

    M3 columns(const VrVector3& a, const VrVector3& b, const VrVector3& c) {
      M3 r = { { { a.x, b.x, c.x }, { a.y, b.y, c.y }, { a.z, b.z, c.z } } };
      return r;
    }

    float wrapAngle(float a) {
      return std::remainder(a, 6.2831853f);
    }

    void set4(float* d, float a, float b, float c, float e) {
      d[0] = a; d[1] = b; d[2] = c; d[3] = e;
    }

  }


  void vrFrameGenSetQueue(VkQueue queue, VkSemaphore waitSemaphore, VkSemaphore signalSemaphore) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_altQueue  = queue;
    g_altWait   = waitSemaphore;
    g_altSignal = signalSemaphore;
    Logger::info(queue ? "VR: Frame Gen: the generated pairs go to the OpenXR fill thread's own queue" : "VR: Frame Gen: the generated pairs go to DXVK's queue");
  }


  // 06/12 round 4 (d3d9.vrFrameGenBackStep)
  void vrFrameGenSetBackStep(bool on) {
    g_backStep = on;
    Logger::info(str::format("VR: Frame Gen: a real frame drawn for up to 30 ms after the slot's display time is ", on ? "stepped BACK to it (generated)" : "not generated from (repeated)",
      " (d3d9.vrFrameGenBackStep)"));
  }


  void vrFrameGenSetFull(bool full) {
    g_fullOut = full;
    Logger::info(str::format("VR: Frame Gen: the generated pair drawn at ", full ? "the eye's FULL size (as MODWVR's 'ps')" : "half size each way (upscaled by the runtime)",
      " (d3d9.vrOpenXrFrameGenFull)"));
  }


  void vrFrameGenSetMarksFixes(bool capsulesModwvr, bool objectMotion) {
    g_capModwvr = capsulesModwvr;
    g_objMotion = objectMotion;
    Logger::info(str::format("VR: Frame Gen (fgmarks0812): the hands' capsules ", capsulesModwvr
        ? "as MODWVR's 0x105fa230 (right: 30 cm behind the grip to 1 m ahead, 16 cm round; left: 30 cm behind to 22 cm ahead, 14 cm round)"
        : "ours (12 cm behind to 55 cm ahead, 13 cm round)",
      " (d3d9.vrFrameGenCapsulesModwvr); a thing's own motion from the object-motion picture (MODWVR's velIn, on foot) ", objectMotion ? "ON" : "off",
      " (d3d9.vrFrameGenObjectMotion); line 'VR: Stats fgmarks' every ~5 s"));
  }


  void vrFrameGenSetNearDraw(bool on) {
    g_nearDraw = on;
    vrActorMaskSetFirstPersonMark(on);
    Logger::info(str::format("VR: Frame Gen (marks1649-0812): MODWVR's near draw ", on
        ? "ON: on foot only the first-person pass's pixels (marked 2 in the object-motion picture's alpha: arms, gun, Pip-Boy, the body) take the hands' "
          "capsules (h0/h1: the controller at the generated slot) and the body cylinder (head only); the world behind or around them never does, "
          "and those pixels take no own motion (MODWVR's csKey: h0/h1/bm only in the near-draw slice)"
        : "off: any pixel in a capsule / the cylinder takes it (08/12 before marks1649)",
      " (d3d9.vrFrameGenNearDraw; needs d3d9.vrFrameGenObjectMotion); 'near_eyes' / 'fp_marked' in 'VR: Stats fgmarks'"));
  }


  void vrFrameGenSetVehicleSmooth(bool on) {
    g_vehicleSmooth = on;
    Logger::info(str::format("VR: Frame Gen motion: in a car or an aircraft the speed and turn taken over the last 3 frame intervals ", on ? "ON" : "off (the last one alone)",
      " (d3d9.vrFrameGenVehicleSmooth)"));
  }


  void vrFrameGenSetMotion(bool vehicleTurn, bool gameStep, bool fastJump) {
    g_vehicleTurn = vehicleTurn;
    g_gameStep    = gameStep;
    g_fastJump    = fastJump;
    Logger::info(str::format("VR: Frame Gen motion: in a car or an aircraft the vehicle's whole turn carried on (pitch and roll too) ", vehicleTurn ? "ON" : "off",
      " (d3d9.vrFrameGenVehicleTurn); speed from the game's own step of the frame ", gameStep ? "ON" : "off (the time between captures)",
      " (d3d9.vrFrameGenGameStep); a fast camera's move a jump only past 2.5x the frame before's ", fastJump ? "ON" : "off (1.5 m)", " (d3d9.vrFrameGenFastJump)"));
  }


  std::string vrFrameGenMotionSummary() {
    std::lock_guard<std::mutex> lock(g_mutex);
    MotionSums m = g_motion;
    g_motion = MotionSums();

    if (!m.pairs && !m.jumpsRefused)
      return std::string();

    return str::format("; motion: fastest ", m.speedMost, " m/s, turning up to ", m.turnMost, " deg/s (pitch/roll up to ", m.tiltMost, " deg/s), vehicle's whole turn in ",
      m.fullTurn, " of ", m.pairs, " pairs; speed by the game's step ", m.byStep, " (it differs from our capture spacing by ", m.byStep ? m.stepSpanOff / m.byStep * 100.0 : 0.0,
      " % on average), by the capture spacing ", m.bySpan, "; moves over 1.5 m let through ", m.jumpsLetThrough, " (up to ", m.jumpMost, " m), jumps refused ",
      m.jumpsRefused, " (up to ", m.jumpRefusedMost, " m)",
      m.smoothed ? str::format("; vehicle smoothing in ", m.smoothed, " pairs: the turn rate from the last frame alone rms ", std::sqrt(m.twoFrameTurnSq / m.smoothed),
        " deg/s (most ", m.twoFrameTurnMost, "), over 3 intervals rms ", std::sqrt(m.smoothTurnSq / m.smoothed), " (most ", m.smoothTurnMost, ")") : std::string());
  }


  void vrFrameGenProtect(uint64_t frame) {
    g_protect = frame;
  }


  uint64_t vrFrameGenCompleteFrame() {
    return g_completeFrame.load();
  }


  bool vrFrameGenFinalColour(uint64_t frame, VkImage images[2], VkFormat& format, uint32_t& width, uint32_t& height, int32_t overlaySet) {
    // (try only: the caller holds DXVK's queue, and the generator's render takes this mutex before the queue)
    std::unique_lock<std::mutex> lock(g_mutex, std::try_to_lock);

    if (!lock.owns_lock() || !frame)
      return false;

    for (auto& set : g_sets) {
      if (set[0].valid && set[1].valid && set[0].frame == frame && set[1].frame == frame && set[0].colour.image && set[1].colour.image) {
        images[0] = set[0].colour.image;
        images[1] = set[1].colour.image;
        format = set[0].colour.format;
        width  = set[0].colour.width;
        height = set[0].colour.height;
        set[0].finalColour = set[1].finalColour = true;
        set[0].overlaySet = set[1].overlaySet = overlaySet;
        return true;
      }
    }

    return false;
  }


  const char* vrFrameGenSituationName(VrFgSituation situation) {
    switch (situation) {
      case VrFgSituation::OnFoot:   return "on foot";
      case VrFgSituation::Car1st:   return "car 1st person";
      case VrFgSituation::Car3rd:   return "car 3rd person";
      case VrFgSituation::Aircraft: return "aircraft";
      default:                      return "?";
    }
  }


  void vrFrameGenCapture(IDirect3DDevice9* device, uint32_t eye, IDirect3DSurface9* eyeSurface, const VrFgEyeCapture& info) {
    if (eye > 1 || !device || !eyeSurface)
      return;

    std::lock_guard<std::mutex> lock(g_mutex);

    if (!initialise(device))
      return;

    // (a new frame's left eye: into the set that does not hold the last complete pair)
    if (eye == 0)
    {
      // the set with the oldest frame, never the one holding the shown frame nor the newest complete pair
      uint64_t keep = g_protect;
      int32_t pick = -1;

      for (int32_t s = 0; s < int32_t(SetCount); s++) {
        const Eye& a = g_sets[s][0];
        bool kept = s == g_complete || (keep && a.frame == keep && a.valid);
        if (!kept && (pick < 0 || a.frame < g_sets[pick][0].frame))
          pick = s;
      }

      g_write = pick >= 0 ? pick : (g_complete + 1) % int32_t(SetCount);
    }

    Eye& e = g_sets[g_write][eye];
    e.valid = false;
    e.finalColour = false;
    e.overlaySet = -1;
    Com<IDirect3DSurface9> depth;
    Com<ID3D9VkInteropTexture> depthTex, eyeTex;

    if (FAILED(device->GetDepthStencilSurface(&depth)) || depth == nullptr
     || FAILED(depth->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&depthTex)))
     || FAILED(eyeSurface->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&eyeTex))))
      return;

    VkImage depthImage = VK_NULL_HANDLE, eyeImage = VK_NULL_HANDLE;
    VkImageLayout depthLayout = VK_IMAGE_LAYOUT_UNDEFINED, eyeLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageCreateInfo depthInfo = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO }, eyeInfo = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };

    if (FAILED(depthTex->GetVulkanImageInfo(&depthImage, &depthLayout, &depthInfo)) || FAILED(eyeTex->GetVulkanImageInfo(&eyeImage, &eyeLayout, &eyeInfo))
     || !depthImage || !eyeImage || eyeInfo.samples != VK_SAMPLE_COUNT_1_BIT)
      return;

    if (!prepareEye(g_work[eye], e, depthInfo, eyeInfo))
      return;

    // 02/12 (sessao-pisca-preto-final: 'eye capture 6-8 ms' per eye on the render thread): no Vulkan submission here any more. The game's
    // depth is copied into a depth surface of ours by DXVK itself, in order with the rendering (no wait on the CPU: the old way flushed and
    // synchronised DXVK's command thread and locked its queue, twice a frame); the generator reads that copy when it runs. The picture is
    // not copied here: the eye as submitted (with our panels) is, by the OpenXR backend (vrFrameGenFinalColour)
    D3DSURFACE_DESC depthDesc = { };

    if (FAILED(depth->GetDesc(&depthDesc)))
      return;

    if (!e.depthD3d || e.depthD3dDesc.Width != depthDesc.Width || e.depthD3dDesc.Height != depthDesc.Height || e.depthD3dDesc.Format != depthDesc.Format
     || e.depthD3dDesc.MultiSampleType != depthDesc.MultiSampleType) {
      e.depthD3d = nullptr;
      e.depthD3dTex = nullptr;
      Com<IDirect3DSurface9> surface;

      if (FAILED(device->CreateDepthStencilSurface(depthDesc.Width, depthDesc.Height, depthDesc.Format, depthDesc.MultiSampleType, depthDesc.MultiSampleQuality,
            FALSE, &surface, nullptr))
       || FAILED(surface->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&e.depthD3dTex)))) {
        static uint32_t told = 0;
        if (told++ < 3)
          Logger::warn("VR: Frame Gen: our depth surface for the capture could not be made");
        return;
      }

      e.depthD3d = surface;
      e.depthD3dDesc = depthDesc;
    }

    if (!static_cast<D3D9DeviceEx*>(device)->VrCopyDepthAsync(depth.ptr(), e.depthD3d.ptr())) {
      static uint32_t told = 0;
      if (told++ < 3)
        Logger::warn("VR: Frame Gen: the depth could not be copied (size, format or samples differ)");
      return;
    }

    VkImageCreateInfo copyInfo = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    e.depthSrc = VK_NULL_HANDLE;

    if (FAILED(e.depthD3dTex->GetVulkanImageInfo(&e.depthSrc, &e.depthSrcLayout, &copyInfo)) || !e.depthSrc)
      return;

    static bool toldAsync = false;
    if (!toldAsync) {
      toldAsync = true;
      Logger::info(str::format("VR: Frame Gen: eye capture without any wait on the CPU: the depth copied by DXVK in order (", depthDesc.Width, "x", depthDesc.Height,
        "), the picture taken as submitted"));
    }

    // 08/12 (fgmarks0812, d3d9.vrFrameGenObjectMotion): the eye's object-motion picture (vr_actor_mask's, this eye's: the next eye's scene
    // clears it) copied by DXVK in order into a texture of ours, as the depth is
    e.velValid = false;

    if (g_objMotion.load(std::memory_order_relaxed) && g_pipeVel) {
      // 10/12 (npcfg1012, d3d9.vrObjectMotionFsr1): with FSR 1 (no temporal upscaler to make the mask) this capture keeps the mask drawn,
      // at the game's eye target (its size and MSAA) - nothing when the Frame Gen is off (no capture); with MSAA only if csVel can read it;
      // only on foot and not following a vehicle (the only case velUse takes it)
      if (info.situation == VrFgSituation::OnFoot && !info.follow)
        vrActorMaskFsr1Feed(depthDesc.Width, depthDesc.Height, depthDesc.MultiSampleType,
          depthDesc.MultiSampleType == D3DMULTISAMPLE_NONE || g_pipeVelMs != VK_NULL_HANDLE);
      // 10/12 (npcfg1012): the mask's drawn surface (multisampled with the game's MSAA: the StretchRect below resolves it)
      Com<IDirect3DSurface9> maskSurf = vrActorMaskPeekSurface(eye);
      D3DSURFACE_DESC md = { };

      if (maskSurf == nullptr) {
        g_mk.noMask++;
      } else if (SUCCEEDED(maskSurf->GetDesc(&md))) {
        if (e.velD3d == nullptr || e.velD3dDesc.Width != md.Width || e.velD3dDesc.Height != md.Height || e.velD3dDesc.Format != md.Format) {
          e.velD3d = nullptr;
          e.velD3dSurf = nullptr;
          e.velD3dTex = nullptr;
          e.velD3dDesc = { };
          Com<IDirect3DTexture9> tex;
          Com<IDirect3DSurface9> surf;
          Com<ID3D9VkInteropTexture> itex;

          if (SUCCEEDED(device->CreateTexture(md.Width, md.Height, 1, D3DUSAGE_RENDERTARGET, md.Format, D3DPOOL_DEFAULT, &tex, nullptr))
           && SUCCEEDED(tex->GetSurfaceLevel(0, &surf))
           && SUCCEEDED(tex->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&itex)))) {
            e.velD3d = tex;
            e.velD3dSurf = surf;
            e.velD3dTex = itex;
            e.velD3dDesc = md;
          } else {
            g_mk.madeFailed++;
          }
        }

        if (e.velD3dSurf != nullptr) {
          VkImageCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
          e.velSrc = VK_NULL_HANDLE;

          if (SUCCEEDED(device->StretchRect(maskSurf.ptr(), nullptr, e.velD3dSurf.ptr(), nullptr, D3DTEXF_NONE))
           && SUCCEEDED(e.velD3dTex->GetVulkanImageInfo(&e.velSrc, &e.velSrcLayout, &vi)) && e.velSrc) {
            e.velSrcFormat = vi.format;
            e.velValid = true;
            g_mk.copied++;
          } else {
            g_mk.copyFailed++;
          }
        }
      }
    }

    e.info  = info;
    QueryPerformanceCounter(&e.when);

    // 08/12 (fgmarks0812): this eye's camera and lens one game frame before (its own motion's 'previous camera'; MODWVR's pfr, r0-r2)
    {
      uint64_t vrStereoFrameNumber();   // vr_render_passes.cpp
      LARGE_INTEGER qf;
      QueryPerformanceFrequency(&qf);
      LastCam& lc = g_lastCam[eye];
      const uint64_t frameNow = vrStereoFrameNumber();
      e.prevValid   = lc.valid && frameNow == lc.frame + 1;
      e.prevLensSet = lc.lensSet;
      e.prevCam     = lc.cam;
      std::memcpy(e.prevLens, lc.lens, sizeof(e.prevLens));
      e.prevSpan    = lc.valid ? double(e.when.QuadPart - lc.when.QuadPart) / double(qf.QuadPart) : 0.0;
      lc.valid   = true;
      lc.lensSet = info.lensSet;
      lc.cam     = info.camera;
      std::memcpy(lc.lens, info.lens, sizeof(lc.lens));
      lc.when    = e.when;
      lc.frame   = frameNow;
    }

    if (eye == 0) {
      g_frame++;
      // the game camera's own motion, once a frame
      g_base[0] = g_base[1];
      g_base[1].valid    = true;
      g_base[1].moved    = g_base[0].valid ? vrLength(info.base.position - g_base[0].position) : 0.0f;
      g_base[1].position = info.base.position;
      g_base[1].yaw      = std::atan2(info.base.forward.x, info.base.forward.y);
      g_base[1].when     = e.when;
      g_base[1].right    = info.base.right;
      g_base[1].forward  = info.base.forward;
      g_base[1].up       = info.base.up;
      g_base[1].step     = 0.0f;
      for (int h = 0; h < 3; h++) g_hist[h] = g_hist[h + 1];

      if (VrGameMemory::readable(VrGame::AppTimer, VrGame::TimerSize))
        g_base[1].step = *reinterpret_cast<const float*>(VrGame::AppTimer + VrGame::TimerStep);

      g_hist[3] = g_base[1];

      // 07/12 (fgveic0712): the followed vehicle (third person), once a frame
      for (int h = 0; h < 3; h++) g_followHist[h] = g_followHist[h + 1];
      g_followHist[3].valid    = info.follow;
      g_followHist[3].position = info.followSeat.position;
      g_followHist[3].yaw      = std::atan2(info.followSeat.forward.x, info.followSeat.forward.y);
      g_followHist[3].when     = e.when;
    }

    e.frame = g_frame;
    e.valid = true;

    if (eye == 1 && g_sets[g_write][0].valid && g_sets[g_write][0].frame == g_frame) {
      g_complete = g_write;
      g_completeFrame = g_frame;
    }
    static bool told = false;

    if (!told) {
      told = true;
      Logger::info(str::format("VR: Frame Gen L3: the first eye captured (depth ", depthInfo.extent.width, "x", depthInfo.extent.height, ", picture ",
        eyeInfo.extent.width, "x", eyeInfo.extent.height, ", near ", info.camera.frustum[4], " far ", info.camera.frustum[5], " units)"));
    }
  }


  bool vrFrameGenEyeImage(uint32_t& width, uint32_t& height, VkFormat& format) {
    std::lock_guard<std::mutex> lock(g_mutex);

    if (!g_ready || g_complete < 0)
      return false;

    // 02/12 (d44c / b104: xrCreateSwapchain (generated) -2 at every try): since d44c the output picture lives in the shared work (g_work),
    // the input sets have none: the size asked was 0x0. Now the work's
    width  = g_work[0].out.width;    // (the half mode's picture)
    height = g_work[0].out.height;
    format = g_sets[g_complete][0].colour.format;
    return width && height;
  }


  VrFgStats vrFrameGenStats() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_stats;
  }


  bool vrFrameGenRender(const VrFgRequest& req, const char*& reason) {
    std::lock_guard<std::mutex> lock(g_mutex);
    reason = nullptr;

    if (!g_ready) {
      reason = g_failed ? "the generator failed to start" : "no eye captured yet";
      return false;
    }

    // The set of the frame asked for (0: the newest complete pair)
    Eye* eyes = nullptr;

    for (uint32_t s = 0; s < SetCount && !eyes; s++) {
      Eye* set = g_sets[s];
      bool complete = set[0].valid && set[1].valid && set[0].frame == set[1].frame;

      if (complete && (req.frame ? set[0].frame == req.frame : int32_t(s) == g_complete))
        eyes = set;
    }

    if (!eyes) {
      reason = req.frame ? "the shown frame's two eyes are no longer captured" : "the two eyes of the last frame are not both captured";
      return false;
    }

    // 02/12: the situation of the frame asked for, known before any skip (the per-situation counts of skips were all 'on foot')
    g_stats.situation = eyes[0].info.situation;

    // 08/12 (fgmath0812, d3d9.vrFrameGenMenuReturnClean): never from a frame captured before the return from a menu, and not before two
    // frames after it gave the camera's speed again
    if (g_refuseUpTo && (eyes[0].frame <= g_refuseUpTo || !g_base[0].valid || !g_base[1].valid)) {
      g_refusedPairs++;
      reason = eyes[0].frame <= g_refuseUpTo ? "a frame captured before the return from a menu (d3d9.vrFrameGenMenuReturnClean)"
             : "the camera's history forgotten after a menu: two new frames needed (d3d9.vrFrameGenMenuReturnClean)";
      return false;
    }

    // 02/12: never with an eye whose view or descriptor sets are missing (bound as null: that eye came out black)
    for (uint32_t i = 0; i < 2; i++) {
      const Eye& e = eyes[i];
      const Eye& w = g_work[i];

      if (g_failed || !e.depthSrc || !w.depthView || !w.setDepth || !w.setKey || !w.setDisp || !w.setGen || !w.setBlit) {
        static uint32_t told = 0;
        if (told++ < 5)
          Logger::warn(str::format("VR: Frame Gen: the ", i ? "right" : "left", " eye's resources are not valid (view or descriptor sets missing", g_failed ? ", the generator failed" : "",
            "): repeated, not generated"));
        reason = i ? "the right eye's resources are not valid" : "the left eye's resources are not valid";
        return false;
      }
    }

    if (!eyes[0].finalColour || !eyes[1].finalColour) {
      reason = "the frame's final picture (with the panels) was not copied";
      return false;
    }

    // 09/12 (fgmath0912, d3d9.vrFrameGenBakedPanelRefuse): a picture with a menu panel or a laser drawn into it (no panels-after copy that
    // frame): never warped (the menu would move as the world behind it: a trail after the close)
    if (eyes[0].overlaySet == -2 || eyes[1].overlaySet == -2) {
      g_bakedRefused++;
      reason = "a menu panel drawn into the frame's picture (no panels-after copy: SSW, the frame gen off, the copy refused)";
      return false;
    }

    if (!eyes[0].info.gameplay || !eyes[1].info.gameplay) {
      reason = "not gameplay (a menu, a load, a cut)";
      return false;
    }

    // 08/12 (fgfsr4-0812, d3d9.vrFrameGenTemporalLens): eyes the temporal upscaler drew are read through their own lenses; an eye it should
    // have drawn but did not (FSR 1 for that frame: its picture is the whole widened drawing) is refused, never mapped wrongly
    const bool tlOn = g_temporalLens.load(std::memory_order_relaxed);
    const bool tlUse = tlOn && eyes[0].info.lensSet && eyes[1].info.lensSet;
    float tlJit[2][2] = { };   // [eye][x, y] the jitter in raw depth pixels (half the render's)

    if (tlOn && (eyes[0].info.lensWanted || eyes[1].info.lensWanted) && !tlUse) {
      std::lock_guard<std::mutex> tl(g_tlMutex);
      g_tl.noLens++;
      reason = "the temporal upscaler did not draw this frame's eyes (their lenses unknown; d3d9.vrFrameGenTemporalLens)";
      return false;
    }

    for (uint32_t i = 0; i < 2 && tlUse; i++) {
      const float* L = eyes[i].info.lens;
      const float* f = eyes[i].info.camera.frustum;
      const float wT = L[1] - L[0], hT = L[2] - L[3];
      const float W = float(g_work[i].depthRaw.width), H = float(g_work[i].depthRaw.height), Wr = float(g_work[i].depthCopy.width);
      bool ok = wT > 1e-4f && hT > 1e-4f && std::abs((f[1] - f[0]) - wT) <= 1e-3f * wT && std::abs((f[2] - f[3]) - hT) <= 1e-3f * hT;
      tlJit[i][0] = ok ? (f[0] - L[0]) / wT * W : 0.0f;
      tlJit[i][1] = ok ? -(f[2] - L[2]) / hT * H : 0.0f;
      const double jitRender = std::max(std::abs(tlJit[i][0]), std::abs(tlJit[i][1])) * double(Wr) / double(std::max(W, 1.0f));
      ok = ok && jitRender <= 1.0;   // (FSR's jitter is within half a pixel of the drawing)

      if (!ok) {
        std::lock_guard<std::mutex> tl(g_tlMutex);
        g_tl.bad++;
        static uint32_t told = 0;
        if (told++ < 5)
          Logger::warn(str::format("VR: Frame Gen + temporal upscaler (d3d9.vrFrameGenTemporalLens): eye ", i, " drawn with the frustum ", f[0], " ", f[1], " ", f[2], " ", f[3],
            ", not its lens ", L[0], " ", L[1], " ", L[2], " ", L[3], " moved by a jitter (", jitRender, " px): refused"));
        reason = "the drawn frustum is not the upscaler's lens moved by its jitter (d3d9.vrFrameGenTemporalLens)";
        return false;
      }

      std::lock_guard<std::mutex> tl(g_tlMutex);
      g_tl.jitMost = std::max(g_tl.jitMost, jitRender);
      g_tl.jitSum += jitRender;
      g_tl.jitN++;
    }

    // 08/12 (fgpanel0812, d3d9.vrFrameGenPanelsAfter): the frame's colour is the eyes before our panels: they are composed again from its
    // overlay set (gone or not viewable: refused, never a pair without the HUD)
    VrComposeOverlay overlay;
    VkImageView ovView[2][2] = { };   // [eye][head, other]
    const bool overlayOn = eyes[0].overlaySet >= 0 && eyes[0].overlaySet == eyes[1].overlaySet;

    if (eyes[0].overlaySet >= 0 || eyes[1].overlaySet >= 0) {
      bool ok = overlayOn && vrComposeOverlayGet(eyes[0].overlaySet, overlay);

      for (uint32_t i = 0; i < 2 && ok; i++) {
        if (overlay.head[i])  ok = (ovView[i][0] = overlayView(overlay.head[i], overlay.format)) != VK_NULL_HANDLE;
        if (overlay.other[i] && ok) ok = (ovView[i][1] = overlayView(overlay.other[i], overlay.format)) != VK_NULL_HANDLE;
      }

      if (!ok) {
        g_paMissing++;
        reason = "panels after: the frame's overlay set is gone or not viewable (d3d9.vrFrameGenPanelsAfter)";
        return false;
      }
    }

    if (req.targetWidth != g_work[0].out.width || req.targetHeight != g_work[0].out.height) {
      reason = "the swapchain's size is not the eye's";
      return false;
    }

    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    double ageMs = double(now.QuadPart - eyes[0].when.QuadPart) * 1000.0 / double(freq.QuadPart);
    double dt = double(req.dtNs) * 1e-9;

    // 02/12 (X2: the game's 20-70 ms stalls while driving): generated through a stall up to 100 ms after the shown frame (was 50)
    // 06/12 round 4 (log 060335: 96 of these, one reason for three cases): which one; d3d9.vrFrameGenBackStep (False): a frame drawn for up to
    // 30 ms LATER than the new display time (a real frame shown a slot early) is stepped back instead of repeated
    if (ageMs > 150.0 || dt > 0.1 || dt < (g_backStep ? -0.03 : 0.0) || (!g_backStep && dt <= 0.0)) {
      reason = ageMs > 150.0 ? "the finished frame is too old for the new display time (captured over 150 ms ago)"
             : dt <= 0.0 ? "the finished frame was drawn for a later time than the new display time"
             : "the finished frame is too old for the new display time (over 100 ms before it)";
      return false;
    }

    // The game camera's own motion (walking, the stick's turn, a car, an aircraft): its speed and turn rate over the last two frames
    VrVector3 velocity = { };
    float yawRate = 0.0f;
    // 02/12: in a car (first person) or an aircraft the whole turn of the base camera (its pitch and roll too), as an axis and a rate
    VrFgSituation sitNow = eyes[0].info.situation;
    // 09/12 (fgmath0912, d3d9.vrFrameGenFillMotion; the fill mode only): MODWVR's 0x10897d90: the player's move and heading turn over the last
    // frame carried on by the elapsed ratio (capped 4.0, 0x10aa2bf0), and only while the move is under 64 units (0x10aa93f0) and the turn
    // under 0.15 rad (0x10aa29cc); otherwise the head's motion alone. Never a refusal for a jump, a snap turn or a gap; no whole turn, no
    // 3-interval vehicle smoothing (his: the last frame's heading only)
    const bool mwMotion = req.modwvrMotion;
    double mwPer = 0.0;   // (the interval the move was made over, s; 0 = the head alone)
    bool mwWouldRefuse = false;
    bool wholeTurn = !mwMotion && g_vehicleTurn && (sitNow == VrFgSituation::Aircraft || sitNow == VrFgSituation::Car1st);
    VrVector3 turnAxis = { 0.0f, 0.0f, 1.0f };
    float turnRate = 0.0f;   // rad/s about turnAxis

    double tbPer = 0.0, tbAlt = 0.0;   // 08/12 (fgveicmont0812): the time the speed was divided by, the other base's (s)

    if (g_base[0].valid && g_base[1].valid) {
      double span = double(g_base[1].when.QuadPart - g_base[0].when.QuadPart) / double(freq.QuadPart);
      VrVector3 moved = g_base[1].position - g_base[0].position;
      float turned = wrapAngle(g_base[1].yaw - g_base[0].yaw);

      if (mwMotion) {
        // (MODWVR 0x10897d90: the camera's own move used only under 64 units and 0.15 rad; the head's motion always)
        float movedM = vrLength(moved) / UnitsPerMetre;
        mwWouldRefuse = span > 0.2 || movedM > 1.5f || std::abs(turned) > 0.35f;
        double per = span;
        float step = g_base[1].step;

        if (g_gameStep && sitNow == VrFgSituation::OnFoot && step > 0.004f && step < 0.2f)
          per = step;

        if (vrLength(moved) < 64.0f && std::abs(turned) < 0.15f && per > 1e-4) {
          mwPer = per;
          velocity = moved * float(1.0 / per);
          yawRate = float(turned / per);
          tbPer = per;
        }
      } else {
      // (the rules before, unchanged; the block closed after the whole turn below)
      if (span > 0.2 || span <= 1e-4) {
        reason = "the last two frames are too far apart (a pause, a load)";
        return false;
      }

      // 02/12 (log 5adb: 'the camera jumped' about once a second piloting the Vertibird): fast, a frame's move is only a jump when it is far
      // more than the frame before's (a plane at 75 m/s and 20 ms frames moves 1.5 m a frame)
      float movedM = vrLength(moved) / UnitsPerMetre;
      float jumpAt = 1.5f;

      if (g_fastJump)
        jumpAt = std::max(1.5f, 2.5f * g_base[0].moved / UnitsPerMetre + 0.3f);

      if (movedM > jumpAt) {
        g_motion.jumpsRefused++;
        g_motion.jumpRefusedMost = std::max(g_motion.jumpRefusedMost, movedM);
        reason = "the camera jumped (a teleport, a cut, a cell load)";
        return false;
      }

      if (movedM > 1.5f) {
        g_motion.jumpsLetThrough++;
        g_motion.jumpMost = std::max(g_motion.jumpMost, movedM);
      }

      if (std::abs(turned) > 0.35f) {
        reason = "the camera turned in a step (a snap turn)";
        return false;
      }

      // 02/12: the movement was made with the game's own step of that frame (whole milliseconds), not the time between our captures
      double per = span;
      float step = g_base[1].step;

      // 02/12 (user: 'worse turning while driving'; log 0e50: the game's step 10 % off our capture spacing in the car, 3 % on foot): our
      // cars and aircraft are moved by FNVVR's own frame time, not the game's step: there the capture spacing as before
      if (g_gameStep && sitNow == VrFgSituation::OnFoot && step > 0.004f && step < 0.2f) {
        per = step;
        g_motion.byStep++;
        g_motion.stepSpanOff += std::abs(double(step) - span) / span;
      } else {
        g_motion.bySpan++;
      }

      velocity = moved * float(1.0 / per);
      yawRate  = float(turned / per);
      tbPer = per;   // 08/12 (fgveicmont0812)
      tbAlt = per == span ? (step > 0.004f && step < 0.2f ? double(step) : 0.0) : span;

      // the whole turn from the frame before to the last one: D = B1 * B0^T (world axes), as an axis and an angle
      {
        const M3 B0 = columns(g_base[0].right, g_base[0].forward, g_base[0].up);
        const M3 B1 = columns(g_base[1].right, g_base[1].forward, g_base[1].up);
        const M3 D  = mul(B1, transpose(B0));
        float c = std::clamp((D.m[0][0] + D.m[1][1] + D.m[2][2] - 1.0f) * 0.5f, -1.0f, 1.0f);
        float angle = std::acos(c);
        VrVector3 axis = { D.m[2][1] - D.m[1][2], D.m[0][2] - D.m[2][0], D.m[1][0] - D.m[0][1] };
        float len = vrLength(axis);

        if (angle > 1e-5f && len > 1e-6f && angle < 0.35f) {
          axis = axis * (1.0f / len);
          float rate = float(angle / per);
          float tilt = rate * std::sqrt(std::max(0.0f, 1.0f - axis.z * axis.z));
          g_motion.turnMost = std::max(g_motion.turnMost, rate * 57.29578f);
          g_motion.tiltMost = std::max(g_motion.tiltMost, tilt * 57.29578f);

          if (wholeTurn) {
            turnAxis = axis;
            turnRate = rate;
          }
        }
      }
      }   // (09/12 fgmath0912: the end of the rules before, !mwMotion)
    }

    // 02/12 (d3d9.vrFrameGenVehicleSmooth): in a vehicle the speed and the turn over the last 3 intervals (4 frames), not the last one alone
    if (!mwMotion && g_vehicleSmooth && sitNow != VrFgSituation::OnFoot && g_hist[0].valid && g_hist[3].valid) {
      double spanAll = double(g_hist[3].when.QuadPart - g_hist[0].when.QuadPart) / double(freq.QuadPart);
      VrVector3 movedAll = g_hist[3].position - g_hist[0].position;

      if (spanAll > 1e-3 && spanAll < 0.3 && vrLength(movedAll) < 6.0f * UnitsPerMetre) {
        float twoFrame = (wholeTurn ? turnRate : std::abs(yawRate)) * 57.29578f;
        velocity = movedAll * float(1.0 / spanAll);
        float turnedAll = wrapAngle(g_hist[3].yaw - g_hist[0].yaw);
        // 08/12 (fgveicmont0812): the game's steps of the same 3 intervals; each interval's speed by either base
        {
          tbPer = spanAll;
          tbAlt = 0.0;
          double steps = 0.0, vSpan[3], vStep[3];
          bool all = true;
          for (int h = 1; h < 4; h++) {
            const double st = g_hist[h].step, sp = double(g_hist[h].when.QuadPart - g_hist[h - 1].when.QuadPart) / double(freq.QuadPart);
            const double mv = double(vrLength(g_hist[h].position - g_hist[h - 1].position)) / UnitsPerMetre;
            if (!(st > 0.004 && st < 0.2 && sp > 1e-4 && sp < 0.2)) { all = false; break; }
            steps += st;
            vSpan[h - 1] = mv / sp;
            vStep[h - 1] = mv / st;
          }
          if (all) {
            tbAlt = steps;
            auto cv = [](const double* v) {
              const double m = (v[0] + v[1] + v[2]) / 3.0;
              const double q = ((v[0] - m) * (v[0] - m) + (v[1] - m) * (v[1] - m) + (v[2] - m) * (v[2] - m)) / 3.0;
              return m > 1e-6 ? std::sqrt(q) / m : 0.0;
            };
            if ((vSpan[0] + vSpan[1] + vSpan[2]) / 3.0 > 2.0) {
              TbSums& t = g_tb[1];
              t.cvN++;
              t.cvSpan += cv(vSpan);
              t.cvStep += cv(vStep);
              t.offSum += std::fabs(steps - spanAll) / spanAll;
            }
          }
        }
        yawRate = float(turnedAll / spanAll);

        if (wholeTurn) {
          const M3 B0 = columns(g_hist[0].right, g_hist[0].forward, g_hist[0].up);
          const M3 B1 = columns(g_hist[3].right, g_hist[3].forward, g_hist[3].up);
          const M3 D  = mul(B1, transpose(B0));
          float c = std::clamp((D.m[0][0] + D.m[1][1] + D.m[2][2] - 1.0f) * 0.5f, -1.0f, 1.0f);
          float angle = std::acos(c);
          VrVector3 axis = { D.m[2][1] - D.m[1][2], D.m[0][2] - D.m[2][0], D.m[1][0] - D.m[0][1] };
          float len = vrLength(axis);

          if (angle > 1e-5f && len > 1e-6f && angle < 1.0f) {
            turnAxis = axis * (1.0f / len);
            turnRate = float(angle / spanAll);
          } else {
            turnRate = 0.0f;
          }
        }

        float smooth = (wholeTurn ? turnRate : std::abs(yawRate)) * 57.29578f;
        g_motion.smoothed++;
        g_motion.twoFrameTurnSq += double(twoFrame) * twoFrame;
        g_motion.smoothTurnSq   += double(smooth) * smooth;
        g_motion.twoFrameTurnMost = std::max(g_motion.twoFrameTurnMost, twoFrame);
        g_motion.smoothTurnMost   = std::max(g_motion.smoothTurnMost, smooth);
      }
    }

    g_motion.pairs++;
    g_motion.speedMost = std::max(g_motion.speedMost, vrLength(velocity) / UnitsPerMetre);

    if (wholeTurn)
      g_motion.fullTurn++;

    g_stats.situation = eyes[0].info.situation;
    g_stats.speed     = vrLength(velocity) / UnitsPerMetre;
    g_stats.yawRate   = yawRate * 57.29578f;

    // 07/12 (fgveic0712; the 1946 log: in a vehicle's third person 'car 3rd person' / 'aircraft' pairs at 6-20 m/s turning up to 89 deg/s, and
    // the vehicle in front of the camera had no cylinder of its own (Car3rd 0 m; the aircraft's 2 m round the eye, 15 m behind the helicopter):
    // its pixels were carried as the still world, left behind by the camera's move each generated frame and put back by the next real one):
    // its own motion, its point over the last 3 intervals (else the last one)
    bool followOn = false;
    VrVector3 followVel = { };
    float followYawRate = 0.0f;

    if (eyes[0].info.follow) {
      const int from = g_followHist[0].valid && g_followHist[3].valid ? 0 : g_followHist[2].valid && g_followHist[3].valid ? 2 : -1;

      if (from >= 0) {
        const double span = double(g_followHist[3].when.QuadPart - g_followHist[from].when.QuadPart) / double(freq.QuadPart);
        const VrVector3 moved = g_followHist[3].position - g_followHist[from].position;

        if (span > 1e-3 && span < 0.3 && vrLength(moved) < 6.0f * UnitsPerMetre) {
          followVel = moved * float(1.0 / span);
          followYawRate = float(wrapAngle(g_followHist[3].yaw - g_followHist[from].yaw) / span);

          if (std::abs(followYawRate) > 6.0f)
            followYawRate = 0.0f;   // (over 340 deg/s: a cut, not a turn)

          followOn = g_follow.load(std::memory_order_relaxed);
          // the measure, on or off: the vehicle's own move in this pair (what the still world's carry left it off by), at its distance
          const VrGameCameraState& c0cam = eyes[0].info.camera;
          const VrVector3 eye0 = { c0cam.translation[0], c0cam.translation[1], c0cam.translation[2] };
          const double distM = std::max(1.0, double(vrLength(eyes[0].info.followSeat.position - eye0)) / UnitsPerMetre);
          const double shiftM = double(vrLength(followVel)) * dt / UnitsPerMetre;
          const double turnM  = std::abs(double(followYawRate) * dt) * double(eyes[0].info.followRadius) * 0.5;   // (half its radius off the pivot)
          const double px = std::atan2(shiftM + turnM, distM) * 57.29578 * g_pxPerDeg;
          g_followPairs++;
          if (followOn) g_followOnPairs++;
          g_followCmSum += shiftM * 100.0;
          g_followCmMost = std::max(g_followCmMost, shiftM * 100.0);
          g_followPxSum += px;
          g_followPxMost = std::max(g_followPxMost, px);
        }
      }
    }

    // the GPU time of the last pair
    if (g_queries && g_queriesPending && fgvk.GetFenceStatus(g_device, g_renderFence) == VK_SUCCESS) {
      uint64_t stamps[2] = { };

      if (fgvk.GetQueryPoolResults(g_device, g_queries, 0, 2, sizeof(stamps), stamps, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
        g_stats.gpuMs = double(stamps[1] - stamps[0]) * double(g_timestampNs) * 1e-6;

      // 02/12: the parts (both eyes summed)
      uint64_t all[13] = { };

      if (fgvk.GetQueryPoolResults(g_device, g_queries, 0, 13, sizeof(all), all, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        auto ms = [] (uint64_t a, uint64_t b) { return b > a ? double(b - a) * double(g_timestampNs) * 1e-6 : 0.0; };
        double part[6] = { ms(all[0], all[2]) };

        for (uint32_t i = 0; i < 2; i++) {
          uint64_t before = i ? all[3 + 4] : all[2];
          const uint64_t* s = &all[3 + i * 5];
          part[1] += ms(before, s[0]);
          part[2] += ms(s[0], s[1]);
          part[3] += ms(s[1], s[2]);
          part[4] += ms(s[2], s[3]);
          part[5] += ms(s[3], s[4]);
        }

        for (uint32_t k = 0; k < 6; k++)
          g_stats.partMs[k] = part[k];

        g_stats.partsFrom++;

        // 08/12 (fullgrid0812): into the 'VR: Stats fgmarks' window
        const double allMs = all[1] > all[0] ? double(all[1] - all[0]) * double(g_timestampNs) * 1e-6 : 0.0;

        if (allMs > 0.0 && allMs < 100.0) {
          g_mk.gpuN++;
          g_mk.gpuSum += allMs;
          g_mk.gpuMost = std::max(g_mk.gpuMost, allMs);

          for (uint32_t k = 0; k < 6; k++)
            g_mk.partSum[k] += part[k];
        }
      }

      g_queriesPending = false;
    }

    // 02/12: the last pair still on the GPU (queued behind the game's frame): skipped, never waited for (the fill thread must not miss slots)
    if (fgvk.GetFenceStatus(g_device, g_renderFence) != VK_SUCCESS) {
      reason = "the last generated pair is still on the GPU";
      return false;
    }

    // 09/12 (fgmath0912, d3d9.vrFrameGenFillMotion): the camera's own move carried by the elapsed ratio, capped at 4 intervals (0x10aa2bf0)
    double dtMove = dt;

    if (mwMotion) {
      g_mwmPairs++;

      if (mwWouldRefuse)
        g_mwmWasRefused++;

      if (mwPer <= 0.0) {
        g_mwmHeadOnly++;
      } else if (dt > 4.0 * mwPer) {
        dtMove = 4.0 * mwPer;
        g_mwmCapped++;
      }
    }

    // OpenXR view space (x right, y up, z back) -> his camera space (x right, y forward, z up): (x, -z, y)
    const M3 P = { { { 1, 0, 0 }, { 0, 0, -1 }, { 0, 1, 0 } } };
    const M3 Pt = transpose(P);
    const float angle = yawRate * float(dtMove);
    const float ca = std::cos(angle), sa = std::sin(angle);
    // 02/12: in a vehicle the whole turn carried on (Rodrigues: v cos a + (k x v) sin a + k (k.v)(1 - cos a)), else the heading's as before
    const float wa = turnRate * float(dt);
    const float wc = std::cos(wa), ws = std::sin(wa);
    const VrVector3 k = turnAxis;
    // (the game's heading: forward (sin h, cos h); a turn of +a about the vertical)
    auto turnAbout = [&] (const VrVector3& v) {
      if (wholeTurn) {
        VrVector3 kxv = { k.y * v.z - k.z * v.y, k.z * v.x - k.x * v.z, k.x * v.y - k.y * v.x };
        float kv = vrDot(k, v);
        return v * wc + kxv * ws + k * (kv * (1.0f - wc));
      }
      return VrVector3 { v.x * ca + v.y * sa, -v.x * sa + v.y * ca, v.z };
    };
    // (01/12 X2: the pivot is the frame's own base camera, not the newest capture's)
    const VrVector3 baseAt = eyes[0].info.base.position;
    const VrVector3 shift = velocity * float(dtMove);
    VrFgSituation situation = eyes[0].info.situation;

    // 07/12 (fgveic0712): this pair's game camera (its base carried on), for 'VR: Stats fg_motion'; the eye's pixels a degree
    {
      const VrVector3 fwd = turnAbout(eyes[0].info.base.forward);
      g_lastGenCam.valid    = true;
      g_lastGenCam.position = baseAt + shift;
      g_lastGenCam.yaw      = std::atan2(fwd.x, fwd.y);
      g_lastGenCam.bucket   = uint32_t(situation) & 3;
      g_lastGenCam.cam      = double(eyes[0].when.QuadPart) / double(freq.QuadPart) + dt;   // (07/12 fgveic0712b)
      g_lastGenCam.dtMs     = dt * 1000.0;
      const double span = std::tan(double(req.newViews[0].fov[1])) - std::tan(double(req.newViews[0].fov[0]));

      if (span > 1e-3 && req.targetWidth)
        g_pxPerDeg = double(req.targetWidth) / span / 57.29578;   // (at the picture's centre)
    }

    // 08/12 (fgmath0812): this pair's prediction, kept for 'VR: Stats fg_err' once it is submitted (below)
    ErrRec errRec;
    errRec.valid   = req.displayNs > 0 && req.fromNs > 0;
    errRec.frame   = eyes[0].frame;
    errRec.phase   = req.phase;
    errRec.bucket  = uint32_t(situation) & 3;
    errRec.fromNs  = req.fromNs;
    errRec.atNs    = req.displayNs;
    errRec.srcPos  = baseAt;
    errRec.srcR    = eyes[0].info.base.right;
    errRec.srcF    = eyes[0].info.base.forward;
    errRec.srcU    = eyes[0].info.base.up;
    errRec.predPos = baseAt + shift;
    errRec.altValid = tbPer > 1e-4 && tbAlt > 1e-4 && tbAlt < 0.6;   // 08/12 (fgveicmont0812)
    errRec.altPos  = errRec.altValid ? baseAt + shift * float(tbPer / tbAlt) : baseAt;
    errRec.predR   = turnAbout(eyes[0].info.base.right);
    errRec.predF   = turnAbout(eyes[0].info.base.forward);
    errRec.predU   = turnAbout(eyes[0].info.base.up);

    // 08/12 (fgmarks0812, d3d9.vrFrameGenObjectMotion): the eyes whose own motion is given to csKey this run (on foot, not following a vehicle)
    bool velUse[2] = { false, false };
    g_mk.pairs++;

    if (situation == VrFgSituation::OnFoot && !followOn) {
      g_mk.foot++;

      for (uint32_t i = 0; i < 2 && g_objMotion.load(std::memory_order_relaxed) && g_pipeVel; i++) {
        Eye& e = eyes[i];
        Eye& w = g_work[i];

        if (!e.velValid || !e.velSrc || e.velSrcLayout == VK_IMAGE_LAYOUT_UNDEFINED)
          g_mk.noCopy++;
        else if (!e.prevValid || (tlUse && !e.prevLensSet) || !(e.prevSpan > 0.002 && e.prevSpan < 0.2))
          g_mk.noPrev++;
        else if (e.velD3dDesc.Width != w.depthCopy.width || e.velD3dDesc.Height != w.depthCopy.height)
          g_mk.sizeOff++;
        else if (w.depthCopy.samples != VK_SAMPLE_COUNT_1_BIT && !g_pipeVelMs)   // 10/12 (npcfg1012): csVel reads the MSAA depth
          g_mk.msDepth++;
        else if (!prepareVel(w, e.velSrcFormat))
          g_mk.madeFailed++;
        else
          velUse[i] = true;
      }
    }

    for (uint32_t i = 0; i < 2; i++) {
      Eye& e = eyes[i];
      Eye& w = g_work[i];
      const VrGameCameraState& cam = e.info.camera;
      VrVector3 right, forward, up;
      axesOf(cam, right, forward, up);
      const VrVector3 o0 = { cam.translation[0], cam.translation[1], cam.translation[2] };
      const M3 F0 = columns(right, forward, up);

      // The headset's own motion between the two views (the runtime's), in the eye's own axes
      const M3 R0 = fromQuat(req.oldViews[i].orientation), R1 = fromQuat(req.newViews[i].orientation);
      const M3 Rl = mul(transpose(R0), R1);
      const VrVector3 dp = { req.newViews[i].position[0] - req.oldViews[i].position[0], req.newViews[i].position[1] - req.oldViews[i].position[1],
                             req.newViews[i].position[2] - req.oldViews[i].position[2] };
      const VrVector3 tl = apply(transpose(R0), dp);
      const M3 Rm = mul(mul(P, Rl), Pt);
      const VrVector3 tm = apply(P, tl) * UnitsPerMetre;

      // Head only (what rides with the camera: the cabin, our own body) and the whole camera (the world)
      const M3 Fh = mul(F0, Rm);
      const VrVector3 oh = o0 + apply(F0, tm);
      const VrVector3 c0 = turnAbout(VrVector3 { Fh.m[0][0], Fh.m[1][0], Fh.m[2][0] });
      const VrVector3 c1 = turnAbout(VrVector3 { Fh.m[0][1], Fh.m[1][1], Fh.m[2][1] });
      const VrVector3 c2 = turnAbout(VrVector3 { Fh.m[0][2], Fh.m[1][2], Fh.m[2][2] });
      const M3 F1 = columns(c0, c1, c2);
      const VrVector3 o1 = baseAt + turnAbout(oh - baseAt) + shift;

      auto rows = [&] (const M3& Fn, const VrVector3& on, float g[3][4]) {
        const M3 A = mul(transpose(Fn), F0);
        const VrVector3 t = apply(transpose(Fn), o0 - on);
        for (int r = 0; r < 3; r++) {
          g[r][0] = A.m[r][0]; g[r][1] = A.m[r][1]; g[r][2] = A.m[r][2];
          g[r][3] = r == 0 ? t.x : r == 1 ? t.y : t.z;
        }
      };

      GBlock gb = { };
      set4(gb.fr, cam.frustum[0], cam.frustum[1], cam.frustum[2], cam.frustum[3]);
      std::memcpy(gb.pfr, gb.fr, sizeof(gb.fr));
      set4(gb.gfr, std::tan(req.newViews[i].fov[0]), std::tan(req.newViews[i].fov[1]), std::tan(req.newViews[i].fov[2]), std::tan(req.newViews[i].fov[3]));
      set4(gb.jnf, 0.0f, 0.0f, cam.frustum[4], cam.frustum[5]);
      set4(gb.slice, 0.0f, 0.0f, 0.0f, 1.0f);   // no near-draw slice; the raw depth is F32 (csDepth)
      float g[3][4], b[3][4];
      rows(F1, o1, g);
      rows(Fh, oh, b);
      std::memcpy(gb.g0, g[0], 16); std::memcpy(gb.g1, g[1], 16); std::memcpy(gb.g2, g[2], 16);
      set4(gb.r0, 1, 0, 0, 0); set4(gb.r1, 0, 1, 0, 0); set4(gb.r2, 0, 0, 1, 0);
      std::memcpy(gb.h0, g, sizeof(g));
      std::memcpy(gb.h1, g, sizeof(g));
      std::memcpy(gb.bm, b, sizeof(b));
      // (the hands' capsules off: A.w 0)
      // 08/12 (fgmodwvr0812, d3d9.vrFrameGenHandCapsules; MODWVR's h0/h1 'this camera -> the generated camera, moved with its controller'
      // and capA/capB): on foot (not in a followed third-person view) each hand's capsule (12 cm behind the grip to 55 cm ahead along the
      // aim, 13 cm round: our vr_fsr2 item B's) moves with its controller: a point p of this camera (game units) -> the eye (m) -> stage
      // -> the controller's motion D = Rg Rc^T (x - pc) + pg -> back into this camera's axes, then the body's matrix (head only, 'bm')
      if (req.hands[0] || req.hands[1]) {
        const bool capOk = situation == VrFgSituation::OnFoot && !followOn;

        if (i == 0)
          (capOk ? g_capPairs : g_capRefused)++;

        // 08/12 (fgmarks0812, d3d9.vrFrameGenCapsulesModwvr): MODWVR's sizes (0x105fa230: A = hand - dir * scale * 0.30 [0x10aa2a08], B = hand +
        // dir * scale * (right 1.0 / left 0.22 [0x10aa29ec]), radius scale * (right 0.16 [0x10c4d840] / left 0.14 [0x10aa29c8])); h 1 = right
        const bool capLong = g_capModwvr.load(std::memory_order_relaxed);

        if (i == 0 && capOk)
          (capLong ? g_mk.capLong : g_mk.capShort)++;

        for (uint32_t h = 0; h < 2 && capOk; h++) {
          if (!req.hands[h])
            continue;

          const VrVector3 p0 = { req.oldViews[i].position[0], req.oldViews[i].position[1], req.oldViews[i].position[2] };
          const VrVector3 pc = { req.oldGrip[h].position[0], req.oldGrip[h].position[1], req.oldGrip[h].position[2] };
          const VrVector3 pg = { req.newGrip[h].position[0], req.newGrip[h].position[1], req.newGrip[h].position[2] };
          const M3 Rc = fromQuat(req.oldGrip[h].orientation), Rg = fromQuat(req.newGrip[h].orientation);
          const M3 Dr = mul(Rg, transpose(Rc));
          const VrVector3 Dt = pg - apply(Dr, pc);
          const M3 toEye = mul(P, transpose(R0));   // stage (m, about p0) -> this camera's axes
          const M3 Tl = mul(mul(toEye, mul(Dr, R0)), Pt);
          const VrVector3 Tt = apply(toEye, apply(Dr, p0) + Dt - p0) * UnitsPerMetre;
          const M3 Ab = { { { b[0][0], b[0][1], b[0][2] }, { b[1][0], b[1][1], b[1][2] }, { b[2][0], b[2][1], b[2][2] } } };
          const M3 Hl = mul(Ab, Tl);
          const VrVector3 Ht = apply(Ab, Tt) + VrVector3 { b[0][3], b[1][3], b[2][3] };
          float (*hm)[4] = h == 0 ? gb.h0 : gb.h1;

          for (int r = 0; r < 3; r++) {
            hm[r][0] = Hl.m[r][0]; hm[r][1] = Hl.m[r][1]; hm[r][2] = Hl.m[r][2];
            hm[r][3] = r == 0 ? Ht.x : r == 1 ? Ht.y : Ht.z;
          }

          const VrVector3 f = apply(fromQuat(req.oldAim[h].orientation), VrVector3 { 0.0f, 0.0f, -1.0f });
          const float capBack  = capLong ? 0.30f : 0.12f;
          const float capAhead = capLong ? (h == 1 ? 1.0f : 0.22f) : 0.55f;
          const float capRad   = capLong ? (h == 1 ? 0.16f : 0.14f) : 0.13f;
          const VrVector3 A = apply(toEye, pc - f * capBack - p0) * UnitsPerMetre;
          const VrVector3 B = apply(toEye, pc + f * capAhead - p0) * UnitsPerMetre;
          set4(h == 0 ? gb.capA0 : gb.capA1, A.x, A.y, A.z, capRad * UnitsPerMetre);
          set4(h == 0 ? gb.capB0 : gb.capB1, B.x, B.y, B.z, 0.0f);

          if (i == 0) {
            const VrVector3 mv = pg - pc;
            const double cm = std::sqrt(double(mv.x * mv.x + mv.y * mv.y + mv.z * mv.z)) * 100.0;
            const double tr = std::clamp((double(Dr.m[0][0] + Dr.m[1][1] + Dr.m[2][2]) - 1.0) * 0.5, -1.0, 1.0);
            const double deg = std::acos(tr) * 57.29578;
            std::lock_guard<std::mutex> cl(g_capMutex);
            g_capHands++;
            g_capCm += cm;
            g_capCmMost = std::max(g_capCmMost, cm);
            g_capDeg += deg;
            g_capDegMost = std::max(g_capDegMost, deg);
          }
        }
      }
      // What rides with the camera, a cylinder round the eye along the world's up (radius, from below the eye, to above it; m):
      // on foot the arms and the gun, in a car or an aircraft its cabin
      float radius = 0.0f, below = 0.0f, above = 0.0f;

      switch (situation) {
        case VrFgSituation::OnFoot:   radius = 0.7f; below = 1.0f; above = 0.3f; break;
        case VrFgSituation::Car1st:   radius = 1.5f; below = 1.4f; above = 0.8f; break;
        case VrFgSituation::Aircraft: radius = 2.0f; below = 1.8f; above = 1.0f; break;
        default: break;
      }

      const VrVector3 upLocal = apply(transpose(F0), VrVector3 { 0.0f, 0.0f, 1.0f });
      const VrVector3 bodyC = upLocal * ((radius - below) * UnitsPerMetre);
      set4(gb.bodyC, bodyC.x, bodyC.y, bodyC.z, radius * UnitsPerMetre);
      set4(gb.bodyU, upLocal.x, upLocal.y, upLocal.z, (below - radius + above) * UnitsPerMetre);

      // 07/12 (fgveic0712, d3d9.vrFrameGenFollowVehicle): in a third-person view the cylinder is round the followed vehicle (not the eye)
      // and its pixels move as the vehicle does: the generated camera taken back by the vehicle's own turn (about its point, world up) and
      // move over dt (Rv^T (o1 - S - v dt) + S, axes Rv^T F1), so a point on it lands where the vehicle carried it
      if (followOn) {
        const float sc = std::clamp(g_followScale.load(std::memory_order_relaxed), 0.25f, 3.0f);
        const float fr = eyes[0].info.followRadius * sc, fb = eyes[0].info.followBelow * sc, fu = eyes[0].info.followAbove * sc;

        if (fr > 0.0f && fb + fu > fr) {
          const float fa = followYawRate * float(dt);
          const float fca = std::cos(fa), fsa = std::sin(fa);
          auto back = [&] (const VrVector3& v) { return VrVector3 { v.x * fca - v.y * fsa, v.x * fsa + v.y * fca, v.z }; };
          const VrVector3 S = eyes[0].info.followSeat.position;
          const M3 F1v = columns(back(c0), back(c1), back(c2));
          const VrVector3 o1v = S + back(o1 - S - followVel * float(dt));
          float v[3][4];
          rows(F1v, o1v, v);
          std::memcpy(gb.bm, v, sizeof(v));
          const VrVector3 centre = S - VrVector3 { 0.0f, 0.0f, (fb - fr) * UnitsPerMetre };   // (bottom + radius: the shader's cylinder)
          const VrVector3 cl = apply(transpose(F0), centre - o0);
          set4(gb.bodyC, cl.x, cl.y, cl.z, fr * UnitsPerMetre);
          set4(gb.bodyU, upLocal.x, upLocal.y, upLocal.z, (fb + fu - fr) * UnitsPerMetre);
        }
      }
      const float W = float(w.depthRaw.width), H = float(w.depthRaw.height), OW = float(e.colour.width), OH = float(e.colour.height);
      set4(gb.size, W, H, 0.0f, 0.0f);
      set4(gb.crop, 0.0f, 0.0f, W, H);
      set4(gb.ocrop, 0.0f, 0.0f, OW, OH);
      // (his 0.5 of a game frame for own motion; the uncovered search's reach in grid px: 08/12 fullgrid0812 his 48 drawn px on the full grid
      //  (0x14000a9a0: misc.y 0x42400000), 32 half-size px (ours) on the half grid)
      set4(gb.misc, 0.5f, g_fullGrid ? 48.0f : 32.0f, OW, OH);
      set4(gb.gcrop, 0.0f, 0.0f, W, H);
      float tlCrop[4] = { 0.0f, 0.0f, W, H };

      // 08/12 (fgfsr4-0812, d3d9.vrFrameGenTemporalLens; MODWVR's fr / jnf / crop / ocrop / gcrop): the depth through the drawing's lens without
      // its jitter (a sample at s = id + 0.5 + jitter), the crop = the picture's columns in the depth (raw px), the picture = that crop at the
      // output size; the generated lens widened as the drawing is (the crop of the generated key = the new view's lens, moved by what the
      // picture's whole columns add to the eye's own lens), so with no motion every pixel lands where it was
      if (tlUse) {
        const float* L = e.info.lens;
        const float* C = e.info.colourLens;
        const float* E = e.info.eyeLens;
        const float wT = L[1] - L[0], hT = L[2] - L[3];
        float cx = (C[0] - L[0]) / wT * W, cw = (C[1] - C[0]) / wT * W;
        float cy = (L[2] - C[2]) / hT * H, ch = (C[2] - C[3]) / hT * H;
        cx = std::clamp(cx, 0.0f, W - 1.0f); cy = std::clamp(cy, 0.0f, H - 1.0f);
        cw = std::clamp(cw, 1.0f, W - cx);   ch = std::clamp(ch, 1.0f, H - cy);
        const float nL = std::tan(req.newViews[i].fov[0]), nR = std::tan(req.newViews[i].fov[1]);
        const float nT = std::tan(req.newViews[i].fov[2]), nB = std::tan(req.newViews[i].fov[3]);
        const float gL = nL + (C[0] - E[0]), gR = nR + (C[1] - E[1]), gT = nT + (C[2] - E[2]), gB = nB + (C[3] - E[3]);
        set4(gb.fr, L[0], L[1], L[2], L[3]);
        std::memcpy(gb.pfr, gb.fr, sizeof(gb.fr));
        set4(gb.gfr, gL - cx / cw * (gR - gL), gL + (W - cx) / cw * (gR - gL), gT + cy / ch * (gT - gB), gT - (H - cy) / ch * (gT - gB));
        set4(gb.jnf, tlJit[i][0], tlJit[i][1], cam.frustum[4], cam.frustum[5]);
        set4(gb.crop, cx, cy, cw, ch);
        set4(gb.gcrop, 0.0f, 0.0f, cw, ch);
        tlCrop[0] = cx; tlCrop[1] = cy; tlCrop[2] = cw; tlCrop[3] = ch;
        // (the check: the generated view's lens against the eye's own, in output px - the headset's lens does not change, so ~0)
        const double lensPx = std::max(std::max(std::abs(nL - E[0]), std::abs(nR - E[1])) / double(E[1] - E[0]) * OW,
                                       std::max(std::abs(nT - E[2]), std::abs(nB - E[3])) / double(E[2] - E[3]) * OH);
        std::lock_guard<std::mutex> tl(g_tlMutex);
        g_tl.lensPxMost = std::max(g_tl.lensPxMost, lensPx);

        if (i == 0) {
          std::memcpy(g_tl.crop, tlCrop, sizeof(tlCrop));
          g_tl.depthW = w.depthCopy.width; g_tl.depthH = w.depthCopy.height; g_tl.outW = e.colour.width; g_tl.outH = e.colour.height;
        }

        if (!g_tlTold) {
          g_tlTold = true;
          Logger::info(str::format("VR: Frame Gen + temporal upscaler (fgfsr4-0812, d3d9.vrFrameGenTemporalLens): the first pair: eye 0 depth ", w.depthCopy.width, "x",
            w.depthCopy.height, " (raw ", W, "x", H, ") through its unjittered lens ", L[0], " ", L[1], " ", L[2], " ", L[3], ", jitter ", tlJit[i][0], " ", tlJit[i][1],
            " raw px; the picture ", e.colour.width, "x", e.colour.height, " covers ", C[0], " ", C[1], " ", C[2], " ", C[3], " = the crop ", cx, ",", cy, " ", cw, "x", ch,
            " raw px; the eye's lens ", E[0], " ", E[1], " ", E[2], " ", E[3], ", the generated view's ", nL, " ", nR, " ", nT, " ", nB, " (", lensPx, " output px apart)"));
        }
      }

      // 08/12 (fgmarks0812, d3d9.vrFrameGenObjectMotion; MODWVR's velIn with size.zw 1, pfr = the lens one frame before, r0-r2 = this camera
      // -> the camera one frame before, misc.x = how much of a game frame to carry it on): a thing's own motion over the last game frame
      // (an NPC, your own hands, arms and gun) carried on to the generated view; slice.y 1 (ours): such a pixel is not taken by the body cylinder
      if (velUse[i]) {
        VrVector3 pr, pf, pu;
        axesOf(e.prevCam, pr, pf, pu);
        const M3 Fp = columns(pr, pf, pu);
        const VrVector3 op = { e.prevCam.translation[0], e.prevCam.translation[1], e.prevCam.translation[2] };
        float r[3][4];
        rows(Fp, op, r);
        std::memcpy(gb.r0, r[0], 16); std::memcpy(gb.r1, r[1], 16); std::memcpy(gb.r2, r[2], 16);

        if (tlUse)
          set4(gb.pfr, e.prevLens[0], e.prevLens[1], e.prevLens[2], e.prevLens[3]);
        else
          set4(gb.pfr, e.prevCam.frustum[0], e.prevCam.frustum[1], e.prevCam.frustum[2], e.prevCam.frustum[3]);

        // (09/12 fgmath0912, d3d9.vrFrameGenFillMotion: MODWVR's misc.x = the plan entry's +0x2c = the same elapsed ratio capped at 4.0,
        //  0x10897d90 -> 0x10846160 param_6; before: capped at 2)
        const double mx = std::clamp(dt / e.prevSpan, 0.0, req.modwvrMotion ? 4.0 : 2.0);
        gb.misc[0] = float(mx);
        gb.size[2] = 1.0f;
        gb.size[3] = 1.0f;
        gb.slice[1] = 1.0f;

        // 08/12 (marks1649-0812, d3d9.vrFrameGenNearDraw): the near draw = the first-person mark (csKey: slice.x 0, slice.z 1)
        if (g_nearDraw.load(std::memory_order_relaxed)) {
          gb.slice[2] = 1.0f;
          g_mk.nearEyes++;
        }
        g_mk.velEyes++;
        if (w.depthCopy.samples != VK_SAMPLE_COUNT_1_BIT)
          g_mk.velEyesMs++;   // 10/12 (npcfg1012)
        g_mk.miscSum += mx;
        g_mk.miscMost = std::max(g_mk.miscMost, mx);
        g_mk.spanMsSum += e.prevSpan * 1000.0;
      }

      std::memcpy(w.g.mapped, &gb, sizeof(gb));

      BBlock bb = { };
      set4(bb.oc, 0.0f, 0.0f, OW, OH);
      set4(bb.cr, tlCrop[0], tlCrop[1], tlCrop[2], tlCrop[3]);
      set4(bb.sz, OW, OH, float(w.out.width), float(w.out.height));
      bool bgra = req.targetFormat == VK_FORMAT_B8G8R8A8_SRGB || req.targetFormat == VK_FORMAT_B8G8R8A8_UNORM;
      // (the half mode: each picture pixel is 2x2 of the full one; the full mode 1)
      set4(bb.ord, bgra ? 1.0f : 0.0f, w.out.width == e.colour.width ? 1.0f : 2.0f, 0.0f, 0.0f);

      // 08/12 (fgpanel0812): the overlays seen from the generated view: the head's at the same place on the screen (its tangents mapped),
      // the others turned by the head's turn from the overlay's view to this one
      if (overlayOn) {
        const VrEyeView& ov = overlay.views[i];
        set4(bb.ofov, std::tan(ov.fov.angleLeft), std::tan(ov.fov.angleRight), std::tan(ov.fov.angleUp), std::tan(ov.fov.angleDown));
        set4(bb.nfov, std::tan(req.newViews[i].fov[0]), std::tan(req.newViews[i].fov[1]), std::tan(req.newViews[i].fov[2]), std::tan(req.newViews[i].fov[3]));
        const float oq[4] = { ov.pose.orientation.x, ov.pose.orientation.y, ov.pose.orientation.z, ov.pose.orientation.w };
        const M3 Mo = mul(transpose(fromQuat(oq)), fromQuat(req.newViews[i].orientation));
        set4(bb.m0, Mo.m[0][0], Mo.m[0][1], Mo.m[0][2], 0.0f);
        set4(bb.m1, Mo.m[1][0], Mo.m[1][1], Mo.m[1][2], 0.0f);
        set4(bb.m2, Mo.m[2][0], Mo.m[2][1], Mo.m[2][2], 0.0f);
        set4(bb.ovf, ovView[i][0] ? 1.0f : 0.0f, ovView[i][1] ? 1.0f : 0.0f, 0.0f, 0.0f);
      }

      std::memcpy(w.b.mapped, &bb, sizeof(bb));
    }

    fgvk.WaitForFences(g_device, 1, &g_renderFence, VK_TRUE, 2000000000ull);
    fgvk.ResetFences(g_device, 1, &g_renderFence);
    // 02/12: this set's pictures into the shared work descriptor sets (the previous run is done: its fence waited above)
    for (uint32_t i = 0; i < 2; i++)
      bindColour(g_work[i], eyes[i], ovView[i][0], ovView[i][1]);

    // 08/12 (fgmarks0812): csKey's / csDisp's velIn (t1): the eye's object motion where used, else the 1x1 of zeros (as before)
    for (uint32_t i = 0; i < 2 && g_pipeVel; i++) {
      Eye& w = g_work[i];
      const VkImageView vel = velUse[i] ? w.velHalf.view : g_vel.view;
      const VkImageView keyTex[2] = { w.depthRaw.view, vel };
      writeSet(w.setKey, &w.g, sizeof(GBlock), keyTex, 2, w.key.view, false);
      const VkImageView dispTex[3] = { w.depthRaw.view, vel, w.key.view };
      writeSet(w.setDisp, &w.g, sizeof(GBlock), dispTex, 3, w.disp.view, false);

      if (velUse[i]) {
        const VkImageView velTex[2] = { w.depthView, w.velCopy.view };
        writeSet(w.setVel, nullptr, 0, velTex, 2, w.velHalf.view, false);
      }
    }

    // 08/12 (fgmarks0812): 'VR: Stats fgmarks' every ~5 s (the sums reset)
    {
      LARGE_INTEGER mkNow, mkFreq;
      QueryPerformanceCounter(&mkNow);
      QueryPerformanceFrequency(&mkFreq);

      if (!g_mkLast.QuadPart)
        g_mkLast = mkNow;

      const double secs = double(mkNow.QuadPart - g_mkLast.QuadPart) / double(mkFreq.QuadPart);

      if (secs >= 5.0) {
        const MarkSums m = g_mk;
        g_mk = MarkSums();
        uint64_t fpMarked = 0, fpForced = 0;
        vrActorMaskTakeFirstPersonMarks(fpMarked, fpForced);   // 08/12 (marks1649-0812)
        g_mkLast = mkNow;
        Logger::info(str::format("VR: Stats fgmarks: win=", secs, " caps_modwvr=", g_capModwvr.load() ? 1 : 0, " objmv=", g_objMotion.load() && g_pipeVel ? 1 : 0,
          " pairs=", m.pairs, " foot=", m.foot, " cap_long=", m.capLong, " cap_short=", m.capShort, " vel_eyes=", m.velEyes,
          " vel_no_copy=", m.noCopy, " vel_no_prev=", m.noPrev, " vel_size_off=", m.sizeOff, " vel_ms=", m.msDepth,
          " vel_eyes_msaa=", m.velEyesMs, " objmv_fsr1=", vrActorMaskFsr1On() ? 1 : 0,   // 10/12 (npcfg1012)
          " cap_copied=", m.copied, " cap_no_mask=", m.noMask, " copy_failed=", m.copyFailed, " made_failed=", m.madeFailed,
          " misc_avg=", m.velEyes ? m.miscSum / m.velEyes : 0.0, " misc_max=", m.miscMost, " span_ms=", m.velEyes ? m.spanMsSum / m.velEyes : 0.0,
          " near_draw=", g_nearDraw.load() ? 1 : 0, " near_eyes=", m.nearEyes, " fp_marked=", fpMarked, " fp_forced=", fpForced,
          // 08/12 (fullgrid0812): the grid and the pairs' GPU time (ms a pair, both eyes; parts: depth copy + raw, clears + csKey, csDisp,
          // psGen, the blit, the copy out)
          " full_grid=", g_fullGrid ? 1 : 0, " grid_w=", g_work[0].depthRaw.width, " grid_h=", g_work[0].depthRaw.height,
          " gpu_n=", m.gpuN, " gpu_ms=", m.gpuN ? m.gpuSum / m.gpuN : 0.0, " gpu_ms_max=", m.gpuMost,
          " gpu_depth_ms=", m.gpuN ? m.partSum[0] / m.gpuN : 0.0, " gpu_key_ms=", m.gpuN ? m.partSum[1] / m.gpuN : 0.0,
          " gpu_disp_ms=", m.gpuN ? m.partSum[2] / m.gpuN : 0.0, " gpu_gen_ms=", m.gpuN ? m.partSum[3] / m.gpuN : 0.0,
          " gpu_blit_ms=", m.gpuN ? m.partSum[4] / m.gpuN : 0.0, " gpu_copy_ms=", m.gpuN ? m.partSum[5] / m.gpuN : 0.0));
      }
    }

    VkCommandBuffer cmd = g_renderCmd;
    fgvk.ResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    fgvk.BeginCommandBuffer(cmd, &begin);

    if (g_queries) {
      fgvk.CmdResetQueryPool(cmd, g_queries, 0, 13);
      fgvk.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_queries, 0);
    }

    // 02/12: the eyes' depth from our D3D9 copies (made by DXVK in order with the rendering), then to the raw 32-bit picture his csKey reads
    if (!g_velReady) {
      barrier(cmd, g_vel.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      VkClearColorValue zero = { };
      VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
      fgvk.CmdClearColorImage(cmd, g_vel.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);
      barrier(cmd, g_vel.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
      g_velReady = true;
    }

    for (uint32_t i = 0; i < 2; i++) {
      Eye& e = eyes[i];
      Eye& w = g_work[i];
      VkFormat df = w.depthCopy.format;
      bool stencil = df == VK_FORMAT_D24_UNORM_S8_UINT || df == VK_FORMAT_D32_SFLOAT_S8_UINT || df == VK_FORMAT_D16_UNORM_S8_UINT;
      // (layouts on both aspects; the copy of the depth aspect only)
      VkImageAspectFlags depthAspects = VK_IMAGE_ASPECT_DEPTH_BIT | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
      barrier(cmd, e.depthSrc, depthAspects, e.depthSrcLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      barrier(cmd, w.depthCopy.image, depthAspects, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      VkImageCopy copy = { };
      copy.srcSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 };
      copy.dstSubresource = { VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1 };
      copy.extent = { w.depthCopy.width, w.depthCopy.height, 1 };
      fgvk.CmdCopyImage(cmd, e.depthSrc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, w.depthCopy.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
      barrier(cmd, e.depthSrc, depthAspects, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e.depthSrcLayout);
      barrier(cmd, w.depthCopy.image, depthAspects, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
      barrier(cmd, w.depthRaw.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
      fgvk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, w.depthCopy.samples != VK_SAMPLE_COUNT_1_BIT ? g_pipeDepthMs : g_pipeDepth);
      fgvk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipeLayout, 0, 1, &w.setDepth, 0, nullptr);
      fgvk.CmdDispatch(cmd, (w.depthRaw.width + 7) / 8, (w.depthRaw.height + 7) / 8, 1);
      barrier(cmd, w.depthRaw.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);

      // 08/12 (fgmarks0812): the eye's object-motion picture copied as the depth is, then reduced to the half size (the nearest of each 2x2)
      if (velUse[i]) {
        barrier(cmd, e.velSrc, VK_IMAGE_ASPECT_COLOR_BIT, e.velSrcLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        barrier(cmd, w.velCopy.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkImageCopy vc = { };
        vc.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        vc.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        vc.extent = { w.velCopy.width, w.velCopy.height, 1 };
        fgvk.CmdCopyImage(cmd, e.velSrc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, w.velCopy.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &vc);
        barrier(cmd, e.velSrc, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e.velSrcLayout);
        barrier(cmd, w.velCopy.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
        barrier(cmd, w.velHalf.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        fgvk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, w.depthCopy.samples != VK_SAMPLE_COUNT_1_BIT ? g_pipeVelMs : g_pipeVel);   // 10/12 (npcfg1012)
        fgvk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipeLayout, 0, 1, &w.setVel, 0, nullptr);
        fgvk.CmdDispatch(cmd, (w.velHalf.width + 7) / 8, (w.velHalf.height + 7) / 8, 1);
        barrier(cmd, w.velHalf.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
      }
    }

    const VkPipelineStageFlags cs = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

    // 08/12 (fgpanel0812): the overlays (DXVK's pictures, drawn before the shown frame's copy the run waits for) read in GENERAL, put back after
    auto overlayLayouts = [&] (bool toGeneral) {
      for (uint32_t i = 0; i < 2 && overlayOn; i++) {
        const VkImage img[2] = { ovView[i][0] ? overlay.head[i] : VK_NULL_HANDLE, ovView[i][1] ? overlay.other[i] : VK_NULL_HANDLE };
        const VkImageLayout lay[2] = { overlay.headLayout[i], overlay.otherLayout[i] };

        for (uint32_t k = 0; k < 2; k++) {
          if (img[k] && lay[k] != VK_IMAGE_LAYOUT_GENERAL && lay[k] != VK_IMAGE_LAYOUT_UNDEFINED)
            barrier(cmd, img[k], VK_IMAGE_ASPECT_COLOR_BIT, toGeneral ? lay[k] : VK_IMAGE_LAYOUT_GENERAL, toGeneral ? VK_IMAGE_LAYOUT_GENERAL : lay[k]);
        }
      }
    };
    overlayLayouts(true);

    if (g_queries)
      fgvk.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_queries, 2);

    for (uint32_t i = 0; i < 2; i++) {
      Eye& e = eyes[i];
      Eye& w = g_work[i];
      const uint32_t gx = (w.depthRaw.width + 7) / 8, gy = (w.depthRaw.height + 7) / 8;
      barrier(cmd, w.key.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      VkClearColorValue empty = { };
      empty.uint32[0] = empty.uint32[1] = empty.uint32[2] = empty.uint32[3] = 0xFFFFFFFFu;
      VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
      fgvk.CmdClearColorImage(cmd, w.key.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &empty, 1, &range);
      barrier(cmd, w.key.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
      // 02/12 (FNVVR, not his: the black dots): the displacement picture cleared to 0 (D3D11 keeps a texture's old, finite values; a Vulkan
      // picture brought from UNDEFINED holds garbage, which psGen reads as half floats where csDisp wrote nothing: NaN -> a black pixel)
      barrier(cmd, w.disp.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      {
        VkClearColorValue zero = { };
        fgvk.CmdClearColorImage(cmd, w.disp.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &range);
      }
      barrier(cmd, w.disp.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
      barrier(cmd, w.gen.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
      barrier(cmd, w.out.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);

      // his order: csKey (the nearest point per new pixel), csDisp (its move), psGen (where to read back), genblit (the picture)
      fgvk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipeKey);
      fgvk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipeLayout, 0, 1, &w.setKey, 0, nullptr);
      fgvk.CmdDispatch(cmd, gx, gy, 1);
      barrier(cmd, w.key.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, cs, cs);
      if (g_queries) fgvk.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_queries, 3 + i * 5);
      fgvk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipeDisp);
      fgvk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipeLayout, 0, 1, &w.setDisp, 0, nullptr);
      fgvk.CmdDispatch(cmd, gx, gy, 1);
      barrier(cmd, w.disp.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, cs, cs);
      if (g_queries) fgvk.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_queries, 4 + i * 5);
      fgvk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipeGen);
      fgvk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipeLayout, 0, 1, &w.setGen, 0, nullptr);
      fgvk.CmdDispatch(cmd, gx, gy, 1);
      barrier(cmd, w.gen.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, cs, cs);
      if (g_queries) fgvk.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_queries, 5 + i * 5);
      fgvk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipeBlit);
      fgvk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipeLayout, 0, 1, &w.setBlit, 0, nullptr);
      fgvk.CmdDispatch(cmd, (w.out.width + 7) / 8, (w.out.height + 7) / 8, 1);
      barrier(cmd, w.out.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, cs, VK_PIPELINE_STAGE_TRANSFER_BIT);
      if (g_queries) fgvk.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_queries, 6 + i * 5);

      // into the swapchain's picture, bit for bit (8-bit colour as the finished eye has it), left as the runtime wants it
      barrier(cmd, req.targets[i], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      VkImageCopy copy = { };
      copy.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      copy.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      copy.extent = { w.out.width, w.out.height, 1 };
      fgvk.CmdCopyImage(cmd, w.out.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, req.targets[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
      barrier(cmd, req.targets[i], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
      if (g_queries) fgvk.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_queries, 7 + i * 5);
    }

    overlayLayouts(false);

    if (overlayOn) {
      g_paPairs++;
      if (ovView[0][0]) g_paHead++;
      if (ovView[0][1]) g_paOther++;
    }

    if (g_queries)
      fgvk.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_queries, 1);

    if (fgvk.EndCommandBuffer(cmd) != VK_SUCCESS) {
      reason = "its commands could not be recorded";
      return false;
    }

    VkResult result;

    if (g_altQueue) {
      // 02/12: on the OpenXR fill thread's own queue: waits the shown frame's copies (done), signals the fill thread's timeline
      VkTimelineSemaphoreSubmitInfo timeline = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO };
      timeline.waitSemaphoreValueCount = req.waitValue ? 1 : 0;
      timeline.pWaitSemaphoreValues = &req.waitValue;
      timeline.signalSemaphoreValueCount = req.signalValue ? 1 : 0;
      timeline.pSignalSemaphoreValues = &req.signalValue;
      VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
      VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &timeline };
      submit.waitSemaphoreCount = req.waitValue ? 1 : 0;
      submit.pWaitSemaphores = &g_altWait;
      submit.pWaitDstStageMask = &stage;
      submit.commandBufferCount = 1;
      submit.pCommandBuffers = &cmd;
      submit.signalSemaphoreCount = req.signalValue ? 1 : 0;
      submit.pSignalSemaphores = &g_altSignal;
      result = fgvk.QueueSubmit(g_altQueue, 1, &submit, g_renderFence);
    } else {
      g_interop->LockSubmissionQueue();
      VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
      submit.commandBufferCount = 1;
      submit.pCommandBuffers = &cmd;
      result = fgvk.QueueSubmit(g_queue, 1, &submit, g_renderFence);
      g_interop->ReleaseSubmissionQueue();
    }

    if (result != VK_SUCCESS) {
      reason = "its commands were not submitted";
      return false;
    }

    g_queriesPending = g_queries != VK_NULL_HANDLE;

    {
      std::lock_guard<std::mutex> tl(g_tlMutex);   // 08/12 (fgfsr4-0812)
      (tlUse ? g_tl.pairs : g_tl.oldPairs)++;
      if (tlUse && (eyes[0].info.fsr1Columns || eyes[1].info.fsr1Columns))
        g_tl.fsr1Pairs++;   // 08/12 (asyncfix0812)
    }

    // 08/12 (fgmath0812): the prediction kept until the next real frame is shown (the oldest dropped when full: counted as lost)
    if (errRec.valid) {
      uint32_t slot = 0;
      int64_t oldest = INT64_MAX;

      for (uint32_t k = 0; k < 16; k++) {
        if (!g_errPend[k].valid) { slot = k; oldest = INT64_MIN; break; }
        if (g_errPend[k].atNs < oldest) { oldest = g_errPend[k].atNs; slot = k; }
      }

      if (g_errPend[slot].valid)
        g_errLost++;

      g_errPend[slot] = errRec;
    }

    return true;
  }


  void vrFrameGenSetFollow(bool on, float scale) {
    g_follow = on;
    g_followScale = std::clamp(scale, 0.25f, 3.0f);
    Logger::info(str::format("VR: Frame Gen: a third-person vehicle followed ", on ? "ON" : "off (moved as the still world, as before)",
      " (d3d9.vrFrameGenFollowVehicle): in the cars' / New Vegas Drivables' / Warthog's / aircraft's chase view the pixels in a cylinder round",
      " the vehicle move with the vehicle's own speed and turn in the generated frames; cylinder scale ", g_followScale.load(),
      " (d3d9.vrFrameGenFollowScale); 'VR: Stats fg_motion' follow_*"));
  }


  bool vrFrameGenCaptureInVehicle(uint64_t capture) {
    std::lock_guard<std::mutex> lock(g_mutex);

    for (uint32_t s = 0; s < SetCount && capture; s++) {
      const Eye& e = g_sets[s][0];

      if (e.valid && e.frame == capture)
        return e.info.situation != VrFgSituation::OnFoot;
    }

    return false;
  }


  bool vrFrameGenPairOnGpu() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_ready && g_device && g_renderFence && fgvk.GetFenceStatus(g_device, g_renderFence) != VK_SUCCESS;
  }


  namespace {

    // 08/12 (fgmath0812): a real frame shown for the time it was drawn for (drawnNs, its base camera b1): every kept prediction made from an
    // OLDER frame whose display time lies between that frame's and this one's is measured against the camera between the two (g_mutex held)
    void errResolve(const VrGameCameraPose& b1, int64_t drawnNs, uint64_t capture) {
      const M3 B1 = columns(b1.right, b1.forward, b1.up);

      for (ErrRec& r : g_errPend) {
        if (!r.valid || r.frame >= capture)
          continue;

        r.valid = false;

        if (drawnNs <= r.fromNs) { g_errNoTruth++; continue; }
        if (r.atNs > drawnNs) { g_errBeyond++; continue; }   // (generated for a time past the next real frame's)

        const double a = double(r.atNs - r.fromNs) / double(drawnNs - r.fromNs);
        // the truth: position along the line, the turn from the source's axes to the next frame's by the same share (axis-angle)
        const VrVector3 truthPos = r.srcPos + (b1.position - r.srcPos) * float(a);
        const M3 B0 = columns(r.srcR, r.srcF, r.srcU);
        const M3 D  = mul(B1, transpose(B0));
        const float c = std::clamp((D.m[0][0] + D.m[1][1] + D.m[2][2] - 1.0f) * 0.5f, -1.0f, 1.0f);
        const float angle = std::acos(c);
        VrVector3 axis = { D.m[2][1] - D.m[1][2], D.m[0][2] - D.m[2][0], D.m[1][0] - D.m[0][1] };
        const float len = vrLength(axis);
        auto rot = [&] (const VrVector3& v) {
          if (len < 1e-6f || angle < 1e-6f) return v;
          const VrVector3 k = axis * (1.0f / len);
          const float t = angle * float(a), wc = std::cos(t), ws = std::sin(t);
          VrVector3 kxv = { k.y * v.z - k.z * v.y, k.z * v.x - k.x * v.z, k.x * v.y - k.y * v.x };
          return v * wc + kxv * ws + k * (vrDot(k, v) * (1.0f - wc));
        };
        const VrVector3 tR = rot(r.srcR), tF = rot(r.srcF), tU = rot(r.srcU);
        // the whole turn's error: the angle of Pred * Truth^T
        const M3 E = mul(columns(r.predR, r.predF, r.predU), transpose(columns(tR, tF, tU)));
        const double degErr = std::acos(std::clamp((double(E.m[0][0]) + E.m[1][1] + E.m[2][2] - 1.0) * 0.5, -1.0, 1.0)) * 57.29578;
        // the heading's error, signed by the way the heading went (+ = turned past the truth)
        const double yawGo = std::remainder(double(std::atan2(b1.forward.x, b1.forward.y)) - std::atan2(r.srcF.x, r.srcF.y), 6.283185307);
        const double yawErr = std::remainder(double(std::atan2(r.predF.x, r.predF.y)) - std::atan2(tF.x, tF.y), 6.283185307) * 57.29578;
        const double yawSigned = std::fabs(yawGo) > 1e-3 ? (yawGo > 0.0 ? yawErr : -yawErr) : 0.0;
        // the position's error, its part along the motion (+ = ahead), the part across the view
        const VrVector3 e = r.predPos - truthPos;
        const double cm = double(vrLength(e)) / UnitsPerMetre * 100.0;
        const VrVector3 go = b1.position - r.srcPos;
        const float goLen = vrLength(go);
        const double along = goLen > 0.01f * UnitsPerMetre ? double(vrDot(e, go)) / goLen / UnitsPerMetre * 100.0 : 0.0;
        const VrVector3 across = e - tF * vrDot(e, tF);
        const double deg5 = std::atan2(double(vrLength(across)) / UnitsPerMetre, 5.0) * 57.29578;
        const double ppd = g_pxPerDeg > 0.0 ? g_pxPerDeg : 25.0;
        // the next real frame steps back: the prediction past the next frame itself (along the motion, or the heading past it)
        const bool backPos = goLen > 0.01f * UnitsPerMetre && double(vrDot(r.predPos - b1.position, go)) / goLen / UnitsPerMetre * 100.0 > 0.5;
        const double yawPastNext = std::remainder(double(std::atan2(r.predF.x, r.predF.y)) - std::atan2(b1.forward.x, b1.forward.y), 6.283185307) * 57.29578;
        const bool backYaw = std::fabs(yawGo) > 1e-3 && (yawGo > 0.0 ? yawPastNext : -yawPastNext) > 0.05;

        ErrSums& s = g_err[r.bucket ? 1 : 0][r.phase == 2 ? 1 : 0];
        s.n++;
        s.cmSq += cm * cm;
        s.cmMost = std::max(s.cmMost, cm);
        s.alongSum += along;
        if (along > 0.5) s.ahead++; else if (along < -0.5) s.behind++;
        s.degSq += degErr * degErr;
        s.degMost = std::max(s.degMost, degErr);
        s.yawSum += yawSigned;
        if (yawSigned > 0.05) s.yawAhead++; else if (yawSigned < -0.05) s.yawBehind++;
        const double pxFar = degErr * ppd, px5 = (degErr + deg5) * ppd;
        s.pxFarSq += pxFar * pxFar;
        s.pxFarMost = std::max(s.pxFarMost, pxFar);
        s.px5Sq += px5 * px5;
        s.px5Most = std::max(s.px5Most, px5);
        s.dtSum += double(r.atNs - r.fromNs) * 1e-6;
        if (backPos || backYaw) s.back++;

        if (r.altValid) {   // 08/12 (fgveicmont0812)
          const VrVector3 ea = r.altPos - truthPos;
          const double cmA = double(vrLength(ea)) / UnitsPerMetre * 100.0;
          TbSums& t = g_tb[r.bucket ? 1 : 0];
          t.n++;
          t.cmSq += cm * cm;
          t.altCmSq += cmA * cmA;
          t.alongSum += along;
          t.altAlongSum += goLen > 0.01f * UnitsPerMetre ? double(vrDot(ea, go)) / goLen / UnitsPerMetre * 100.0 : 0.0;
        }
      }
    }

  }


  uint32_t vrFrameGenForgetHistory() {
    std::lock_guard<std::mutex> lock(g_mutex);
    uint32_t refused = 0;

    for (uint32_t s = 0; s < SetCount; s++)
      if (g_sets[s][0].valid && g_sets[s][1].valid && g_sets[s][0].frame == g_sets[s][1].frame)
        refused++;

    g_refuseUpTo = g_frame;
    g_base[0] = g_base[1] = BaseSample();
    for (auto& h : g_hist) h = BaseSample();
    for (auto& f : g_followHist) f = FollowSample();
    for (auto& r : g_errPend) r.valid = false;
    return refused;
  }


  // 08/12 (fgmodwvr0812): 'VR: Stats fg_fill' cap_* (the window's sums reset)
  std::string vrFrameGenCapsuleStatsTake() {
    std::lock_guard<std::mutex> cl(g_capMutex);
    const double n = g_capHands ? double(g_capHands) : 1.0;
    std::string out = str::format(" cap_pairs=", g_capPairs.exchange(0), " cap_refused=", g_capRefused.exchange(0), " cap_hands=", g_capHands,
      " cap_move_cm=", g_capCm / n, " cap_move_cm_max=", g_capCmMost, " cap_turn_deg=", g_capDeg / n, " cap_turn_deg_max=", g_capDegMost,
      " mwm_pairs=", g_mwmPairs.exchange(0), " mwm_head_only=", g_mwmHeadOnly.exchange(0), " mwm_capped=", g_mwmCapped.exchange(0),
      " mwm_was_refused=", g_mwmWasRefused.exchange(0), " fill_full_grid=", g_fillFullGrid ? 1 : 0, " baked_refused=", g_bakedRefused.exchange(0));   // (09/12 fgmath0912)
    g_capHands = 0;
    g_capCm = g_capCmMost = g_capDeg = g_capDegMost = 0.0;
    return out;
  }


  // 08/12 (fgveicmont0812): 'VR: Stats fgveicmont' tb_* (the window's sums reset)
  std::string vrFrameGenTimeBaseStatsTake() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::string out;
    static const char* const G[2] = { "foot", "veh" };
    auto r2 = [] (double v) { return std::round(v * 100.0) / 100.0; };

    for (uint32_t g = 0; g < 2; g++) {
      const TbSums& t = g_tb[g];
      const double n = std::max<double>(t.n, 1.0), c = std::max<double>(t.cvN, 1.0);
      out += str::format(" tb_", G[g], "_n=", t.n, " tb_", G[g], "_cm=", r2(std::sqrt(t.cmSq / n)), " tb_", G[g], "_alt_cm=", r2(std::sqrt(t.altCmSq / n)),
        " tb_", G[g], "_along_cm=", r2(t.alongSum / n), " tb_", G[g], "_alt_along_cm=", r2(t.altAlongSum / n));
      if (g == 1)
        out += str::format(" tb_veh_cv_n=", t.cvN, " tb_veh_cv_span=", r2(t.cvSpan / c * 100.0), " tb_veh_cv_step=", r2(t.cvStep / c * 100.0),
          " tb_veh_step_off_pct=", r2(t.offSum / c * 100.0));
      g_tb[g] = TbSums();
    }

    return out;
  }


  std::string vrFrameGenErrStatsTake() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::string out;
    static const char* const G[2] = { "foot", "veh" };
    static const char* const P[2] = { "g1", "g2" };
    auto r2 = [] (double v) { return std::round(v * 100.0) / 100.0; };

    for (uint32_t g = 0; g < 2; g++)
      for (uint32_t p = 0; p < 2; p++) {
        const ErrSums& s = g_err[g][p];
        const double n = std::max<double>(s.n, 1.0);
        out += str::format(" ", G[g], "_", P[p], "_n=", s.n, " ", G[g], "_", P[p], "_dt_ms=", r2(s.dtSum / n),
          " ", G[g], "_", P[p], "_cm=", r2(std::sqrt(s.cmSq / n)), " ", G[g], "_", P[p], "_cm_max=", r2(s.cmMost),
          " ", G[g], "_", P[p], "_along_cm=", r2(s.alongSum / n), " ", G[g], "_", P[p], "_ahead=", s.ahead, " ", G[g], "_", P[p], "_behind=", s.behind,
          " ", G[g], "_", P[p], "_deg=", r2(std::sqrt(s.degSq / n)), " ", G[g], "_", P[p], "_deg_max=", r2(s.degMost),
          " ", G[g], "_", P[p], "_yaw_deg=", r2(s.yawSum / n), " ", G[g], "_", P[p], "_yaw_ahead=", s.yawAhead, " ", G[g], "_", P[p], "_yaw_behind=", s.yawBehind,
          " ", G[g], "_", P[p], "_px_far=", r2(std::sqrt(s.pxFarSq / n)), " ", G[g], "_", P[p], "_px_far_max=", r2(s.pxFarMost),
          " ", G[g], "_", P[p], "_px5=", r2(std::sqrt(s.px5Sq / n)), " ", G[g], "_", P[p], "_px5_max=", r2(s.px5Most),
          " ", G[g], "_", P[p], "_back=", s.back);
        g_err[g][p] = ErrSums();
      }

    out += str::format(" beyond=", g_errBeyond, " lost=", g_errLost, " no_truth=", g_errNoTruth, " refused_menu=", g_refusedPairs,
      " px_per_deg=", r2(g_pxPerDeg));
    g_errBeyond = g_errLost = g_errNoTruth = g_refusedPairs = 0;
    return out;
  }


  void vrFrameGenSlotShown(VrFgSlotKind kind, uint64_t capture, int64_t displayNs, bool menu, int64_t drawnForNs, const char* why) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_slotKinds[uint32_t(kind) & 3]++;
    PresentedCam now;
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);

    if (kind == VrFgSlotKind::Generated) {
      now = g_lastGenCam;
      now.kind = 3;
    } else if (kind == VrFgSlotKind::Repeated) {
      now = g_present[2];
      now.kind = 4;
      now.dtMs = now.offMs = 0.0;
      now.why = why ? why : "";
    } else {
      for (uint32_t s = 0; s < SetCount && !now.valid; s++) {
        const Eye& e = g_sets[s][0];

        if (e.valid && capture && e.frame == capture) {
          now.valid    = true;
          now.position = e.info.base.position;
          now.yaw      = std::atan2(e.info.base.forward.x, e.info.base.forward.y);
          now.bucket   = uint32_t(e.info.situation) & 3;
          now.cam      = double(e.when.QuadPart) / double(freq.QuadPart);

          // 08/12 (fgmath0812): the predictions made before it measured against it ('VR: Stats fg_err')
          if (drawnForNs > 0)
            errResolve(e.info.base, drawnForNs, capture);
        }
      }

      // 07/12 (fgveic0712b): on time, early (drawn for a later slot, shown now) or late (drawn for an earlier one)
      now.offMs = drawnForNs ? double(displayNs - drawnForNs) * 1e-6 : 0.0;
      now.kind  = kind == VrFgSlotKind::RealLate ? 2 : drawnForNs && drawnForNs - displayNs > 6900000 ? 1 : 0;
    }

    now.at = displayNs;

    if (menu)
      now.bucket = 4;

    g_present[0] = g_present[1];
    g_present[1] = g_present[2];
    g_present[2] = now;
    const PresentedCam& a = g_present[0];
    const PresentedCam& b = g_present[1];
    const uint32_t group = now.bucket == 0 ? 0 : now.bucket < 4 ? 1 : 2;   // on foot, a vehicle (car 1st / 3rd, aircraft), a menu
    const uint32_t kindNow = std::min<uint32_t>(now.kind, 4);

    // 07/12 (fgveic0712b): the timeline: the lag's change from the slot before (both shown, the same group, a slot or two apart)
    if (group < 2 && b.valid && now.valid && b.cam > 0.0 && now.cam > 0.0 && b.bucket == now.bucket) {
      const double disp = double(now.at - b.at) * 1e-6;

      if (disp > 5.0 && disp < 60.0) {
        const double change = disp - (now.cam - b.cam) * 1000.0;

        // 07/12 (fgveic0712c): the camera stepped back (over 2 ms) in a vehicle
        if (group == 1 && now.cam < b.cam - 0.002) {
          g_camBack++;
          if (now.kind == 2) g_camBackLate++;
          g_camBackMost = std::max(g_camBackMost, (b.cam - now.cam) * 1000.0);
        }

        if (std::abs(change) < 200.0) {
          LagSums& l = g_lag[group][kindNow];
          l.n++;
          l.msSq += change * change;
          l.msMost = std::max(l.msMost, std::abs(change));
        }
      }
    }

    // (real frame to real frame: the game's own pacing against the display)
    if (group < 2 && now.valid && now.kind <= 2 && now.cam > 0.0) {
      PresentedCam& r = g_lastReal[group];

      if (r.valid && r.bucket == now.bucket) {
        const double disp = double(now.at - r.at) * 1e-6;

        if (disp > 5.0 && disp < 120.0) {
          const double change = disp - (now.cam - r.cam) * 1000.0;

          if (std::abs(change) < 200.0) {
            LagSums& l = g_realPace[group];
            l.n++;
            l.msSq += change * change;
            l.msMost = std::max(l.msMost, std::abs(change));
          }
        }
      }

      r = now;
    }

    if (!a.valid || !b.valid || !now.valid)
      return;

    const double d1 = double(b.at - a.at) * 1e-6, d2 = double(now.at - b.at) * 1e-6;   // ms

    if (d1 < 5.0 || d1 > 40.0 || std::abs(d2 - d1) > 0.25 * d1)
      return;   // (slots not evenly spaced: the runtime's own blip)

    const VrVector3 m1 = b.position - a.position, m2 = now.position - b.position;

    if (vrLength(m1) > 1.5f * UnitsPerMetre || vrLength(m2) > 1.5f * UnitsPerMetre)
      return;   // (a cut, a teleport)

    const double cm  = double(vrLength(m2 - m1)) / UnitsPerMetre * 100.0;
    const double deg = std::abs(double(wrapAngle(now.yaw - b.yaw)) - double(wrapAngle(b.yaw - a.yaw))) * 57.29578;
    // (a point 5 m away: the move's angle and the turn's together, in the eye's pixels)
    const double px = std::hypot(std::atan2(cm * 0.01, 5.0) * 57.29578, deg) * g_pxPerDeg;
    ShakeSums& s = g_shake[std::min<uint32_t>(now.bucket, 4)];
    s.n++;
    s.cmSq += cm * cm;    s.cmMost = std::max(s.cmMost, cm);
    s.degSq += deg * deg; s.degMost = std::max(s.degMost, deg);
    s.pxSq += px * px;    s.pxMost = std::max(s.pxMost, px);

    // 07/12 (fgveic0712b): the shake by the newest slot's kind; in a vehicle a big one written out with its three slots (12 a window,
    // half a second apart, logged with the window's line)
    if (group < 2 && a.bucket == now.bucket && b.bucket == now.bucket) {
      LagSums& l = g_lag[group][kindNow];
      l.cmN++;
      l.cmSq += cm * cm;

      if (group == 1 && px > 120.0 && g_joltEvents < 12 && now.at - g_joltLastAt > 500000000) {
        static const char* const KindNames[5] = { "real", "real-early", "real-late", "generated", "repeat" };
        static const char* const Buckets[4] = { "on foot", "car 1st person", "car 3rd person", "aircraft" };
        auto slot = [&] (const PresentedCam& c) {
          std::string x = KindNames[std::min<uint32_t>(c.kind, 4)];
          if (c.kind == 3) x += str::format(" dt ", std::round(c.dtMs * 10.0) / 10.0, " ms");
          if (c.kind <= 2) x += str::format(" shown ", std::round(c.offMs * 10.0) / 10.0, " ms after its own time");
          if (c.kind == 4 && !c.why.empty()) x += " (" + c.why + ")";   // 07/12 (fgveic0712c)
          return x;
        };
        auto r1 = [] (double x) { return std::round(x * 10.0) / 10.0; };
        g_joltEvents++;
        vrFrameDiagTrigger("fg_jolt");   // 08/12 (framediag0812): the slots round it written by the frame diagnostics
        g_joltLastAt = now.at;
        g_joltText += str::format("VR: Event fg_jolt: ", Buckets[now.bucket & 3], " ", r1(px), " px (", r1(cm), " cm, ", std::round(deg * 100.0) / 100.0,
          " deg) | slots: ", slot(a), " -> ", slot(b), " -> ", slot(now), " | display steps ", r1(d1), " / ", r1(d2), " ms, camera steps ",
          r1((b.cam - a.cam) * 1000.0), " / ", r1((now.cam - b.cam) * 1000.0), " ms, moves ", r1(vrLength(m1) / UnitsPerMetre * 100.0), " / ",
          r1(vrLength(m2) / UnitsPerMetre * 100.0), " cm, turns ", std::round(wrapAngle(b.yaw - a.yaw) * 57.29578 * 100.0) / 100.0, " / ",
          std::round(wrapAngle(now.yaw - b.yaw) * 57.29578 * 100.0) / 100.0, " deg; the generator's last speed ", r1(g_stats.speed), " m/s, turn ",
          r1(g_stats.yawRate), " deg/s\n");
      }
    }
  }


  std::string vrFrameGenMotionStatsTake() {
    std::string s, events;
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      static const char* const Names[5] = { "foot", "car1", "car3", "air", "menu" };
      auto num = [] (double x) { return std::round(x * 100.0) / 100.0; };

      for (uint32_t i = 0; i < 5; i++) {
        const ShakeSums& k = g_shake[i];
        const double n = k.n ? double(k.n) : 1.0;
        s += str::format(" ", Names[i], "_n=", k.n, " ", Names[i], "_cm=", num(std::sqrt(k.cmSq / n)), " ", Names[i], "_cm_max=", num(k.cmMost),
          " ", Names[i], "_deg=", num(std::sqrt(k.degSq / n)), " ", Names[i], "_deg_max=", num(k.degMost),
          " ", Names[i], "_px=", num(std::sqrt(k.pxSq / n)), " ", Names[i], "_px_max=", num(k.pxMost));
        g_shake[i] = ShakeSums();
      }

      const double fp = g_followPairs ? double(g_followPairs) : 1.0;
      s += str::format(" slots_real=", g_slotKinds[0], " slots_real_late=", g_slotKinds[1], " slots_generated=", g_slotKinds[2],
        " slots_repeated=", g_slotKinds[3], " follow_pairs=", g_followPairs, " follow_on=", g_followOnPairs,
        " follow_cm=", num(g_followCmSum / fp), " follow_cm_max=", num(g_followCmMost), " follow_px=", num(g_followPxSum / fp),
        " follow_px_max=", num(g_followPxMost), " px_per_deg=", num(g_pxPerDeg));
      for (uint32_t k = 0; k < 4; k++)
        g_slotKinds[k] = 0;
      g_followPairs = g_followOnPairs = 0;
      g_followCmSum = g_followCmMost = g_followPxSum = g_followPxMost = 0.0;

      // 07/12 (fgveic0712b): the timeline keys: <foot|veh>_lag_<kind>_n / _ms (RMS of the lag's change) / _ms_max / _cm (RMS shake whose
      // newest slot is that kind); <foot|veh>_realpace_n / _ms / _ms_max
      static const char* const Groups[2] = { "foot", "veh" };
      static const char* const Kinds[5] = { "on", "early", "late", "gen", "rep" };

      for (uint32_t g = 0; g < 2; g++) {
        for (uint32_t k = 0; k < 5; k++) {
          const LagSums& l = g_lag[g][k];
          s += str::format(" ", Groups[g], "_lag_", Kinds[k], "_n=", l.n, " ", Groups[g], "_lag_", Kinds[k], "_ms=", num(std::sqrt(l.msSq / std::max(1u, l.n))),
            " ", Groups[g], "_lag_", Kinds[k], "_ms_max=", num(l.msMost), " ", Groups[g], "_lag_", Kinds[k], "_cm=", num(std::sqrt(l.cmSq / std::max(1u, l.cmN))));
          g_lag[g][k] = LagSums();
        }

        const LagSums& r = g_realPace[g];
        s += str::format(" ", Groups[g], "_realpace_n=", r.n, " ", Groups[g], "_realpace_ms=", num(std::sqrt(r.msSq / std::max(1u, r.n))),
          " ", Groups[g], "_realpace_ms_max=", num(r.msMost));
        g_realPace[g] = LagSums();
      }

      s += str::format(" jolt_events=", g_joltEvents, " veh_cam_back=", g_camBack, " veh_cam_back_late=", g_camBackLate,
        " veh_cam_back_ms_max=", num(g_camBackMost));   // 07/12 (fgveic0712c)
      g_camBack = g_camBackLate = 0;
      g_camBackMost = 0.0;
      g_joltEvents = 0;
      events.swap(g_joltText);
    }

    // (the big vehicle jolts, each its own line, outside the generator's lock)
    size_t from = 0;

    while (from < events.size()) {
      size_t to = events.find('\n', from);
      if (to == std::string::npos) to = events.size();
      if (to > from) Logger::info(events.substr(from, to - from));
      from = to + 1;
    }

    return s;
  }


  // 08/12 (framediag0812, vr_frame_diag.cpp; read only): the game camera the last slot presented ('VR: Stats fg_motion's g_present)
  bool vrFrameGenPresentedCam(float position[3], float& yaw, uint32_t& bucket) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const PresentedCam& c = g_present[2];

    if (!c.valid)
      return false;

    position[0] = c.position.x;
    position[1] = c.position.y;
    position[2] = c.position.z;
    yaw = c.yaw;
    bucket = c.bucket;
    return true;
  }



  void vrFrameGenSetTemporalLens(bool on) {
    g_temporalLens.store(on, std::memory_order_relaxed);
  }


  bool vrFrameGenTemporalLens() {
    return g_temporalLens.load(std::memory_order_relaxed);
  }


  std::string vrFrameGenTemporalStatsTake() {
    std::lock_guard<std::mutex> tl(g_tlMutex);
    const TlSums& t = g_tl;
    std::string text = str::format(" tl=", g_temporalLens.load() ? 1 : 0, " tl_pairs=", t.pairs, " tl_old_pairs=", t.oldPairs, " tl_no_lens=", t.noLens,
      " tl_bad=", t.bad, " tl_jit_px=", t.jitN ? t.jitSum / double(t.jitN) : 0.0, " tl_jit_px_max=", t.jitMost, " tl_lens_px_max=", t.lensPxMost,
      " tl_crop_x=", t.crop[0], " tl_crop_y=", t.crop[1], " tl_crop_w=", t.crop[2], " tl_crop_h=", t.crop[3],
      " tl_depth_w=", t.depthW, " tl_depth_h=", t.depthH, " tl_out_w=", t.outW, " tl_out_h=", t.outH, " tl_fsr1_pairs=", t.fsr1Pairs);
    TlSums next;
    std::memcpy(next.crop, t.crop, sizeof(next.crop));
    next.depthW = t.depthW; next.depthH = t.depthH; next.outW = t.outW; next.outH = t.outH;
    g_tl = next;
    return text;
  }


  std::string vrFrameGenPanelsAfterStatsTake() {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::string text = str::format(" pa_pairs=", g_paPairs, " pa_head_pairs=", g_paHead, " pa_other_pairs=", g_paOther, " pa_missing=", g_paMissing);
    g_paPairs = g_paHead = g_paOther = g_paMissing = 0;
    return text;
  }

}
