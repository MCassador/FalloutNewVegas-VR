#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <thread>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#define XR_NO_PROTOTYPES
#include "openxr/openxr.h"
#include "openxr/openxr_loader_negotiation.h"

#include "vr_body_tracking.h"
#include "vr_framegen.h"
#include "vr_openvr_backend.h"
#include "vr_module_path.h"

namespace dxvk {

  namespace {

    constexpr char LayerName[] = "XR_APILAYER_MCASSADOR_fnvvr_body";

    // XR_META_body_tracking_fidelity (not in these headers): asked high, as Quest 3's cameras give it
    constexpr char FidelityExtension[] = "XR_META_body_tracking_fidelity";
    using RequestFidelityFn = XrResult (XRAPI_PTR*)(XrBodyTrackerFB tracker, int32_t fidelity);
    constexpr int32_t FidelityHigh = 2;

    // 10/11 (user: lying down as MODWVR's "Full Body"): XR_META_body_tracking_full_body (not in these headers): the legs
    // too, 84 joints, the first 70 as the default set's (the OpenXR registry's numbers)
    constexpr char FullBodyExtension[] = "XR_META_body_tracking_full_body";
    constexpr XrBodyJointSetFB FullBodyJointSet = XrBodyJointSetFB(1000274000);
    constexpr uint32_t FullBodyJointCount = 84;
    constexpr uint32_t LeftUpperLeg = 70, LeftLowerLeg = 71, LeftAnkle = 73, LeftFootBall = 76;
    constexpr uint32_t RightUpperLeg = 77, RightLowerLeg = 78, RightAnkle = 80, RightFootBall = 83;

    bool g_enabled = false;

    // 22/11 (the Steam Frame's controllers, user-approved): OpenComposite knows no Frame profile and suggests Touch's
    // bindings, which SteamVR remaps onto the Frame by itself (Valve's page, partner.steamgames.com/doc/steamhardware/
    // steamframe/input: "The top button of the Oculus Touch controllers (B / Y) will map to all three top buttons";
    // SteamVR's drivers/frame_controller/resources/input/frame_controller_remapping.json: Touch's left Y -> D-pad left, right
    // and up, right B -> B, X and Y). Where the runtime offers XR_VALVE_frame_controller_interaction the layer enables it and,
    // after each Touch suggestion, suggests the same actions for the Frame's profile, remapped as
    // fnvvr\bindings_frame_controller.json (SteamVR Input's). Switch: d3d9.vrSteamFrame.
    constexpr char FrameExtension[] = "XR_VALVE_frame_controller_interaction";

    // Valve's page names the first; the second is what MODWVR 1.1.6 uses: the first one the runtime takes is kept
    constexpr const char* FrameProfileNames[2] = {
      "/interaction_profiles/valve/frame_controller_valve",
      "/interaction_profiles/valve/frame_controller",
    };

    constexpr char TouchProfileName[] = "/interaction_profiles/oculus/touch_controller";

    bool     g_frameWanted   = false;
    bool     g_hasFrame      = false;
    int      g_frameProfile  = -1;      // FrameProfileNames' index the runtime took, -1 none yet
    bool     g_frameAppOwn   = false;   // the application suggested a Frame profile itself: left alone
    bool     g_frameTold     = false;
    uint32_t g_frameLogs     = 0;
    XrPath   g_touchPath     = XR_NULL_PATH;
    XrPath   g_framePaths[2] = { XR_NULL_PATH, XR_NULL_PATH };

    PFN_xrStringToPath                      g_stringToPath   = nullptr;
    PFN_xrPathToString                      g_pathToString   = nullptr;
    PFN_xrSuggestInteractionProfileBindings g_suggest        = nullptr;
    PFN_xrGetCurrentInteractionProfile      g_currentProfile = nullptr;

    PFN_xrGetInstanceProcAddr g_next = nullptr;
    XrInstance g_instance = XR_NULL_HANDLE;
    XrSession  g_session  = XR_NULL_HANDLE;
    bool g_hasBody     = false;
    bool g_hasFidelity = false;
    bool g_hasFullBody = false;
    bool g_fullBody    = false;

    PFN_xrCreateSession             g_createSession  = nullptr;
    PFN_xrDestroySession            g_destroySession = nullptr;
    PFN_xrWaitFrame                 g_waitFrame      = nullptr;
    PFN_xrDestroyInstance           g_destroyInstance = nullptr;
    PFN_xrGetSystemProperties       g_systemProperties = nullptr;
    PFN_xrCreateReferenceSpace      g_createSpace    = nullptr;
    PFN_xrDestroySpace              g_destroySpace   = nullptr;
    PFN_xrLocateSpace               g_locateSpace    = nullptr;
    PFN_xrCreateBodyTrackerFB       g_createTracker  = nullptr;
    PFN_xrDestroyBodyTrackerFB      g_destroyTracker = nullptr;
    PFN_xrLocateBodyJointsFB        g_locateJoints   = nullptr;
    RequestFidelityFn               g_requestFidelity = nullptr;

    XrBodyTrackerFB g_tracker = XR_NULL_HANDLE;
    XrSpace g_stage = XR_NULL_HANDLE;
    XrSpace g_view  = XR_NULL_HANDLE;
    bool g_highFidelity = false;

    std::mutex    g_lock;
    VrTrackedBody g_body;
    uint64_t      g_located = 0;
    uint32_t      g_failLogs = 0;

    template<typename Fn>
    void resolve(XrInstance instance, const char* name, Fn& fn) {
      PFN_xrVoidFunction function = nullptr;

      if (g_next && XR_SUCCEEDED(g_next(instance, name, &function)))
        fn = reinterpret_cast<Fn>(function);
      else
        fn = nullptr;
    }

    VrPose pose(const XrPosef& p) {
      VrPose result;
      result.orientation = { p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w };
      result.position    = { p.position.x, p.position.y, p.position.z };
      return result;
    }

    std::string utf8(const std::wstring& text) {
      int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), int(text.size()), nullptr, 0, nullptr, nullptr);
      std::string result(size_t(std::max(size, 0)), '\0');

      if (size > 0)
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), int(text.size()), result.data(), size, nullptr, nullptr);

      return result;
    }

    std::string jsonEscaped(const std::string& text) {
      std::string result;

      for (char c : text) {
        if (c == '\\' || c == '"')
          result += '\\';

        result += c;
      }

      return result;
    }

    void releaseSession() {
      if (g_tracker != XR_NULL_HANDLE && g_destroyTracker)
        g_destroyTracker(g_tracker);

      if (g_stage != XR_NULL_HANDLE && g_destroySpace)
        g_destroySpace(g_stage);

      if (g_view != XR_NULL_HANDLE && g_destroySpace)
        g_destroySpace(g_view);

      g_tracker = XR_NULL_HANDLE;
      g_stage   = XR_NULL_HANDLE;
      g_view    = XR_NULL_HANDLE;
      g_session = XR_NULL_HANDLE;

      std::lock_guard<std::mutex> lock(g_lock);
      g_body = VrTrackedBody();
    }

    void setUpSession(XrSession session, const XrSessionCreateInfo* info) {
      g_session = session;

      // 22/11: the layer may be loaded for the Steam Frame alone
      if (!g_enabled)
        return;

      if (!g_hasBody || !g_createTracker || !g_locateJoints || !g_createSpace) {
        Logger::info("VR: Body tracking: the runtime has no XR_FB_body_tracking, not tracked");
        return;
      }

      if (g_systemProperties && info) {
        XrSystemBodyTrackingPropertiesFB body = { XR_TYPE_SYSTEM_BODY_TRACKING_PROPERTIES_FB };
        XrSystemProperties properties = { XR_TYPE_SYSTEM_PROPERTIES };
        properties.next = &body;

        if (XR_SUCCEEDED(g_systemProperties(g_instance, info->systemId, &properties)) && !body.supportsBodyTracking) {
          Logger::info(str::format("VR: Body tracking: '", properties.systemName, "' does not track the body (Virtual Desktop: "
            "Streaming, Forward tracking data to PC, Body)"));
          return;
        }
      }

      XrReferenceSpaceCreateInfo space = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
      space.poseInReferenceSpace.orientation.w = 1.0f;
      space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;

      if (XR_FAILED(g_createSpace(session, &space, &g_stage))) {
        space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
        g_createSpace(session, &space, &g_stage);
      }

      space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
      g_createSpace(session, &space, &g_view);

      XrBodyTrackerCreateInfoFB create = { XR_TYPE_BODY_TRACKER_CREATE_INFO_FB };
      create.bodyJointSet = g_hasFullBody ? FullBodyJointSet : XR_BODY_JOINT_SET_DEFAULT_FB;
      XrResult result = g_createTracker(session, &create, &g_tracker);
      g_fullBody = g_hasFullBody && XR_SUCCEEDED(result);

      if (g_hasFullBody && XR_FAILED(result)) {
        Logger::warn(str::format("VR: Body tracking: the full body's tracker could not be made (", int32_t(result), "), the upper body's instead"));
        create.bodyJointSet = XR_BODY_JOINT_SET_DEFAULT_FB;
        result = g_createTracker(session, &create, &g_tracker);
      }

      if (XR_FAILED(result)) {
        Logger::warn(str::format("VR: Body tracking: the body tracker could not be made (", int32_t(result), ")"));
        g_tracker = XR_NULL_HANDLE;
        return;
      }

      g_highFidelity = g_hasFidelity && g_requestFidelity && XR_SUCCEEDED(g_requestFidelity(g_tracker, FidelityHigh));
      Logger::info(str::format("VR: Body tracking: on (Meta's body tracking, ", g_highFidelity ? "high fidelity" : "the default fidelity",
        g_fullBody ? ", the full body with the legs" : ", the upper body only", "), located as each frame is waited for"));
    }

    void locate(XrTime time) {
      if (g_tracker == XR_NULL_HANDLE || g_stage == XR_NULL_HANDLE || !time)
        return;

      XrBodyJointLocationFB joints[FullBodyJointCount] = { };
      XrBodyJointLocationsFB locations = { XR_TYPE_BODY_JOINT_LOCATIONS_FB };
      locations.jointCount     = g_fullBody ? FullBodyJointCount : uint32_t(XR_BODY_JOINT_COUNT_FB);
      locations.jointLocations = joints;

      XrBodyJointsLocateInfoFB info = { XR_TYPE_BODY_JOINTS_LOCATE_INFO_FB };
      info.baseSpace = g_stage;
      info.time      = time;

      XrResult result = g_locateJoints(g_tracker, &info, &locations);

      if (XR_FAILED(result) || !locations.isActive) {
        if (g_failLogs < 5) {
          g_failLogs++;
          Logger::info(str::format("VR: Body tracking: no body this frame (", XR_FAILED(result) ? "error " : "not active, ",
            int32_t(result), ")"));
        }

        std::lock_guard<std::mutex> lock(g_lock);
        g_body.valid = false;
        return;
      }

      auto at = [&joints] (XrBodyJointFB joint) {
        return pose(joints[joint].pose);
      };

      VrTrackedBody body;
      body.valid        = true;
      body.confidence   = locations.confidence;
      body.highFidelity = g_highFidelity;
      body.head         = at(XR_BODY_JOINT_HEAD_FB);
      body.neck         = at(XR_BODY_JOINT_NECK_FB);
      body.chest        = at(XR_BODY_JOINT_CHEST_FB);
      body.spineUpper   = at(XR_BODY_JOINT_SPINE_UPPER_FB);
      body.hips         = at(XR_BODY_JOINT_HIPS_FB);
      body.shoulder[0]  = at(XR_BODY_JOINT_LEFT_SHOULDER_FB);
      body.shoulder[1]  = at(XR_BODY_JOINT_RIGHT_SHOULDER_FB);
      body.upperArm[0]  = at(XR_BODY_JOINT_LEFT_ARM_UPPER_FB);
      body.upperArm[1]  = at(XR_BODY_JOINT_RIGHT_ARM_UPPER_FB);
      body.lowerArm[0]  = at(XR_BODY_JOINT_LEFT_ARM_LOWER_FB);
      body.lowerArm[1]  = at(XR_BODY_JOINT_RIGHT_ARM_LOWER_FB);
      body.wrist[0]     = at(XR_BODY_JOINT_LEFT_HAND_WRIST_FB);
      body.wrist[1]     = at(XR_BODY_JOINT_RIGHT_HAND_WRIST_FB);

      if (g_fullBody) {
        constexpr XrSpaceLocationFlags Placed = XR_SPACE_LOCATION_POSITION_VALID_BIT;
        const uint32_t legs[2][4] = { { LeftUpperLeg, LeftLowerLeg, LeftAnkle, LeftFootBall },
                                      { RightUpperLeg, RightLowerLeg, RightAnkle, RightFootBall } };
        body.hasLegs = true;

        for (uint32_t s = 0; s < 2; s++) {
          for (uint32_t j = 0; j < 4; j++)
            body.hasLegs = body.hasLegs && (joints[legs[s][j]].locationFlags & Placed);

          body.upperLeg[s] = at(XrBodyJointFB(legs[s][0]));
          body.knee[s]     = at(XrBodyJointFB(legs[s][1]));
          body.ankle[s]    = at(XrBodyJointFB(legs[s][2]));
          body.footBall[s] = at(XrBodyJointFB(legs[s][3]));
        }
      }

      if (g_view != XR_NULL_HANDLE && g_locateSpace) {
        XrSpaceLocation view = { XR_TYPE_SPACE_LOCATION };

        if (XR_SUCCEEDED(g_locateSpace(g_view, g_stage, time, &view))
         && (view.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) {
          body.hasView = true;
          body.view    = pose(view.pose);
        }
      }

      g_located++;
      body.frame = g_located;

      // The first and then every 900th: where the shoulders are from the head, for the log
      if (g_located == 1 || g_located % 900 == 0) {
        auto cm = [] (const VrVector3& a, const VrVector3& b) {
          return str::format(int((a.x - b.x) * 100.0f), " ", int((a.y - b.y) * 100.0f), " ", int((a.z - b.z) * 100.0f));
        };

        Logger::info(str::format("VR: Body tracking: located (", g_located, " times), confidence ", body.confidence,
          ", from the headset (cm, x y z of the stage): head ", cm(body.head.position, body.view.position),
          ", shoulders L ", cm(body.upperArm[0].position, body.view.position), " R ", cm(body.upperArm[1].position, body.view.position),
          ", chest ", cm(body.chest.position, body.view.position), ", hips ", cm(body.hips.position, body.view.position),
          body.hasLegs ? str::format(", knees L ", cm(body.knee[0].position, body.view.position), " R ", cm(body.knee[1].position, body.view.position),
            ", ankles L ", cm(body.ankle[0].position, body.view.position), " R ", cm(body.ankle[1].position, body.view.position))
            : std::string(g_fullBody ? ", the legs not placed" : ""),
          body.hasView ? "" : " (the headset not located)"));
      }

      std::lock_guard<std::mutex> lock(g_lock);
      g_body = body;
    }

    // 01/12 (Frame Gen in an OpenXR layer, stage L1, d3d9.vrFrameGenLayer): the frame calls OpenComposite makes on the runtime, passed through
    // untouched and logged (ids, rates, threads, the frames it misses, what it submits). Nothing is changed: every result is the runtime's
    std::atomic<bool> g_fgLayer { false };
    PFN_xrBeginFrame g_beginFrame = nullptr;
    PFN_xrEndFrame   g_endFrame   = nullptr;

    struct FrameLoopLog {
      std::mutex mutex;
      uint64_t   waits = 0, begins = 0, ends = 0, missed = 0, matched = 0, endsWithDepth = 0, failures = 0;
      uint64_t   totalWaits = 0, totalEnds = 0;
      XrTime     lastDisplay = 0, lastPeriod = 0, lastEndDisplay = 0;
      LARGE_INTEGER lastWaitReturn = { }, since = { };
      double     waitToEndMs = 0.0, waitToEndMost = 0.0;
      DWORD      waitThread = 0, beginThread = 0, endThread = 0;
      bool       firstEndLogged = false;
    } g_fl;

    double flMs(const LARGE_INTEGER& a, const LARGE_INTEGER& b) {
      LARGE_INTEGER f;
      QueryPerformanceFrequency(&f);
      return double(b.QuadPart - a.QuadPart) * 1000.0 / double(f.QuadPart);
    }

    void flReport(const LARGE_INTEGER& now) {
      if (!g_fl.since.QuadPart) {
        g_fl.since = now;
        return;
      }

      double window = flMs(g_fl.since, now);

      if (window < 5000.0)
        return;

      double secs = window / 1000.0;
      Logger::info(str::format("VR: Frame Gen layer L1 (pass-through): in ", secs, " s xrWaitFrame ", g_fl.waits, " (", double(g_fl.waits) / secs, "/s), xrBeginFrame ",
        g_fl.begins, ", xrEndFrame ", g_fl.ends, " (", double(g_fl.ends) / secs, "/s); display period ", double(g_fl.lastPeriod) * 1e-6, " ms; headset frames OpenComposite missed ",
        g_fl.missed, "; ends at the last waited display time ", g_fl.matched, " of ", g_fl.ends, ", with a depth layer ", g_fl.endsWithDepth, "; wait -> end ",
        g_fl.ends ? g_fl.waitToEndMs / double(g_fl.ends) : 0.0, " ms average (longest ", g_fl.waitToEndMost, "); failures from the runtime ", g_fl.failures,
        "; threads: wait ", g_fl.waitThread, ", begin ", g_fl.beginThread, ", end ", g_fl.endThread));
      g_fl.since = now;
      g_fl.waits = g_fl.begins = g_fl.ends = g_fl.missed = g_fl.matched = g_fl.endsWithDepth = g_fl.failures = 0;
      g_fl.waitToEndMs = g_fl.waitToEndMost = 0.0;
    }

    // 01/12 (Frame Gen layer L2, d3d9.vrFrameGenLayerGenerate): while the game takes longer than a headset frame, one frame of ours is put in
    // before each of OpenComposite's: inside OC's xrWaitFrame (its thread = the game's, DXVK's queue not locked) the layer waits, begins and
    // ends a frame itself, then passes OC's wait on. OC's own calls are never changed nor failed; ours go to the runtime directly. The inserted
    // frame is OC's last frame's layers again with their ORIGINAL poses (the runtime reprojects them to the new display time: a repeat; the
    // depth-made frame of MODWVR is stage L3). The game is then paced at half the headset's rate (one real, one inserted), as a half-rate motion
    // reprojection does. Any error from the runtime on our calls: insertion off for the session, pass-through only. d3d9.vrFrameGenLayerTint:
    // a small magenta square ahead in the inserted frames only (to see them happen)
    std::atomic<bool> g_fgGenerate { false }, g_fgTint { false };
    bool g_fgDead = false;

    struct KeptFrame {
      bool valid = false, unknown = false;
      XrEnvironmentBlendMode blend = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
      std::vector<XrCompositionLayerProjection> projections;
      std::vector<std::vector<XrCompositionLayerProjectionView>> views;
      std::vector<XrCompositionLayerQuad> quads;
      std::vector<std::pair<int, size_t>> order;
    } g_kept;

    struct InsertState {
      bool     on = false;
      double   costEma = 0.0, lastWaitToEnd = 0.0;
      double   intervalEma = 0.0, lastInterval = 0.0;   // 01/12: OC's real frame: its end to its next end, less our insertion
      double   insertedSinceEnd = 0.0;
      LARGE_INTEGER ocEndReturn = { }, prevEndReturn = { };
      uint64_t inserted = 0, real = 0, insertedTotal = 0, skippedNoFrame = 0, generated = 0, generatedTotal = 0, repeats = 0;
      std::string skipReasons;
      uint64_t bySituation[4] = { }, skipsBySituation[4] = { };
      double   speedSum = 0.0, yawSum = 0.0, gpuMs = 0.0;
      double   insertMs = 0.0, insertMsMost = 0.0;
      LARGE_INTEGER since = { };
    } g_ins;

    struct VulkanSession {
      bool     known = false;
      void*    instance = nullptr;
      void*    physicalDevice = nullptr;
      void*    device = nullptr;
      uint32_t family = 0, index = 0;
    } g_vkSession;

    PFN_xrEnumerateSwapchainFormats g_enumFormats = nullptr;
    PFN_xrCreateSwapchain           g_createSwapchain = nullptr;
    PFN_xrDestroySwapchain          g_destroySwapchain = nullptr;
    PFN_xrEnumerateSwapchainImages  g_enumImages = nullptr;
    PFN_xrAcquireSwapchainImage     g_acquireImage = nullptr;
    PFN_xrWaitSwapchainImage        g_waitImage = nullptr;
    PFN_xrReleaseSwapchainImage     g_releaseImage = nullptr;
    XrSwapchain g_tintChain = XR_NULL_HANDLE;
    XrSpace     g_tintSpace = XR_NULL_HANDLE;
    bool        g_tintTried = false, g_tintReady = false;

    // The tint's quad: our own one-image swapchain, cleared magenta once on the session's Vulkan queue (DXVK's, its lock held)
    bool makeTint(XrSession session) {
      g_tintTried = true;

      if (!g_vkSession.known || !g_enumFormats || !g_createSwapchain || !g_enumImages || !g_acquireImage || !g_waitImage || !g_releaseImage || !g_createSpace) {
        Logger::info("VR: Frame Gen layer: the tint is not made (no Vulkan session or swapchain calls)");
        return false;
      }

      uint32_t count = 0;
      g_enumFormats(session, 0, &count, nullptr);
      std::vector<int64_t> formats(count);

      if (!count || XR_FAILED(g_enumFormats(session, count, &count, formats.data())))
        return false;

      int64_t format = 0;

      for (int64_t f : formats) {
        if (f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_R8G8B8A8_UNORM || f == VK_FORMAT_B8G8R8A8_UNORM) {
          format = f;
          break;
        }
      }

      if (!format) {
        Logger::info("VR: Frame Gen layer: the tint is not made (no 8-bit colour format offered)");
        return false;
      }

      XrSwapchainCreateInfo info = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
      info.createFlags = XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT;
      info.usageFlags  = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
      info.format      = format;
      info.sampleCount = 1;
      info.width = info.height = 64;
      info.faceCount = info.arraySize = info.mipCount = 1;

      if (XR_FAILED(g_createSwapchain(session, &info, &g_tintChain))) {
        g_tintChain = XR_NULL_HANDLE;
        Logger::info("VR: Frame Gen layer: the tint's swapchain could not be made");
        return false;
      }

      struct SwapchainImageVulkan { XrStructureType type; void* next; VkImage image; };
      uint32_t images = 0;
      g_enumImages(g_tintChain, 0, &images, nullptr);
      std::vector<SwapchainImageVulkan> list(images, SwapchainImageVulkan { XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR, nullptr, VK_NULL_HANDLE });

      if (!images || XR_FAILED(g_enumImages(g_tintChain, images, &images, reinterpret_cast<XrSwapchainImageBaseHeader*>(list.data()))))
        return false;

      uint32_t index = 0;
      XrSwapchainImageAcquireInfo acquire = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
      XrSwapchainImageWaitInfo wait = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
      wait.timeout = XR_INFINITE_DURATION;

      if (XR_FAILED(g_acquireImage(g_tintChain, &acquire, &index)) || XR_FAILED(g_waitImage(g_tintChain, &wait)))
        return false;

      bool cleared = false;
      HMODULE vulkan = GetModuleHandleA("vulkan-1.dll");
      auto getInstanceProc = vulkan ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(vulkan, "vkGetInstanceProcAddr")) : nullptr;
      auto vkInstance = reinterpret_cast<VkInstance>(g_vkSession.instance);
      auto vkDevice   = reinterpret_cast<VkDevice>(g_vkSession.device);
      auto getDeviceProc = getInstanceProc ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(getInstanceProc(vkInstance, "vkGetDeviceProcAddr")) : nullptr;

      if (getDeviceProc && index < list.size()) {
        auto load = [&] (const char* name) { return getDeviceProc(vkDevice, name); };
        auto getQueue      = reinterpret_cast<PFN_vkGetDeviceQueue>(load("vkGetDeviceQueue"));
        auto createPool    = reinterpret_cast<PFN_vkCreateCommandPool>(load("vkCreateCommandPool"));
        auto destroyPool   = reinterpret_cast<PFN_vkDestroyCommandPool>(load("vkDestroyCommandPool"));
        auto allocate      = reinterpret_cast<PFN_vkAllocateCommandBuffers>(load("vkAllocateCommandBuffers"));
        auto begin         = reinterpret_cast<PFN_vkBeginCommandBuffer>(load("vkBeginCommandBuffer"));
        auto end           = reinterpret_cast<PFN_vkEndCommandBuffer>(load("vkEndCommandBuffer"));
        auto barrier       = reinterpret_cast<PFN_vkCmdPipelineBarrier>(load("vkCmdPipelineBarrier"));
        auto clear         = reinterpret_cast<PFN_vkCmdClearColorImage>(load("vkCmdClearColorImage"));
        auto createFence   = reinterpret_cast<PFN_vkCreateFence>(load("vkCreateFence"));
        auto destroyFence  = reinterpret_cast<PFN_vkDestroyFence>(load("vkDestroyFence"));
        auto waitFences    = reinterpret_cast<PFN_vkWaitForFences>(load("vkWaitForFences"));
        auto submit        = reinterpret_cast<PFN_vkQueueSubmit>(load("vkQueueSubmit"));

        if (getQueue && createPool && destroyPool && allocate && begin && end && barrier && clear && createFence && destroyFence && waitFences && submit) {
          VkQueue queue = VK_NULL_HANDLE;
          getQueue(vkDevice, g_vkSession.family, g_vkSession.index, &queue);
          VkCommandPoolCreateInfo poolInfo = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
          poolInfo.queueFamilyIndex = g_vkSession.family;
          VkCommandPool pool = VK_NULL_HANDLE;
          VkFence fence = VK_NULL_HANDLE;
          VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };

          if (queue && createPool(vkDevice, &poolInfo, nullptr, &pool) == VK_SUCCESS && createFence(vkDevice, &fenceInfo, nullptr, &fence) == VK_SUCCESS) {
            VkCommandBufferAllocateInfo allocInfo = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            allocInfo.commandPool = pool;
            allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            allocInfo.commandBufferCount = 1;
            VkCommandBuffer cmd = VK_NULL_HANDLE;

            if (allocate(vkDevice, &allocInfo, &cmd) == VK_SUCCESS) {
              VkCommandBufferBeginInfo beginInfo = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
              beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
              begin(cmd, &beginInfo);
              VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
              b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
              b.image = list[index].image;
              b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
              b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
              b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
              b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
              barrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
              VkClearColorValue magenta = { };
              magenta.float32[0] = 1.0f;
              magenta.float32[1] = 0.0f;
              magenta.float32[2] = 1.0f;
              magenta.float32[3] = 1.0f;
              VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
              clear(cmd, list[index].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &magenta, 1, &range);
              b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
              b.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
              b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
              b.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
              barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
              end(cmd);
              VkSubmitInfo submitInfo = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
              submitInfo.commandBufferCount = 1;
              submitInfo.pCommandBuffers = &cmd;
              VkResult submitted = VK_ERROR_UNKNOWN;
              bool locked = vrBackendRunWithQueueLocked([&] { submitted = submit(queue, 1, &submitInfo, fence); });
              cleared = locked && submitted == VK_SUCCESS && waitFences(vkDevice, 1, &fence, VK_TRUE, 1000000000ull) == VK_SUCCESS;
            }
          }

          if (fence)
            destroyFence(vkDevice, fence, nullptr);

          if (pool)
            destroyPool(vkDevice, pool, nullptr);
        }
      }

      XrSwapchainImageReleaseInfo release = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
      g_releaseImage(g_tintChain, &release);

      XrReferenceSpaceCreateInfo space = { XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
      space.poseInReferenceSpace.orientation.w = 1.0f;
      space.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;

      if (!cleared || XR_FAILED(g_createSpace(session, &space, &g_tintSpace))) {
        g_tintSpace = XR_NULL_HANDLE;
        Logger::info(cleared ? "VR: Frame Gen layer: the tint could not be placed (no view space)"
                             : "VR: Frame Gen layer: the tint could not be cleared (DXVK's queue lock not known yet, or Vulkan refused)");
        return false;
      }

      Logger::info(str::format("VR: Frame Gen layer: the tint is ready (a magenta square 1 m ahead, up-left, in the inserted frames only; swapchain format ", format, ")"));
      return true;
    }

    double nowMinus(const LARGE_INTEGER& from) {
      LARGE_INTEGER now, f;
      QueryPerformanceCounter(&now);
      QueryPerformanceFrequency(&f);
      return double(now.QuadPart - from.QuadPart) * 1000.0 / double(f.QuadPart);
    }

    void insertOff(const char* why, XrResult result) {
      g_fgDead = true;
      g_ins.on = false;
      Logger::warn(str::format("VR: Frame Gen layer: ", why, " returned ", int32_t(result), " on our inserted frame: inserting OFF for this session (pass-through only)"));
    }

    // 01/12 (L3): our two swapchains (the finished eye's size, an 8-bit sRGB format as OC's eyes are shown), the views at a display time
    std::atomic<bool> g_fgGenerated { true };
    PFN_xrLocateViews g_locateViews = nullptr;
    XrSwapchain g_genChain[2] = { XR_NULL_HANDLE, XR_NULL_HANDLE };
    std::vector<VkImage> g_genImages[2];
    uint32_t g_genWidth = 0, g_genHeight = 0;
    int64_t  g_genFormat = 0;
    bool     g_genBroken = false;
    XrTime   g_lastRealDisplay = 0;

    void skip(const char* reason) {
      static std::string last;
      g_ins.skipsBySituation[uint32_t(vrFrameGenStats().situation) & 3]++;

      if (g_ins.skipReasons.find(reason) == std::string::npos && g_ins.skipReasons.size() < 600)
        g_ins.skipReasons += std::string(g_ins.skipReasons.empty() ? "" : "; ") + reason;

      if (last != reason) {
        last = reason;
        Logger::info(str::format("VR: Frame Gen layer: a repeat instead of a generated frame: ", reason));
      }
    }

    bool makeChains(XrSession session, uint32_t width, uint32_t height) {
      if (g_genChain[0] != XR_NULL_HANDLE && g_genWidth == width && g_genHeight == height)
        return true;

      for (auto& chain : g_genChain) {
        if (chain != XR_NULL_HANDLE && g_destroySwapchain)
          g_destroySwapchain(chain);

        chain = XR_NULL_HANDLE;
      }

      uint32_t count = 0;
      g_enumFormats(session, 0, &count, nullptr);
      std::vector<int64_t> formats(count);

      if (!count || XR_FAILED(g_enumFormats(session, count, &count, formats.data())))
        return false;

      int64_t format = 0;

      for (int64_t want : { int64_t(VK_FORMAT_R8G8B8A8_SRGB), int64_t(VK_FORMAT_B8G8R8A8_SRGB) }) {
        for (int64_t f : formats)
          format = !format && f == want ? f : format;
      }

      if (!format)
        return false;

      for (uint32_t i = 0; i < 2; i++) {
        XrSwapchainCreateInfo info = { XR_TYPE_SWAPCHAIN_CREATE_INFO };
        info.usageFlags  = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        info.format      = format;
        info.sampleCount = 1;
        info.width = width;
        info.height = height;
        info.faceCount = info.arraySize = info.mipCount = 1;

        if (XR_FAILED(g_createSwapchain(session, &info, &g_genChain[i]))) {
          g_genChain[i] = XR_NULL_HANDLE;
          return false;
        }

        struct SwapchainImageVulkan { XrStructureType type; void* next; VkImage image; };
        uint32_t images = 0;
        g_enumImages(g_genChain[i], 0, &images, nullptr);
        std::vector<SwapchainImageVulkan> list(images, SwapchainImageVulkan { XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR, nullptr, VK_NULL_HANDLE });

        if (!images || XR_FAILED(g_enumImages(g_genChain[i], images, &images, reinterpret_cast<XrSwapchainImageBaseHeader*>(list.data()))))
          return false;

        g_genImages[i].clear();

        for (const auto& image : list)
          g_genImages[i].push_back(image.image);
      }

      g_genWidth = width;
      g_genHeight = height;
      g_genFormat = format;
      Logger::info(str::format("VR: Frame Gen layer L3: our two swapchains made (", width, "x", height, ", format ", format, ", ", g_genImages[0].size(), " images each)"));
      return true;
    }

    bool makeGenerated(XrSession session, XrTime displayTime, const KeptFrame& from, XrTime fromDisplay, XrCompositionLayerProjection& layer,
        XrCompositionLayerProjectionView views[2]) {
      if (!g_fgGenerated || g_genBroken)
        return false;

      if (from.projections.size() != 1 || from.views[0].size() != 2) {
        skip("OpenComposite's last frame has no two-view projection");
        return false;
      }

      if (!g_locateViews || !g_acquireImage || !g_waitImage || !g_releaseImage || !g_createSwapchain || !g_enumImages || !g_enumFormats) {
        skip("the runtime's view / swapchain calls are missing");
        return false;
      }

      uint32_t width = 0, height = 0;
      VkFormat eyeFormat = VK_FORMAT_UNDEFINED;

      if (!vrFrameGenEyeImage(width, height, eyeFormat)) {
        skip("no finished eye captured yet");
        return false;
      }

      if (!makeChains(session, width, height)) {
        g_genBroken = true;
        Logger::warn("VR: Frame Gen layer L3: our swapchains could not be made: repeats only this session");
        return false;
      }

      const XrCompositionLayerProjection& old = from.projections[0];
      XrViewLocateInfo locate = { XR_TYPE_VIEW_LOCATE_INFO };
      locate.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
      locate.displayTime = displayTime;
      locate.space = old.space;
      XrViewState viewState = { XR_TYPE_VIEW_STATE };
      XrView located[2] = { { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
      uint32_t count = 0;

      if (XR_FAILED(g_locateViews(session, &locate, &viewState, 2, &count, located)) || count != 2
       || !(viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) || !(viewState.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT)) {
        skip("the headset's views at the new display time are not known");
        return false;
      }

      VrFgRequest request;

      for (uint32_t i = 0; i < 2; i++) {
        const XrCompositionLayerProjectionView& was = from.views[0][i];
        auto fill = [] (VrFgView& v, const XrPosef& pose, const XrFovf& fov) {
          v.orientation[0] = pose.orientation.x; v.orientation[1] = pose.orientation.y; v.orientation[2] = pose.orientation.z; v.orientation[3] = pose.orientation.w;
          v.position[0] = pose.position.x; v.position[1] = pose.position.y; v.position[2] = pose.position.z;
          v.fov[0] = fov.angleLeft; v.fov[1] = fov.angleRight; v.fov[2] = fov.angleUp; v.fov[3] = fov.angleDown;
        };
        fill(request.oldViews[i], was.pose, was.fov);
        fill(request.newViews[i], located[i].pose, located[i].fov);
      }

      request.dtNs = int64_t(displayTime - fromDisplay);
      uint32_t index[2] = { };
      XrSwapchainImageAcquireInfo acquire = { XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
      XrSwapchainImageWaitInfo wait = { XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
      wait.timeout = 100000000;   // 100 ms
      bool acquired[2] = { };

      for (uint32_t i = 0; i < 2; i++) {
        acquired[i] = XR_SUCCEEDED(g_acquireImage(g_genChain[i], &acquire, &index[i]));

        if (!acquired[i] || XR_FAILED(g_waitImage(g_genChain[i], &wait)) || index[i] >= g_genImages[i].size()) {
          XrSwapchainImageReleaseInfo release = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };

          for (uint32_t k = 0; k <= i; k++) {
            if (acquired[k])
              g_releaseImage(g_genChain[k], &release);
          }

          skip("our swapchain's picture was not given in time");
          return false;
        }

        request.targets[i] = g_genImages[i][index[i]];
      }

      request.targetFormat = VkFormat(g_genFormat);
      request.targetWidth  = g_genWidth;
      request.targetHeight = g_genHeight;
      const char* reason = nullptr;
      bool ok = vrFrameGenRender(request, reason);

      // (released either way: a skipped one is left as it was and not shown; with DXVK's queue locked: the runtime may submit on it)
      XrSwapchainImageReleaseInfo release = { XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
      auto releaseBoth = [&] { g_releaseImage(g_genChain[0], &release); g_releaseImage(g_genChain[1], &release); };

      if (!vrBackendRunWithQueueLocked(releaseBoth))
        releaseBoth();

      if (!ok) {
        skip(reason ? reason : "the generator said no");
        return false;
      }

      VrFgStats stats = vrFrameGenStats();
      g_ins.bySituation[uint32_t(stats.situation) & 3]++;
      g_ins.speedSum += stats.speed;
      g_ins.yawSum += std::abs(stats.yawRate);
      g_ins.gpuMs = stats.gpuMs;

      layer = old;
      layer.next = nullptr;
      layer.viewCount = 2;

      for (uint32_t i = 0; i < 2; i++) {
        views[i] = { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW };
        views[i].pose = located[i].pose;
        views[i].fov  = located[i].fov;
        views[i].subImage.swapchain = g_genChain[i];
        views[i].subImage.imageRect.extent = { int32_t(g_genWidth), int32_t(g_genHeight) };
        views[i].subImage.imageArrayIndex = 0;
      }

      layer.views = views;

      if (++g_ins.generatedTotal == 1)
        Logger::info(str::format("VR: Frame Gen layer L3: the first generated pair made (", vrFrameGenSituationName(stats.situation), ", ", double(request.dtNs) * 1e-6,
          " ms after the finished frame, camera ", stats.speed, " m/s, turning ", stats.yawRate, " deg/s)"));

      return true;
    }

    // ===== 01/12 (Frame Gen V1/V2, d3d9.vrFrameGenVirtual): the VIRTUAL frame loop =====
    // OpenComposite's xrWaitFrame / xrBeginFrame / xrEndFrame no longer reach the runtime while it is on: the layer answers them (a display time
    // of its own, success, the layers recorded) and a fill thread of ours is the ONLY caller of the runtime's frame functions, once per headset
    // slot: OC's new frame as it is (its own poses), else (V2, d3d9.vrFrameGenVirtualGenerate, gameplay only) MODWVR's generated pair, else OC's
    // last frame again (its own pose: the runtime's usual reprojection). The game keeps its own rate (OC's wait only holds it when its last frame
    // is not shown yet: faster than the headset). Menus, Pip-Boy, loads, V.A.T.S. and any failure: plain pass-through (the thread stops at a
    // frame boundary, OC's calls go to the runtime again). OC never gets an error from us.
    std::atomic<bool> g_virtWanted { false }, g_virtGenerate { false }, g_gameplay { false };
    std::atomic<bool> g_virtDead { false };

    struct Virt {
      std::mutex              mutex;
      std::condition_variable cv;
      std::thread             thread;
      bool       running = false, stop = false, failed = false;
      // OC's side
      KeptFrame  pending;
      XrTime     pendingDisplay = 0;
      uint64_t   pendingSeq = 0, shownSeq = 0;
      bool       ocFrameVirtual = false;
      XrTime     ocGivenDisplay = 0;
      LARGE_INTEGER ocWaitReturn = { };
      double     ocWorkEma = 0.0;
      uint32_t   mismatchRow = 0;
      // the fill thread's last slot
      XrTime     lastDisplay = 0;
      XrDuration period = 0;
      bool       shouldRender = true;
      LARGE_INTEGER lastWaitReturn = { };
      // 5 s counts
      uint64_t   slots = 0, slotsNew = 0, slotsRepeat = 0, slotsGenerated = 0, ocFrames = 0, failures = 0, mismatches = 0, held = 0;
      double     waitToEndMs = 0.0, waitToEndMost = 0.0;
      LARGE_INTEGER since = { };
      DWORD      fillThread = 0, ocThread = 0;
    } g_virt;

    void fixPointers(KeptFrame& frame) {
      for (size_t i = 0; i < frame.projections.size(); i++)
        frame.projections[i].views = frame.views[i].data();
    }

    KeptFrame copyLayers(const XrFrameEndInfo* info) {
      KeptFrame kept;
      kept.valid = true;
      kept.blend = info->environmentBlendMode;

      for (uint32_t i = 0; i < info->layerCount && info->layers; i++) {
        const XrCompositionLayerBaseHeader* base = info->layers[i];

        if (!base)
          continue;

        if (base->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
          XrCompositionLayerProjection projection = *reinterpret_cast<const XrCompositionLayerProjection*>(base);
          std::vector<XrCompositionLayerProjectionView> views(projection.views, projection.views + projection.viewCount);

          for (auto& view : views)
            view.next = nullptr;

          projection.next = nullptr;
          kept.order.push_back({ 0, kept.projections.size() });
          kept.projections.push_back(projection);
          kept.views.push_back(std::move(views));
        } else if (base->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
          XrCompositionLayerQuad quad = *reinterpret_cast<const XrCompositionLayerQuad*>(base);
          quad.next = nullptr;
          kept.order.push_back({ 1, kept.quads.size() });
          kept.quads.push_back(quad);
        } else {
          kept.unknown = true;
        }
      }

      fixPointers(kept);
      return kept;
    }

    void fillFail(const char* what, XrResult result) {
      std::lock_guard<std::mutex> lock(g_virt.mutex);
      g_virt.failed = true;
      g_virt.failures++;
      g_virtDead = true;
      g_virt.cv.notify_all();
      Logger::warn(str::format("VR: Frame Gen virtual loop: the runtime's ", what, " returned ", int32_t(result), " on our fill thread: back to plain pass-through for this session"));
    }

    void fillLoop(XrSession session) {
      g_virt.fillThread = GetCurrentThreadId();
      Logger::info(str::format("VR: Frame Gen virtual loop: the fill thread ", g_virt.fillThread, " owns the runtime's frame calls now (OpenComposite's thread ",
        g_virt.ocThread, " gets ours)"));
      QueryPerformanceCounter(&g_virt.since);

      while (true) {
        {
          std::lock_guard<std::mutex> lock(g_virt.mutex);

          if (g_virt.stop || g_virt.failed)
            break;
        }

        XrFrameWaitInfo waitInfo = { XR_TYPE_FRAME_WAIT_INFO };
        XrFrameState state = { XR_TYPE_FRAME_STATE };
        XrResult result = g_waitFrame(session, &waitInfo, &state);
        LARGE_INTEGER waited;
        QueryPerformanceCounter(&waited);

        if (XR_FAILED(result))
          return fillFail("xrWaitFrame", result);

        XrFrameBeginInfo beginInfo = { XR_TYPE_FRAME_BEGIN_INFO };
        result = g_beginFrame(session, &beginInfo);

        if (XR_FAILED(result))
          return fillFail("xrBeginFrame", result);

        KeptFrame frame;
        XrTime frameDisplay = 0;
        bool fresh = false;

        {
          std::lock_guard<std::mutex> lock(g_virt.mutex);
          g_virt.lastDisplay = state.predictedDisplayTime;
          g_virt.period = state.predictedDisplayPeriod;
          g_virt.shouldRender = state.shouldRender;
          g_virt.lastWaitReturn = waited;

          if (g_virt.pendingSeq > g_virt.shownSeq) {
            g_virt.shownSeq = g_virt.pendingSeq;
            fresh = true;
          }

          frame = g_virt.pending;
          fixPointers(frame);
          frameDisplay = g_virt.pendingDisplay;
          g_virt.cv.notify_all();
        }

        // V2: an empty slot in gameplay gets MODWVR's generated pair (half mode); else OC's last frame again
        XrCompositionLayerProjection generated = { XR_TYPE_COMPOSITION_LAYER_PROJECTION };
        XrCompositionLayerProjectionView generatedViews[2] = { { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW }, { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW } };
        bool made = !fresh && frame.valid && !frame.unknown && g_virtGenerate && g_gameplay && state.shouldRender
          && makeGenerated(session, state.predictedDisplayTime, frame, frameDisplay, generated, generatedViews);

        std::vector<const XrCompositionLayerBaseHeader*> layers;

        for (const auto& entry : frame.order) {
          if (entry.first == 0)
            layers.push_back(made ? reinterpret_cast<const XrCompositionLayerBaseHeader*>(&generated)
                                  : reinterpret_cast<const XrCompositionLayerBaseHeader*>(&frame.projections[entry.second]));
          else
            layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&frame.quads[entry.second]));
        }

        XrFrameEndInfo endInfo = { XR_TYPE_FRAME_END_INFO };
        endInfo.displayTime = state.predictedDisplayTime;
        endInfo.environmentBlendMode = frame.valid ? frame.blend : XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        endInfo.layerCount = state.shouldRender && frame.valid && !frame.unknown ? uint32_t(layers.size()) : 0;
        endInfo.layers = endInfo.layerCount ? layers.data() : nullptr;

        // (with DXVK's queue locked, as OpenComposite's own end is: the runtime may submit on the session's queue)
        if (!vrBackendRunWithQueueLocked([&] { result = g_endFrame(session, &endInfo); }))
          result = g_endFrame(session, &endInfo);

        if (XR_FAILED(result))
          return fillFail("xrEndFrame", result);

        double ms = nowMinus(waited);
        bool report = false;

        {
          std::lock_guard<std::mutex> lock(g_virt.mutex);
          g_virt.slots++;
          (fresh ? g_virt.slotsNew : made ? g_virt.slotsGenerated : g_virt.slotsRepeat)++;
          g_virt.waitToEndMs += ms;
          g_virt.waitToEndMost = std::max(g_virt.waitToEndMost, ms);
          report = nowMinus(g_virt.since) >= 5000.0;
        }

        if (made)
          g_ins.generated++;

        if (report) {
          std::lock_guard<std::mutex> lock(g_virt.mutex);
          double secs = nowMinus(g_virt.since) / 1000.0;
          std::string situations;
          static const char* const Names[4] = { "on foot", "car 1st person", "car 3rd person", "aircraft" };

          for (uint32_t k = 0; k < 4; k++) {
            if (g_ins.bySituation[k] || g_ins.skipsBySituation[k])
              situations += str::format(" | ", Names[k], ": generated ", double(g_ins.bySituation[k]) / secs, "/s, skips ", g_ins.skipsBySituation[k]);
          }

          Logger::info(str::format("VR: Frame Gen virtual loop: in ", secs, " s OpenComposite's real frames ", g_virt.ocFrames, " (", double(g_virt.ocFrames) / secs,
            "/s; held as faster than the headset ", g_virt.held, "); headset slots ", g_virt.slots, " (", double(g_virt.slots) / secs, "/s): new ", g_virt.slotsNew,
            ", repeated ", g_virt.slotsRepeat, ", generated ", g_virt.slotsGenerated, "; fill thread wait -> end ", g_virt.slots ? g_virt.waitToEndMs / double(g_virt.slots) : 0.0,
            " ms average (longest ", g_virt.waitToEndMost, "); failures ", g_virt.failures, ", display time mismatches ", g_virt.mismatches,
            "; OC's frame work ", g_virt.ocWorkEma, " ms; ", g_gameplay ? "gameplay" : "not gameplay", g_virtGenerate ? str::format("; V2 GPU ", g_ins.gpuMs, " ms per pair") : std::string(),
            situations, g_ins.skipReasons.empty() ? std::string() : std::string("; skip reasons: ") + g_ins.skipReasons));
          QueryPerformanceCounter(&g_virt.since);
          g_virt.slots = g_virt.slotsNew = g_virt.slotsRepeat = g_virt.slotsGenerated = g_virt.ocFrames = g_virt.held = g_virt.mismatches = 0;
          g_virt.waitToEndMs = g_virt.waitToEndMost = 0.0;
          g_ins.skipReasons.clear();

          for (uint32_t k = 0; k < 4; k++)
            g_ins.bySituation[k] = g_ins.skipsBySituation[k] = 0;
        }
      }

      Logger::info(str::format("VR: Frame Gen virtual loop: the fill thread ", g_virt.fillThread, " ends"));
    }

    void stopFill(const char* why) {
      {
        std::lock_guard<std::mutex> lock(g_virt.mutex);

        if (!g_virt.running)
          return;

        g_virt.stop = true;
        g_virt.cv.notify_all();
      }

      if (g_virt.thread.joinable())
        g_virt.thread.join();

      std::lock_guard<std::mutex> lock(g_virt.mutex);
      g_virt.running = false;
      g_virt.ocFrameVirtual = false;
      Logger::info(str::format("VR: Frame Gen virtual loop: off (", why, "): OpenComposite's frame calls go to the runtime again"));
    }

    void startFill(XrSession session) {
      std::lock_guard<std::mutex> lock(g_virt.mutex);
      g_virt.stop = false;
      g_virt.failed = false;
      g_virt.running = true;
      g_virt.ocThread = GetCurrentThreadId();
      // what the first slots show until OC's first frame through us: its last pass-through frame
      g_virt.pending = g_kept;
      fixPointers(g_virt.pending);
      g_virt.pendingDisplay = g_lastRealDisplay;
      g_virt.shownSeq = g_virt.pendingSeq;
      g_virt.lastDisplay = g_fl.lastDisplay;
      g_virt.period = g_fl.lastPeriod;
      QueryPerformanceCounter(&g_virt.lastWaitReturn);
      g_virt.thread = std::thread([session] { fillLoop(session); });
    }

    // OC's xrWaitFrame answered by us: a display time on the fill thread's clock, after the game's expected work
    XrResult virtualWait(XrFrameState* state) {
      std::unique_lock<std::mutex> lock(g_virt.mutex);

      // faster than the headset: its last frame not shown yet - held until it is (at most 50 ms)
      if (g_virt.pendingSeq > g_virt.shownSeq) {
        g_virt.held++;
        g_virt.cv.wait_for(lock, std::chrono::milliseconds(50), [] { return g_virt.pendingSeq <= g_virt.shownSeq || g_virt.stop || g_virt.failed; });
      }

      const XrDuration period = g_virt.period > 0 ? g_virt.period : 8333333;
      const double P = double(period) * 1e-6;
      const double elapsed = nowMinus(g_virt.lastWaitReturn);
      const double work = g_virt.ocWorkEma > 0.0 ? g_virt.ocWorkEma : P;
      const int64_t n = std::max<int64_t>(1, int64_t(std::ceil((elapsed + work) / P)));
      const XrTime display = g_virt.lastDisplay + n * period;

      if (state) {
        state->predictedDisplayTime   = display;
        state->predictedDisplayPeriod = period;
        state->shouldRender           = g_virt.shouldRender;
      }

      g_virt.ocGivenDisplay = display;
      g_virt.ocFrameVirtual = true;
      QueryPerformanceCounter(&g_virt.ocWaitReturn);
      return XR_SUCCESS;
    }

    // OC's xrEndFrame of a frame we answered: recorded (and checked: its display time must be the one we gave)
    void virtualEnd(const XrFrameEndInfo* info) {
      KeptFrame kept = copyLayers(info);
      std::lock_guard<std::mutex> lock(g_virt.mutex);
      double work = nowMinus(g_virt.ocWaitReturn);
      g_virt.ocWorkEma = g_virt.ocWorkEma > 0.0 ? g_virt.ocWorkEma + (work - g_virt.ocWorkEma) * 0.1 : work;

      if (info->displayTime != g_virt.ocGivenDisplay) {
        g_virt.mismatches++;

        if (++g_virt.mismatchRow == 30) {
          g_virtDead = true;
          Logger::warn(str::format("VR: Frame Gen virtual loop: OpenComposite ended 30 frames in a row at another display time than ours (",
            info->displayTime, " against ", g_virt.ocGivenDisplay, "): back to plain pass-through for this session"));
        }
      } else {
        g_virt.mismatchRow = 0;
      }

      g_virt.pending = std::move(kept);
      fixPointers(g_virt.pending);
      g_virt.pendingDisplay = info->displayTime;
      g_virt.pendingSeq++;
      g_virt.ocFrames++;
      g_virt.ocFrameVirtual = false;
      g_virt.cv.notify_all();
      g_kept = g_virt.pending;
      fixPointers(g_kept);
      g_lastRealDisplay = info->displayTime;
    }

    // At OC's wait (a frame boundary): the mode for its next frame
    bool virtualMode(XrSession session) {
      if (!g_fgLayer || session != g_session || !g_beginFrame || !g_endFrame)
        return false;

      bool want = g_virtWanted && !g_virtDead && g_gameplay && g_kept.valid && !g_kept.unknown;

      if (g_virt.running && (!want || g_virt.failed))
        stopFill(g_virt.failed || g_virtDead ? "a failure" : !g_gameplay ? "a menu, the Pip-Boy, a load or V.A.T.S." : "switched off");

      if (!g_virt.running && want)
        startFill(session);

      return g_virt.running;
    }

    // One frame of ours before OC's: wait, begin, OC's last layers again (their own poses), end
    void insertFrame(XrSession session) {
      LARGE_INTEGER start;
      QueryPerformanceCounter(&start);
      XrFrameWaitInfo waitInfo = { XR_TYPE_FRAME_WAIT_INFO };
      XrFrameState state = { XR_TYPE_FRAME_STATE };
      XrResult result = g_waitFrame(session, &waitInfo, &state);

      if (XR_FAILED(result))
        return insertOff("xrWaitFrame", result);

      XrFrameBeginInfo beginInfo = { XR_TYPE_FRAME_BEGIN_INFO };
      result = g_beginFrame(session, &beginInfo);

      if (XR_FAILED(result))
        return insertOff("xrBeginFrame", result);

      if (g_fgTint && !g_tintTried)
        g_tintReady = makeTint(session);

      // 01/12 (L3): MODWVR's generated pair for this display time; else OC's last layers again (a repeat)
      XrCompositionLayerProjection generated = { XR_TYPE_COMPOSITION_LAYER_PROJECTION };
      XrCompositionLayerProjectionView generatedViews[2] = { { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW }, { XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW } };
      bool made = state.shouldRender && makeGenerated(session, state.predictedDisplayTime, g_kept, g_lastRealDisplay, generated, generatedViews);

      std::vector<const XrCompositionLayerBaseHeader*> layers;

      for (const auto& entry : g_kept.order) {
        if (entry.first == 0)
          layers.push_back(made ? reinterpret_cast<const XrCompositionLayerBaseHeader*>(&generated)
                                : reinterpret_cast<const XrCompositionLayerBaseHeader*>(&g_kept.projections[entry.second]));
        else
          layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&g_kept.quads[entry.second]));
      }

      if (made)
        g_ins.generated++;
      else
        g_ins.repeats++;

      XrCompositionLayerQuad tint = { XR_TYPE_COMPOSITION_LAYER_QUAD };

      if (g_fgTint && g_tintReady) {
        tint.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
        tint.space = g_tintSpace;
        tint.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        tint.subImage.swapchain = g_tintChain;
        tint.subImage.imageRect.extent = { 64, 64 };
        tint.pose.orientation.w = 1.0f;
        tint.pose.position = { -0.12f, 0.10f, -1.0f };
        tint.size = { 0.05f, 0.05f };
        layers.push_back(reinterpret_cast<const XrCompositionLayerBaseHeader*>(&tint));
      }

      XrFrameEndInfo endInfo = { XR_TYPE_FRAME_END_INFO };
      endInfo.displayTime = state.predictedDisplayTime;
      endInfo.environmentBlendMode = g_kept.blend;
      endInfo.layerCount = state.shouldRender ? uint32_t(layers.size()) : 0;
      endInfo.layers = endInfo.layerCount ? layers.data() : nullptr;

      // (with DXVK's queue locked, as OpenComposite's own end is: the runtime may submit on the session's queue)
      if (!vrBackendRunWithQueueLocked([&] { result = g_endFrame(session, &endInfo); }))
        result = g_endFrame(session, &endInfo);

      if (XR_FAILED(result))
        return insertOff("xrEndFrame", result);

      double ms = nowMinus(start);
      g_ins.insertedSinceEnd += ms;
      g_ins.inserted++;
      g_ins.insertedTotal++;
      g_ins.insertMs += ms;
      g_ins.insertMsMost = std::max(g_ins.insertMsMost, ms);

      if (g_ins.insertedTotal == 1)
        Logger::info(str::format("VR: Frame Gen layer L2: the first inserted frame accepted by the runtime: display time ", state.predictedDisplayTime, ", ", endInfo.layerCount,
          " layer(s) (OC's last ones with their own poses", g_fgTint && g_tintReady ? ", + the tint" : "", "), on thread ", GetCurrentThreadId()));
    }

    // Before OC's wait is passed on: the game's cost of a frame (OC's last end to this wait, plus its wait -> end); over 0.95 of a headset
    // frame one frame of ours goes in first (half rate), under 0.8 no more (pass-through)
    void maybeInsert(XrSession session) {
      if (!g_fgLayer || !g_fgGenerate || g_fgDead || session != g_session || !g_beginFrame || !g_endFrame || !g_ins.ocEndReturn.QuadPart || g_fl.lastPeriod <= 0)
        return;

      // 01/12 (the 2ff5 log: the trigger read 6.5 ms while OC ended 50-69 frames a second - it left out OC's wait): the game's real frame
      // = the time from OC's last end to its end before (what it took to make one frame), less the time our insertion held it
      double period = double(g_fl.lastPeriod) * 1e-6;
      double real = g_ins.lastInterval;
      g_ins.costEma = real > 0.0 ? (g_ins.costEma > 0.0 ? g_ins.costEma + (real - g_ins.costEma) * 0.1 : real) : g_ins.costEma;
      bool was = g_ins.on;

      // on when the game cannot keep the headset's rate (over 1.15 frames), off when it can with room (under 0.95)
      if (!g_ins.on && g_ins.costEma > 1.15 * period)
        g_ins.on = true;
      else if (g_ins.on && g_ins.costEma < 0.95 * period)
        g_ins.on = false;

      if (was != g_ins.on)
        Logger::info(str::format("VR: Frame Gen layer: inserting ", g_ins.on ? "ON" : "off", " (OpenComposite's frame ", g_ins.costEma, " ms average, last ", real,
          " ms, less our insertion; the headset's ", period, " ms)"));

      if (g_ins.on) {
        if (g_kept.valid && !g_kept.unknown && !g_kept.order.empty())
          insertFrame(session);
        else
          g_ins.skippedNoFrame++;
      }

      if (!g_ins.since.QuadPart) {
        QueryPerformanceCounter(&g_ins.since);
      } else if (nowMinus(g_ins.since) >= 5000.0) {
        double secs = nowMinus(g_ins.since) / 1000.0;
        std::string situations;
        static const char* const Names[4] = { "on foot", "car 1st person", "car 3rd person", "aircraft" };

        for (uint32_t k = 0; k < 4; k++) {
          if (g_ins.bySituation[k] || g_ins.skipsBySituation[k])
            situations += str::format(" | ", Names[k], ": generated ", double(g_ins.bySituation[k]) / secs, "/s, skips ", g_ins.skipsBySituation[k]);
        }

        Logger::info(str::format("VR: Frame Gen layer: in ", secs, " s real ", g_ins.real, " (", double(g_ins.real) / secs, "/s), inserted ", g_ins.inserted, " (",
          double(g_ins.inserted) / secs, "/s): generated ", g_ins.generated, " (", double(g_ins.generated) / secs, "/s), repeats ", g_ins.repeats, ", dropped 0, skipped (no frame kept) ",
          g_ins.skippedNoFrame, "; OC's frame ", g_ins.costEma, " ms (headset ", period, " ms), inserting ", g_ins.on ? "on" : "off", "; GPU ", g_ins.gpuMs,
          " ms per generated pair; camera speed ", g_ins.generated ? g_ins.speedSum / double(g_ins.generated) : 0.0, " m/s, turn ",
          g_ins.generated ? g_ins.yawSum / double(g_ins.generated) : 0.0, " deg/s (averages)", situations,
          g_ins.skipReasons.empty() ? std::string() : std::string("; skip reasons: ") + g_ins.skipReasons));
        QueryPerformanceCounter(&g_ins.since);
        g_ins.inserted = g_ins.real = g_ins.skippedNoFrame = g_ins.generated = g_ins.repeats = 0;
        g_ins.insertMs = g_ins.insertMsMost = g_ins.speedSum = g_ins.yawSum = 0.0;
        g_ins.skipReasons.clear();

        for (uint32_t k = 0; k < 4; k++)
          g_ins.bySituation[k] = g_ins.skipsBySituation[k] = 0;
      }
    }

    // OC's layers kept after its end (projection and quad only; another kind = no insertion until it goes)
    void keepFrame(const XrFrameEndInfo* info, const LARGE_INTEGER& now) {
      KeptFrame kept;
      kept.valid = true;
      kept.blend = info->environmentBlendMode;

      for (uint32_t i = 0; i < info->layerCount && info->layers; i++) {
        const XrCompositionLayerBaseHeader* base = info->layers[i];

        if (!base)
          continue;

        if (base->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
          XrCompositionLayerProjection projection = *reinterpret_cast<const XrCompositionLayerProjection*>(base);
          std::vector<XrCompositionLayerProjectionView> views(projection.views, projection.views + projection.viewCount);

          for (auto& view : views)
            view.next = nullptr;

          projection.next = nullptr;
          kept.order.push_back({ 0, kept.projections.size() });
          kept.projections.push_back(projection);
          kept.views.push_back(std::move(views));
        } else if (base->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
          XrCompositionLayerQuad quad = *reinterpret_cast<const XrCompositionLayerQuad*>(base);
          quad.next = nullptr;
          kept.order.push_back({ 1, kept.quads.size() });
          kept.quads.push_back(quad);
        } else {
          kept.unknown = true;
        }
      }

      g_kept = std::move(kept);

      for (size_t i = 0; i < g_kept.projections.size(); i++)
        g_kept.projections[i].views = g_kept.views[i].data();

      g_lastRealDisplay = info->displayTime;

      g_ins.real++;
      g_ins.lastWaitToEnd = g_fl.lastWaitReturn.QuadPart ? flMs(g_fl.lastWaitReturn, now) : 0.0;

      if (g_ins.ocEndReturn.QuadPart)
        g_ins.lastInterval = std::max(0.0, flMs(g_ins.ocEndReturn, now) - g_ins.insertedSinceEnd);

      g_ins.insertedSinceEnd = 0.0;
      g_ins.prevEndReturn = g_ins.ocEndReturn;
      g_ins.ocEndReturn = now;
    }

    XRAPI_ATTR XrResult XRAPI_CALL layerBeginFrame(XrSession session, const XrFrameBeginInfo* info) {
      // 01/12 (V1): a frame we answered: the runtime is not asked (our fill thread owns its frames)
      if (session == g_session && g_virt.ocFrameVirtual)
        return XR_SUCCESS;

      XrResult result = g_beginFrame(session, info);

      if (g_fgLayer && session == g_session) {
        std::lock_guard<std::mutex> lock(g_fl.mutex);
        g_fl.begins++;
        g_fl.beginThread = GetCurrentThreadId();

        if (XR_FAILED(result) || result == XR_FRAME_DISCARDED) {
          if (XR_FAILED(result))
            g_fl.failures++;

          static uint32_t told = 0;

          if (told++ < 10)
            Logger::info(str::format("VR: Frame Gen layer L1: xrBeginFrame returned ", int32_t(result), " (passed through)"));
        }
      }

      return result;
    }

    XRAPI_ATTR XrResult XRAPI_CALL layerEndFrame(XrSession session, const XrFrameEndInfo* info) {
      // 01/12 (V1): a frame we answered: recorded for the fill thread's next slot, success to OC
      if (session == g_session && info && g_virt.ocFrameVirtual) {
        virtualEnd(info);
        return XR_SUCCESS;
      }

      XrResult result = g_endFrame(session, info);

      if (g_fgLayer && session == g_session && info) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        std::lock_guard<std::mutex> lock(g_fl.mutex);
        g_fl.ends++;
        g_fl.totalEnds++;
        g_fl.endThread = GetCurrentThreadId();

        if (XR_FAILED(result)) {
          g_fl.failures++;
          static uint32_t told = 0;

          if (told++ < 10)
            Logger::info(str::format("VR: Frame Gen layer L1: xrEndFrame returned ", int32_t(result), " (passed through)"));
        }

        if (info->displayTime == g_fl.lastDisplay)
          g_fl.matched++;

        if (g_fl.lastWaitReturn.QuadPart) {
          double ms = flMs(g_fl.lastWaitReturn, now);
          g_fl.waitToEndMs += ms;
          g_fl.waitToEndMost = std::max(g_fl.waitToEndMost, ms);
        }

        bool depth = false;
        std::string layers;

        for (uint32_t i = 0; i < info->layerCount && info->layers; i++) {
          const XrCompositionLayerBaseHeader* base = info->layers[i];

          if (!base)
            continue;

          if (base->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
            auto projection = reinterpret_cast<const XrCompositionLayerProjection*>(base);

            for (uint32_t v = 0; v < projection->viewCount && projection->views; v++) {
              for (auto next = static_cast<const XrBaseInStructure*>(projection->views[v].next); next; next = next->next)
                depth = depth || next->type == XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR;
            }

            if (!g_fl.firstEndLogged && projection->views) {
              for (uint32_t v = 0; v < projection->viewCount; v++) {
                const XrCompositionLayerProjectionView& view = projection->views[v];
                layers += str::format(" | view ", v, ": swapchain ", uint64_t(view.subImage.swapchain), " rect ", view.subImage.imageRect.offset.x, ",",
                  view.subImage.imageRect.offset.y, " ", view.subImage.imageRect.extent.width, "x", view.subImage.imageRect.extent.height, " layer ", view.subImage.imageArrayIndex,
                  ", fov ", view.fov.angleLeft, " ", view.fov.angleRight, " ", view.fov.angleUp, " ", view.fov.angleDown, ", pose ", view.pose.position.x, " ",
                  view.pose.position.y, " ", view.pose.position.z);
              }
            }

            layers = str::format(" projection (", projection->viewCount, " views, flags ", uint64_t(projection->layerFlags), ")") + layers;
          } else {
            layers += str::format(" type ", int32_t(base->type));
          }
        }

        if (depth)
          g_fl.endsWithDepth++;

        if (!g_fl.firstEndLogged) {
          g_fl.firstEndLogged = true;
          Logger::info(str::format("VR: Frame Gen layer L1: the first xrEndFrame from OpenComposite (thread ", g_fl.endThread, "): display time ", info->displayTime,
            " (last waited ", g_fl.lastDisplay, "), blend ", int32_t(info->environmentBlendMode), ", ", info->layerCount, " layer(s):", layers,
            depth ? "; a depth layer is given" : "; NO depth layer"));
        }

        g_fl.lastEndDisplay = info->displayTime;
        flReport(now);

        // 01/12 (L2): OC's layers kept for an inserted frame
        if (XR_SUCCEEDED(result))
          keepFrame(info, now);
      }

      return result;
    }

    XRAPI_ATTR XrResult XRAPI_CALL layerCreateSession(XrInstance instance, const XrSessionCreateInfo* info, XrSession* session) {
      XrResult result = g_createSession(instance, info, session);

      // 01/12 (Frame Gen layer L1): the session's graphics binding (OpenComposite on DXVK: Vulkan expected)
      if (g_fgLayer && info) {
        std::string chain;

        for (auto next = static_cast<const XrBaseInStructure*>(info->next); next; next = next->next) {
          if (next->type == XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR) {
            struct VulkanBinding { XrStructureType type; const void* next; void* instance; void* physicalDevice; void* device; uint32_t queueFamilyIndex; uint32_t queueIndex; };
            auto vk = reinterpret_cast<const VulkanBinding*>(next);
            g_vkSession = { true, vk->instance, vk->physicalDevice, vk->device, vk->queueFamilyIndex, vk->queueIndex };
            chain += str::format(" Vulkan (device ", reinterpret_cast<uintptr_t>(vk->device), ", queue family ", vk->queueFamilyIndex, " index ", vk->queueIndex, ")");
          } else {
            chain += str::format(" type ", int32_t(next->type));
          }
        }

        Logger::info(str::format("VR: Frame Gen layer L1: xrCreateSession ", int32_t(result), ", graphics binding:", chain.empty() ? std::string(" none") : chain,
          " (thread ", GetCurrentThreadId(), ")"));

        // 01/12 (L2): a new session: what was kept of the old one is forgotten; the swapchain calls for the tint
        g_kept = KeptFrame();
        g_ins = InsertState();
        g_fgDead = false;
        g_tintTried = g_tintReady = false;
        g_tintChain = XR_NULL_HANDLE;
        g_tintSpace = XR_NULL_HANDLE;
        resolve(instance, "xrEnumerateSwapchainFormats", g_enumFormats);
        resolve(instance, "xrCreateSwapchain", g_createSwapchain);
        resolve(instance, "xrDestroySwapchain", g_destroySwapchain);
        resolve(instance, "xrEnumerateSwapchainImages", g_enumImages);
        resolve(instance, "xrAcquireSwapchainImage", g_acquireImage);
        resolve(instance, "xrWaitSwapchainImage", g_waitImage);
        resolve(instance, "xrReleaseSwapchainImage", g_releaseImage);
        resolve(instance, "xrLocateViews", g_locateViews);
        g_genChain[0] = g_genChain[1] = XR_NULL_HANDLE;
        g_genBroken = false;

        if (!g_createSpace)
          resolve(instance, "xrCreateReferenceSpace", g_createSpace);

        if (!g_destroySpace)
          resolve(instance, "xrDestroySpace", g_destroySpace);
      }

      if (XR_SUCCEEDED(result))
        setUpSession(*session, info);

      return result;
    }

    PFN_xrEndSession         g_endSession = nullptr;
    PFN_xrRequestExitSession g_requestExit = nullptr;

    XRAPI_ATTR XrResult XRAPI_CALL layerEndSession(XrSession session) {
      if (session == g_session)
        stopFill("the session ends");

      return g_endSession(session);
    }

    XRAPI_ATTR XrResult XRAPI_CALL layerRequestExitSession(XrSession session) {
      if (session == g_session)
        stopFill("the session is asked to exit");

      return g_requestExit(session);
    }

    XRAPI_ATTR XrResult XRAPI_CALL layerDestroySession(XrSession session) {
      if (session == g_session)
        stopFill("the session is destroyed");

      if (session == g_session) {
        g_kept = KeptFrame();
        g_ins.on = false;

        if (g_tintChain != XR_NULL_HANDLE && g_destroySwapchain)
          g_destroySwapchain(g_tintChain);

        if (g_tintSpace != XR_NULL_HANDLE && g_destroySpace)
          g_destroySpace(g_tintSpace);

        g_tintChain = XR_NULL_HANDLE;
        g_tintSpace = XR_NULL_HANDLE;

        for (auto& chain : g_genChain) {
          if (chain != XR_NULL_HANDLE && g_destroySwapchain)
            g_destroySwapchain(chain);

          chain = XR_NULL_HANDLE;
        }

        releaseSession();
      }

      return g_destroySession(session);
    }

    XRAPI_ATTR XrResult XRAPI_CALL layerWaitFrame(XrSession session, const XrFrameWaitInfo* info, XrFrameState* state) {
      // 01/12 (V1): the virtual loop answers OC's wait (the body tracking still located at the display time we give)
      if (virtualMode(session)) {
        XrResult virtualResult = virtualWait(state);

        if (state)
          locate(state->predictedDisplayTime);

        return virtualResult;
      }

      // 01/12 (L2): a frame of ours first, while the game is slower than the headset (not with the virtual loop wanted)
      if (!g_virtWanted)
        maybeInsert(session);

      XrResult result = g_waitFrame(session, info, state);

      // 01/12 (Frame Gen layer L1): counted and timed, passed through
      if (g_fgLayer && session == g_session) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        std::lock_guard<std::mutex> lock(g_fl.mutex);
        g_fl.waits++;
        g_fl.totalWaits++;
        g_fl.waitThread = GetCurrentThreadId();
        g_fl.lastWaitReturn = now;

        if (XR_FAILED(result)) {
          g_fl.failures++;
        } else if (state) {
          if (g_fl.lastDisplay && state->predictedDisplayPeriod > 0) {
            XrTime gap = state->predictedDisplayTime - g_fl.lastDisplay;

            if (gap > state->predictedDisplayPeriod + state->predictedDisplayPeriod / 2)
              g_fl.missed += uint64_t((gap + state->predictedDisplayPeriod / 2) / state->predictedDisplayPeriod) - 1;
          }

          g_fl.lastDisplay = state->predictedDisplayTime;
          g_fl.lastPeriod  = state->predictedDisplayPeriod;

          if (g_fl.totalWaits == 1)
            Logger::info(str::format("VR: Frame Gen layer L1: the first xrWaitFrame from OpenComposite (thread ", g_fl.waitThread, "): display time ",
              state->predictedDisplayTime, ", period ", double(state->predictedDisplayPeriod) * 1e-6, " ms, should render ", state->shouldRender ? 1 : 0));
        }

        flReport(now);
      }

      if (XR_SUCCEEDED(result) && session == g_session && state)
        locate(state->predictedDisplayTime);

      return result;
    }

    XRAPI_ATTR XrResult XRAPI_CALL layerDestroyInstance(XrInstance instance) {
      if (instance == g_instance) {
        releaseSession();
        g_instance = XR_NULL_HANDLE;
        g_hasFrame = false;
      }

      return g_destroyInstance(instance);
    }

    // Touch's paths (the OpenXR registry's /interaction_profiles/oculus/touch_controller) to the Frame's (Valve's page). The
    // extra is the cross-hand copy (the right X/Y as the left X/Y), dropped if the runtime refuses it
    struct FrameRemap {
      const char* touch;
      const char* frame;
      const char* extra;
    };

    constexpr FrameRemap FrameRemaps[] = {
      { "/user/hand/left/input/x/click",    "/user/hand/left/input/dpad_down/click", "/user/hand/right/input/x/click" },
      { "/user/hand/left/input/x/touch",    "/user/hand/left/input/dpad_down/touch", "/user/hand/right/input/x/touch" },
      { "/user/hand/left/input/y/click",    "/user/hand/left/input/dpad_up/click",   "/user/hand/right/input/y/click" },
      { "/user/hand/left/input/y/touch",    "/user/hand/left/input/dpad_up/touch",   "/user/hand/right/input/y/touch" },
      { "/user/hand/left/input/menu/click", "/user/hand/left/input/view/click",      nullptr },
      { "/user/hand/right/input/a/click",   "/user/hand/right/input/a/click",        nullptr },
      { "/user/hand/right/input/a/touch",   "/user/hand/right/input/a/touch",        nullptr },
      { "/user/hand/right/input/b/click",   "/user/hand/right/input/b/click",        nullptr },
      { "/user/hand/right/input/b/touch",   "/user/hand/right/input/b/touch",        nullptr },
    };

    // On both hands under the same name. Touch's thumbrest and system have no Frame input (the system buttons are the
    // runtime's) and are left out, as anything else not listed
    constexpr const char* FrameSameOnBoth[] = {
      "/input/squeeze/value", "/input/trigger/value", "/input/trigger/touch", "/input/thumbstick", "/input/thumbstick/x",
      "/input/thumbstick/y", "/input/thumbstick/click", "/input/thumbstick/touch", "/input/grip/pose", "/input/aim/pose",
      "/output/haptic",
    };

    /// The Frame's path for a Touch path, empty when the Frame has none; \c extra the cross-hand copy, if any
    std::string frameRemap(const std::string& touch, std::string& extra) {
      extra.clear();

      for (const FrameRemap& remap : FrameRemaps) {
        if (touch == remap.touch) {
          if (remap.extra)
            extra = remap.extra;

          return remap.frame;
        }
      }

      for (const char* hand : { "/user/hand/left", "/user/hand/right" }) {
        size_t length = std::strlen(hand);

        if (touch.compare(0, length, hand) != 0)
          continue;

        for (const char* same : FrameSameOnBoth) {
          if (touch.compare(length, std::string::npos, same) == 0)
            return touch;
        }
      }

      return std::string();
    }

    std::string pathString(XrInstance instance, XrPath path) {
      char buffer[XR_MAX_PATH_LENGTH + 1] = { };
      uint32_t count = 0;

      if (!g_pathToString || XR_FAILED(g_pathToString(instance, path, XR_MAX_PATH_LENGTH, &count, buffer)))
        return std::string();

      return std::string(buffer);   // the last byte stays 0
    }

    void suggestFrame(XrInstance instance, const XrInteractionProfileSuggestedBinding& touch) {
      std::vector<XrActionSuggestedBinding> base, full;
      std::string skipped;
      uint32_t skippedCount = 0;

      auto add = [instance] (std::vector<XrActionSuggestedBinding>& list, XrAction action, const std::string& path) {
        XrPath binding = XR_NULL_PATH;

        if (path.empty() || XR_FAILED(g_stringToPath(instance, path.c_str(), &binding)))
          return;

        for (const XrActionSuggestedBinding& b : list) {
          if (b.action == action && b.binding == binding)
            return;
        }

        list.push_back({ action, binding });
      };

      for (uint32_t i = 0; i < touch.countSuggestedBindings; i++) {
        const XrActionSuggestedBinding& b = touch.suggestedBindings[i];
        std::string path = pathString(instance, b.binding);
        std::string extra;
        std::string mapped = frameRemap(path, extra);

        if (mapped.empty()) {
          if (++skippedCount <= 6)
            skipped += (skipped.empty() ? "" : ", ") + (path.empty() ? std::string("?") : path);
          continue;
        }

        add(base, b.action, mapped);
        add(full, b.action, mapped);
        add(full, b.action, extra);
      }

      if (base.empty()) {
        if (g_frameLogs++ < 8)
          Logger::info(str::format("VR: Steam Frame: Touch's ", touch.countSuggestedBindings, " binding(s) have no Frame input, nothing suggested"));
        return;
      }

      // The profile the runtime took before first
      const int order[2] = { g_frameProfile == 1 ? 1 : 0, g_frameProfile == 1 ? 0 : 1 };

      for (int profile : order) {
        for (int withExtras = 1; withExtras >= 0; withExtras--) {
          const std::vector<XrActionSuggestedBinding>& list = withExtras ? full : base;

          if (!withExtras && full.size() == base.size())
            continue;

          XrInteractionProfileSuggestedBinding suggested = { XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING };
          suggested.interactionProfile     = g_framePaths[profile];
          suggested.countSuggestedBindings = uint32_t(list.size());
          suggested.suggestedBindings      = list.data();

          XrResult result = g_suggest(instance, &suggested);

          if (g_frameLogs++ < 8) {
            Logger::info(str::format("VR: Steam Frame: ", list.size(), " binding(s) suggested for ", FrameProfileNames[profile],
              " from Touch's ", touch.countSuggestedBindings, withExtras ? " (the right X/Y as the left X/Y)" : " (without the right X/Y)",
              skippedCount ? str::format(", ", skippedCount, " without a Frame input: ", skipped, skippedCount > 6 ? "..." : "") : std::string(),
              XR_SUCCEEDED(result) ? std::string(": the runtime accepted them") : str::format(": the runtime refused them (", int32_t(result), ")")));
          }

          if (XR_SUCCEEDED(result)) {
            g_frameProfile = profile;
            return;
          }
        }
      }

      if (g_frameLogs++ < 8)
        Logger::warn("VR: Steam Frame: no Frame profile was accepted; SteamVR's own Touch remapping stays");
    }

    XRAPI_ATTR XrResult XRAPI_CALL layerSuggestBindings(XrInstance instance, const XrInteractionProfileSuggestedBinding* bindings) {
      // The application's own suggestion first, its result unchanged
      XrResult result = g_suggest(instance, bindings);

      if (!g_hasFrame || !bindings || XR_FAILED(result))
        return result;

      if (bindings->interactionProfile == g_framePaths[0] || bindings->interactionProfile == g_framePaths[1]) {
        if (!g_frameAppOwn)
          Logger::info("VR: Steam Frame: the application suggests the Frame's bindings itself, the layer's are left out");

        g_frameAppOwn = true;
        return result;
      }

      if (bindings->interactionProfile == g_touchPath && !g_frameAppOwn && bindings->suggestedBindings) {
        try {
          suggestFrame(instance, *bindings);
        } catch (...) {
          Logger::warn("VR: Steam Frame: the Frame's bindings could not be made");
        }
      }

      return result;
    }

    XRAPI_ATTR XrResult XRAPI_CALL layerGetCurrentInteractionProfile(XrSession session, XrPath topLevelUserPath,
        XrInteractionProfileState* state) {
      XrResult result = g_currentProfile(session, topLevelUserPath, state);

      // OpenComposite knows no Frame profile ("Runtime unexpectedly returned an unknown interaction profile"): its Touch's
      // bindings are what the Frame's were made from, so it is told Touch
      if (XR_SUCCEEDED(result) && state && g_hasFrame && !g_frameAppOwn && g_touchPath != XR_NULL_PATH
       && state->interactionProfile != XR_NULL_PATH
       && (state->interactionProfile == g_framePaths[0] || state->interactionProfile == g_framePaths[1])) {
        state->interactionProfile = g_touchPath;

        if (!g_frameTold) {
          g_frameTold = true;
          Logger::info("VR: Steam Frame: the runtime uses the Frame's bindings; OpenComposite is told Touch's profile");
        }
      }

      return result;
    }

    XRAPI_ATTR XrResult XRAPI_CALL layerGetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function);

    XRAPI_ATTR XrResult XRAPI_CALL layerCreateInstance(const XrInstanceCreateInfo* info, const XrApiLayerCreateInfo* layerInfo,
        XrInstance* instance) {
      if (!layerInfo || !layerInfo->nextInfo || !info)
        return XR_ERROR_INITIALIZATION_FAILED;

      g_next = layerInfo->nextInfo->nextGetInstanceProcAddr;
      PFN_xrCreateApiLayerInstance nextCreate = layerInfo->nextInfo->nextCreateApiLayerInstance;

      XrApiLayerCreateInfo nextLayer = *layerInfo;
      nextLayer.nextInfo = layerInfo->nextInfo->next;

      // What the runtime offers
      bool body = false, fidelity = false, fullBody = false, frame = false;
      PFN_xrEnumerateInstanceExtensionProperties enumerate = nullptr;
      resolve(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties", enumerate);

      if (enumerate) {
        uint32_t count = 0;

        if (XR_SUCCEEDED(enumerate(nullptr, 0, &count, nullptr)) && count) {
          std::vector<XrExtensionProperties> extensions(count, XrExtensionProperties { XR_TYPE_EXTENSION_PROPERTIES });

          if (XR_SUCCEEDED(enumerate(nullptr, count, &count, extensions.data()))) {
            for (const XrExtensionProperties& e : extensions) {
              body     = body     || !std::strcmp(e.extensionName, XR_FB_BODY_TRACKING_EXTENSION_NAME);
              fidelity = fidelity || !std::strcmp(e.extensionName, FidelityExtension);
              fullBody = fullBody || !std::strcmp(e.extensionName, FullBodyExtension);
              frame    = frame    || !std::strcmp(e.extensionName, FrameExtension);
            }
          }
        }
      } else {
        body = true;
      }

      // 22/11: each only when asked (d3d9.vrBodyTracking, d3d9.vrSteamFrame)
      body  = body && g_enabled;
      frame = frame && g_frameWanted;

      std::vector<const char*> names(info->enabledExtensionNames, info->enabledExtensionNames + info->enabledExtensionCount);
      auto ask = [&names] (const char* extension) {
        for (const char* name : names) {
          if (!std::strcmp(name, extension))
            return;
        }

        names.push_back(extension);
      };

      if (body)
        ask(XR_FB_BODY_TRACKING_EXTENSION_NAME);

      if (body && fidelity)
        ask(FidelityExtension);

      if (body && fullBody)
        ask(FullBodyExtension);

      if (frame)
        ask(FrameExtension);

      XrInstanceCreateInfo asked = *info;
      asked.enabledExtensionCount = uint32_t(names.size());
      asked.enabledExtensionNames = names.data();

      XrResult result = nextCreate(&asked, &nextLayer, instance);

      if (XR_FAILED(result) && names.size() != info->enabledExtensionCount) {
        Logger::warn(str::format("VR: Body tracking: the instance refused the extensions the layer asked (", int32_t(result), "), made without",
          frame ? " (the Steam Frame's too)" : ""));
        body = fidelity = fullBody = frame = false;
        result = nextCreate(info, &nextLayer, instance);
      }

      if (XR_FAILED(result))
        return result;

      g_instance    = *instance;
      g_hasBody     = body;
      g_hasFidelity = body && fidelity;
      g_hasFullBody = body && fullBody;
      g_hasFrame    = false;
      g_frameProfile = -1;
      g_frameAppOwn = false;
      g_frameTold   = false;

      resolve(g_instance, "xrGetSystemProperties", g_systemProperties);
      resolve(g_instance, "xrCreateReferenceSpace", g_createSpace);
      resolve(g_instance, "xrDestroySpace", g_destroySpace);
      resolve(g_instance, "xrLocateSpace", g_locateSpace);

      if (frame) {
        resolve(g_instance, "xrStringToPath", g_stringToPath);
        resolve(g_instance, "xrPathToString", g_pathToString);

        g_touchPath = g_framePaths[0] = g_framePaths[1] = XR_NULL_PATH;
        g_hasFrame = g_stringToPath && g_pathToString
          && XR_SUCCEEDED(g_stringToPath(g_instance, TouchProfileName, &g_touchPath))
          && XR_SUCCEEDED(g_stringToPath(g_instance, FrameProfileNames[0], &g_framePaths[0]))
          && XR_SUCCEEDED(g_stringToPath(g_instance, FrameProfileNames[1], &g_framePaths[1]));
      }

      if (g_frameWanted) {
        if (g_hasFrame)
          Logger::info(str::format("VR: Steam Frame: ", FrameExtension, " enabled; Touch's bindings will be suggested for the Frame too"));
        else if (frame)
          Logger::warn("VR: Steam Frame: the profiles' paths could not be made, nothing done");
        else
          Logger::info(str::format("VR: Steam Frame: the runtime has no ", FrameExtension, ", nothing done"));
      }

      if (body) {
        resolve(g_instance, "xrCreateBodyTrackerFB", g_createTracker);
        resolve(g_instance, "xrDestroyBodyTrackerFB", g_destroyTracker);
        resolve(g_instance, "xrLocateBodyJointsFB", g_locateJoints);
      }

      if (g_hasFidelity)
        resolve(g_instance, "xrRequestBodyTrackingFidelityMETA", g_requestFidelity);

      Logger::info(str::format("VR: Body tracking: OpenXR instance of '", info->applicationInfo.applicationName, "' (",
        info->enabledExtensionCount, " extension(s) asked by it), ", body ? "XR_FB_body_tracking asked" : g_enabled ? "no body tracking in the runtime" : "body tracking off",
        g_hasFidelity ? ", high fidelity offered" : "", g_hasFullBody ? ", the full body (legs) asked" : ", no full body (legs) offered"));
      return result;
    }

    XRAPI_ATTR XrResult XRAPI_CALL layerGetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function) {
      if (!name || !function)
        return XR_ERROR_VALIDATION_FAILURE;

      if (!std::strcmp(name, "xrGetInstanceProcAddr")) {
        *function = reinterpret_cast<PFN_xrVoidFunction>(&layerGetInstanceProcAddr);
        return XR_SUCCESS;
      }

      if (!g_next)
        return XR_ERROR_HANDLE_INVALID;

      XrResult result = g_next(instance, name, function);

      if (XR_FAILED(result) || !*function)
        return result;

      if (!std::strcmp(name, "xrCreateSession")) {
        g_createSession = reinterpret_cast<PFN_xrCreateSession>(*function);
        *function = reinterpret_cast<PFN_xrVoidFunction>(&layerCreateSession);
      } else if (!std::strcmp(name, "xrDestroySession")) {
        g_destroySession = reinterpret_cast<PFN_xrDestroySession>(*function);
        *function = reinterpret_cast<PFN_xrVoidFunction>(&layerDestroySession);
      } else if (!std::strcmp(name, "xrWaitFrame")) {
        g_waitFrame = reinterpret_cast<PFN_xrWaitFrame>(*function);
        *function = reinterpret_cast<PFN_xrVoidFunction>(&layerWaitFrame);
      } else if (g_fgLayer && !std::strcmp(name, "xrEndSession")) {
        g_endSession = reinterpret_cast<PFN_xrEndSession>(*function);
        *function = reinterpret_cast<PFN_xrVoidFunction>(&layerEndSession);
      } else if (g_fgLayer && !std::strcmp(name, "xrRequestExitSession")) {
        g_requestExit = reinterpret_cast<PFN_xrRequestExitSession>(*function);
        *function = reinterpret_cast<PFN_xrVoidFunction>(&layerRequestExitSession);
      } else if (g_fgLayer && !std::strcmp(name, "xrBeginFrame")) {
        g_beginFrame = reinterpret_cast<PFN_xrBeginFrame>(*function);
        *function = reinterpret_cast<PFN_xrVoidFunction>(&layerBeginFrame);
      } else if (g_fgLayer && !std::strcmp(name, "xrEndFrame")) {
        g_endFrame = reinterpret_cast<PFN_xrEndFrame>(*function);
        *function = reinterpret_cast<PFN_xrVoidFunction>(&layerEndFrame);
      } else if (!std::strcmp(name, "xrDestroyInstance")) {
        g_destroyInstance = reinterpret_cast<PFN_xrDestroyInstance>(*function);
        *function = reinterpret_cast<PFN_xrVoidFunction>(&layerDestroyInstance);
      } else if (g_frameWanted && !std::strcmp(name, "xrSuggestInteractionProfileBindings")) {
        g_suggest = reinterpret_cast<PFN_xrSuggestInteractionProfileBindings>(*function);
        *function = reinterpret_cast<PFN_xrVoidFunction>(&layerSuggestBindings);
      } else if (g_frameWanted && !std::strcmp(name, "xrGetCurrentInteractionProfile")) {
        g_currentProfile = reinterpret_cast<PFN_xrGetCurrentInteractionProfile>(*function);
        *function = reinterpret_cast<PFN_xrVoidFunction>(&layerGetCurrentInteractionProfile);
      }

      return result;
    }

  }


  void vrBodyTrackingPrepare(bool enabled, bool steamFrame) {
    g_enabled     = enabled;
    g_frameWanted = steamFrame;

    if (!enabled)
      Logger::info("VR: Body tracking: off (d3d9.vrBodyTracking)");

    if (!steamFrame)
      Logger::info("VR: Steam Frame: off (d3d9.vrSteamFrame)");

    // 22/11: the layer is loaded for either (01/12: or for the Frame Gen layer)
    if (!enabled && !steamFrame && !g_fgLayer)
      return;

    // The manifest next to the DLL, the DLL itself the layer's library
    wchar_t module[MAX_PATH] = { };
    HMODULE self = nullptr;

    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
          reinterpret_cast<LPCWSTR>(&vrBodyTrackingPrepare), &self)
     || !GetModuleFileNameW(self, module, MAX_PATH)) {
      Logger::warn("VR: Body tracking: the DLL's own path is unknown, not tracked");
      return;
    }

    std::wstring folder = vrModuleDirectory() + L"fnvvr\\openxr-layer";
    CreateDirectoryW((vrModuleDirectory() + L"fnvvr").c_str(), nullptr);
    CreateDirectoryW(folder.c_str(), nullptr);

    std::string manifest = std::string("{\n  \"file_format_version\": \"1.0.0\",\n  \"api_layer\": {\n")
      + "    \"name\": \"" + LayerName + "\",\n"
      + "    \"library_path\": \"" + jsonEscaped(utf8(module)) + "\",\n"
      + "    \"api_version\": \"1.0\",\n    \"implementation_version\": \"1\",\n"
      + "    \"description\": \"FNVVR: the headset's body tracking for the player's body\",\n"
      + "    \"functions\": { \"xrNegotiateLoaderApiLayerInterface\": \"fnvvr_xrNegotiateLoaderApiLayerInterface\" }\n  }\n}\n";

    std::wstring path = folder + L"\\XrApiLayer_fnvvr_body.json";
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    bool ok = file != INVALID_HANDLE_VALUE && WriteFile(file, manifest.data(), DWORD(manifest.size()), &written, nullptr)
      && written == manifest.size();

    if (file != INVALID_HANDLE_VALUE)
      CloseHandle(file);

    if (!ok) {
      Logger::warn("VR: Body tracking: the layer's manifest could not be written, not tracked");
      return;
    }

    // Added to what is already asked
    auto append = [] (const wchar_t* name, const std::wstring& value, wchar_t separator) {
      wchar_t old[4096] = { };
      DWORD length = GetEnvironmentVariableW(name, old, 4096);
      std::wstring joined = length && length < 4096 ? std::wstring(old) + separator + value : value;
      SetEnvironmentVariableW(name, joined.c_str());
    };

    append(L"XR_API_LAYER_PATH", folder, L';');
    append(L"XR_ENABLE_API_LAYERS", std::wstring(LayerName, LayerName + sizeof(LayerName) - 1), L';');
    Logger::info(str::format("VR: Body tracking: OpenXR's loader asked to load the layer ", LayerName, " (", utf8(path), ")"));
  }


  void vrSetFrameGenLayerGenerate(bool on, const char* by) {
    g_fgGenerate = on;
    Logger::info(str::format("VR: Frame Gen layer L2: inserted frames ", on ? (g_fgLayer ? "ON" : "asked, but the layer is off (d3d9.vrFrameGenLayer at the start)") : "off",
      " (", by, ")"));
  }

  bool vrFrameGenLayerGenerate() {
    return g_fgGenerate;
  }

  void vrSetFrameGenVirtual(bool on) {
    g_virtWanted = on;
    Logger::info(on ? "VR: Frame Gen virtual loop: ON (d3d9.vrFrameGenVirtual): our fill thread owns the runtime's frames in gameplay, OpenComposite's frame calls answered by the layer"
                    : "VR: Frame Gen virtual loop: off (d3d9.vrFrameGenVirtual)");
  }

  void vrSetFrameGenVirtualGenerate(bool on, const char* by) {
    g_virtGenerate = on;
    Logger::info(str::format("VR: Frame Gen V2: MODWVR's generated frames in the empty slots ", on ? "ON (half mode, gameplay only)" : "off", " (", by, ")"));
  }

  bool vrFrameGenVirtualGenerate() {
    return g_virtGenerate;
  }

  void vrFrameGenSetGameplay(bool gameplay) {
    g_gameplay = gameplay;
  }


  bool vrFrameGenGameplay() {
    return g_gameplay;
  }


  namespace {
    std::atomic<uint32_t> g_gameplayWhy { 0 };
    std::atomic<bool>     g_gameplayBullet { false };
    thread_local char     g_whyText[200];
  }

  void vrFrameGenSetGameplayWhy(uint32_t state, bool bulletTime) {
    g_gameplayWhy = state;
    g_gameplayBullet = bulletTime;
  }


  const char* vrFrameGenGameplayWhy() {
    // (VrGameStateKind: 0 unknown, 1 main menu, 2 loading, 3 menu, 4 Pip-Boy, 5 in game; bits 8-15 the state's why bits, 16+ the live menu id)
    static const char* const Names[6] = { "game state unknown", "the main menu", "a load", "a menu", "the Pip-Boy", "in game" };
    uint32_t why = g_gameplayWhy;
    uint32_t bits = (why >> 8) & 0xFF, menu = why >> 16;
    std::snprintf(g_whyText, sizeof(g_whyText), "not gameplay: %s%s (menu mode %u, live Pip-Boy flag %u, pause object %u, live menu %u id 0x%X, Pip-Boy shown %u)",
      g_gameplayBullet ? "bullet time, " : "", Names[std::min<uint32_t>(why & 0xFF, 5)], bits & 1, (bits >> 1) & 1, (bits >> 2) & 1, (bits >> 3) & 1, menu, (bits >> 4) & 1);
    return g_whyText;
  }


  void vrSetFrameGenLayerGenerated(bool on) {
    g_fgGenerated = on;
    Logger::info(str::format("VR: Frame Gen layer L3: MODWVR's generated frames ", on ? "ON (the inserted frames made by his depth reprojection; repeats where it cannot)"
      : "off (the inserted frames are repeats)", " (d3d9.vrFrameGenLayerGenerated)"));
  }


  void vrSetFrameGenLayerTint(bool on) {
    g_fgTint = on;

    if (on)
      Logger::info("VR: Frame Gen layer: the tint is on (a magenta square in the inserted frames, d3d9.vrFrameGenLayerTint)");
  }


  void vrSetFrameGenLayer(bool on) {
    g_fgLayer = on;
    Logger::info(on ? "VR: Frame Gen layer: stage L1 on (d3d9.vrFrameGenLayer): our OpenXR layer passes OpenComposite's xrWaitFrame / xrBeginFrame / xrEndFrame through untouched and logs them"
                    : "VR: Frame Gen layer: off (d3d9.vrFrameGenLayer)");
  }


  namespace {
    std::atomic<bool> g_cameraTracking { true };
  }

  void vrSetBodyCameraTracking(bool on, const char* by) {
    g_cameraTracking = on;
    Logger::info(str::format("VR: Body: Camera Tracking ", on ? "ON: the body is the headset's own body tracking when it gives one (inside-out, Virtual Desktop)"
      : "OFF: the headset's body tracking is not used; the body is solved from the headset and the controllers (MODWVR 1.2's default)", " (", by, ")"));
  }

  bool vrBodyCameraTracking() {
    return g_cameraTracking;
  }


  bool vrTrackedBody(VrTrackedBody& body) {
    std::lock_guard<std::mutex> lock(g_lock);
    body = g_body;
    return g_body.valid;
  }

}


extern "C" XRAPI_ATTR XrResult XRAPI_CALL fnvvr_xrNegotiateLoaderApiLayerInterface(const XrNegotiateLoaderInfo* loaderInfo,
    const char* layerName, XrNegotiateApiLayerRequest* request) {
  using namespace dxvk;

  if (!loaderInfo || !request || loaderInfo->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO
   || request->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST
   || loaderInfo->minInterfaceVersion > XR_CURRENT_LOADER_API_LAYER_VERSION
   || loaderInfo->maxInterfaceVersion < XR_CURRENT_LOADER_API_LAYER_VERSION)
    return XR_ERROR_INITIALIZATION_FAILED;

  request->layerInterfaceVersion  = XR_CURRENT_LOADER_API_LAYER_VERSION;
  // OpenXR 1.0 (the loader's own range kept)
  XrVersion version = XR_MAKE_VERSION(1, 0, 0);
  request->layerApiVersion        = version < loaderInfo->minApiVersion ? loaderInfo->minApiVersion
                                  : version > loaderInfo->maxApiVersion ? loaderInfo->maxApiVersion : version;
  request->getInstanceProcAddr    = &layerGetInstanceProcAddr;
  request->createApiLayerInstance = &layerCreateInstance;
  Logger::info(str::format("VR: Body tracking: the layer ", layerName ? layerName : "", " is loaded by OpenXR's loader"));
  return XR_SUCCESS;
}
