#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <vector>
#include <filesystem>
#include <fstream>

#include "vr_fsr2.h"
#include "vr_game_camera.h"

#include "../d3d9_interfaces.h"

#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "fsr2/ffx_fsr2.h"
#include "fsr2/ffx_fsr2_vk.h"
#include "fsr2/vr_fsr2_shaders.h"
#include "vr_fsr3.h"
#include "vr_actor_mask.h"
#include "vr_object_motion.h"   // 08/12 objmv0812
#include "vr_eye_fault.h"   // 08/12 eyefault0812
#include "vr_upscaler_host.h"
#include "vr_fsr.h"

namespace dxvk {

  // d3d9_common_texture.cpp: the depth and the render targets created readable by shaders
  extern bool g_vrSampledAttachments;

  namespace {

    constexpr uint32_t Slots = 3;   // command buffers in flight per eye
    // 08/12 (fsr4-0812, "Imagem: como o MODWVR (FSR 4)"): the mode on, the window per eye (render px: x y w h), the resets passed on
    bool     g_mwImage = false;
    // 11/12 (fsr31nativo-1112, d3d9.vrFsr31Native): MODWVR's native FSR 3.1.4 in the game; its 5 s stats (GPU of each eye's whole
    // command buffer: copies, motion pass, FSR's dispatch)
    bool     g_native = false;
    float    g_nativeSharp = 0.25f;
    std::chrono::steady_clock::time_point g_natAt = std::chrono::steady_clock::now();
    double   g_natGpuSum[2] = { }, g_natGpuMax[2] = { };
    uint32_t g_natGpuN[2] = { }, g_natFrames = 0, g_natFails = 0, g_natResets[2] = { };
    std::string g_natLastFail;
    // 11/12 (fsr31igual-1112): the parts of MODWVR's native FSR the first build lacked (vrFsr2SetNativeParity)
    bool     g_natOwnSharpen = false, g_natNoAttached = false, g_natHisFov = false, g_natReactive = false, g_natBody = false;
    uint64_t g_natReactGrid = 0, g_natGrid = 0;   // the reactive pixels on the motion pass's 1-in-64 grid, and the grid, both eyes, 5 s
    uint32_t g_mwWin[2][4] = { };
    uint64_t g_mwResets[2] = { }, g_mwFrames[2] = { };
    // 08/12 (eyeshape0812, d3d9.vrModwvrEyeShape): the eye's own frustum over the whole 4:3 target (non-square pixels, nothing widened),
    // the whole target given to FSR / the host as the eye's "columns" (column 0, all of its width); set by vr_system before the first frame
    bool     g_eyeShape = false;
    // 06/12 round 9: riding (the renderer's ride note) and the distance that rides with the camera then (game units; 0 off)
    bool     g_riding = false;
    float    g_attachedUnits = 3.0f * 70.0f;
    std::chrono::steady_clock::time_point g_memHealthySince = std::chrono::steady_clock::now();
    bool     g_memLogged = false, g_memWarned = false;
    // 05/12 round 3 step 2: the hands' data (176 bytes) + the actors' (a vec4, then 3 rows of each of up to 254 actors)
    constexpr uint32_t MaxActors = 254;
    constexpr VkDeviceSize HandActorBytes = 176 + 16 + MaxActors * 48;

    // 07/11 (the game crashed in the driver compiling FSR 2's passes, again and again): a mark left while they are
    // compiled; found at the next start, FSR 2 stays off (the mark deleted by hand, or by a new FNVVR, tries again)
    // 19/11 (69aafa342012 crashed in AMD's 32-bit driver at FSR 3.1's first frames): kept from the context's making until each eye
    // has drawn 30 frames with it
    constexpr char CompilingMark[] = "fnvvr\\fsr3-compiling.txt";

    void markCompiling(bool on) {
      if (on) {
        if (FILE* f = std::fopen(CompilingMark, "w")) {
          std::fputs("FSR 3.1 was starting (its context, its first frames) when the game last stopped: it stays off (FSR 1) until this file is deleted\n", f);
          std::fclose(f);
        }
      } else {
        std::remove(CompilingMark);
      }
    }

    bool  g_wanted    = false;
    bool  g_hostWay   = false;   // 05/12 stage 1: the upscaler is the 64-bit host's (vr_upscaler_host.cpp)
    bool  g_failed    = false;
    float g_sharpness = 0.5f;
    // 07/11 (user: "menos amarelo" and the colour stopped with FSR 1 off): FSR 1's colour, after FSR 2
    float g_cool      = 0.0f;
    float g_saturate  = 1.0f;
    // 07/11 (user: the image wavers as over heat): a test chosen in the VR menu, at once: 0 as made, 1 no motion,
    // 2 no jitter, 3 the jitter told to FSR 2 the other way, 4 only its Y, 5 only its X
    uint32_t g_test   = 0;
    // 19/11 (user: "the image trembles, moves by itself, distorts"): diagnosis from dxvk.conf. d3d9.vrFsr2Jitter: the jitter's
    // scale in the eyes' projection and in what FSR is told (0 none); d3d9.vrFsr2JitterTell: FSR told it as drawn, or one
    // axis reversed; d3d9.vrFsr2MotionVectors: the camera's motion, or none (zero)
    float    g_jitterScale = 1.0f;
    bool     g_tellFlipX   = false;
    bool     g_tellFlipY   = false;
    bool     g_zeroMotion  = false;
    // 19/11: d3d9.vrFsr2SquarePixels: the same enlargement across and up (True), or straight to the eye's size (False, as 18/11)
    bool     g_squarePixels = true;
    // 19/11 (as MODWVR: its own hands/gun/body pixels are not the world's motion): nearer than this (game units) reactive
    // for FSR (d3d9.vrFsr2NearReactive, metres; 0 none); d3d9.vrFsr2Check: the vectors checked against the colour
    float    g_nearReactive = 1.0f * 70.0f;
    bool     g_check        = true;

    // The frame's jitter (pixels) and the sizes it is reckoned for
    int32_t  g_jitterIndex  = 0;
    uint64_t g_sceneFrame   = 0;   // 19/11: frames, for the scene pass's camera
    uint32_t g_renderWidth  = 0;
    uint32_t g_renderHeight = 0;
    uint32_t g_displayWidth = 0;
    // 19/11 (user: still wavering and soft; the squeeze of FSR's 3836 px to the eye's 2672 in one linear blit): the eye drawn
    // into the 4:3 target with square pixels (its frustum widened across), FSR given only the eye's own columns and asked
    // for exactly the eye's size: nothing resampled after it (d3d9.vrFsr2Crop)
    bool     g_crop         = true;
    // 19/11: 2 = FSR 2.2 (fsr2/), 3 = FSR 3.1 (vr_fsr3.cpp, the FidelityFX SDK): the VR menu's Upscaler
    uint32_t g_version      = 2;
    // 19/11: the VR menu's FSR 3.1 rows (live)
    float    g_reactiveValue = 0.9f;
    float    g_extraCas      = 0.0f;   // 19/11: the menu's "Nitidez extra (CAS)"
    bool     g_cleanDots     = true;   // 19/11: the menu's "Limpar pontos pretos"
    bool     g_gameMsaa      = false;  // 19/11: the menu's "MSAA com FSR 3.1" (from the start)
    // 19/11 (item C): the scene before / after its transparent draws, per eye, and the frame they were copied in
    float    g_transparency  = 4.0f;
    // 19/11 (item B): the hands in the game's world this frame and the last (the renderer gives them), the menu's switch
    bool             g_handMotion = true;
    VrGameCameraPose g_handsNow[2] = { }, g_handsBefore[2] = { };
    bool             g_handsNowValid[2] = { }, g_handsBeforeValid[2] = { };
    IDirect3DDevice9*      g_d3d9 = nullptr;
    Com<IDirect3DTexture9> g_sceneCopy[2][2];
    uint32_t g_sceneCopyW[2] = { }, g_sceneCopyH[2] = { };
    D3DFORMAT g_sceneCopyFormat[2] = { D3DFMT_UNKNOWN, D3DFMT_UNKNOWN };
    uint64_t g_sceneCopyFrame[2][2] = { { ~0ull, ~0ull }, { ~0ull, ~0ull } };
    uint64_t g_sceneCopyFailed = 0;
    // its pass
    VkDescriptorSetLayout g_transSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout      g_transLayout    = VK_NULL_HANDLE;
    VkPipeline            g_transPipeline  = VK_NULL_HANDLE;
    float    g_velocity      = 1.0f;
    bool     g_resetOnJump   = true;
    uint32_t g_cropWidth    = 0;
    // 05/12 (fsr-certo-0512, d3d9.vrImageMode 1): FSR 3.1 the MODWVR way - its settings held every frame (the old FSR 3.1 rows and
    // dxvk.conf's diagnosis keys cannot undo them), the hands' capsules reactive (no object motion yet: a hand's own animation - fingers,
    // recoil, a reload - would smear over the history), a line every 5 s
    bool        g_modwvrWay    = false;
    float       g_handReactive = 0.0f;
    float       g_waySharpness = 0.5f;
    float       g_wayRatio     = 1.7f;
    std::string g_wayName;
    bool        g_wayLogged    = false;
    bool        g_wayChecked[2] = { };
    uint64_t    g_imageBytes   = 0;   // our own pictures on the card (createImage / destroyImage)
    std::chrono::steady_clock::time_point g_wayAt = std::chrono::steady_clock::now();

    struct Vk {
      PFN_vkGetDeviceProcAddr                 getDeviceProcAddr = nullptr;
      PFN_vkGetPhysicalDeviceMemoryProperties memoryProperties  = nullptr;
#define VR_VK(name) PFN_vk##name name = nullptr;
      VR_VK(CreateCommandPool) VR_VK(AllocateCommandBuffers) VR_VK(BeginCommandBuffer) VR_VK(EndCommandBuffer)
      VR_VK(ResetCommandBuffer) VR_VK(QueueSubmit) VR_VK(CreateFence) VR_VK(WaitForFences) VR_VK(ResetFences)
      VR_VK(CmdPipelineBarrier) VR_VK(CreateImage) VR_VK(DestroyImage) VR_VK(GetImageMemoryRequirements)
      VR_VK(AllocateMemory) VR_VK(FreeMemory) VR_VK(BindImageMemory) VR_VK(CreateImageView) VR_VK(DestroyImageView)
      VR_VK(CmdCopyImage) VR_VK(CmdBlitImage) VR_VK(CreateShaderModule) VR_VK(CreateDescriptorSetLayout) VR_VK(CreatePipelineLayout)
      VR_VK(CreateComputePipelines) VR_VK(CreateDescriptorPool) VR_VK(AllocateDescriptorSets)
      VR_VK(UpdateDescriptorSets) VR_VK(CmdBindPipeline) VR_VK(CmdBindDescriptorSets) VR_VK(CmdPushConstants)
      VR_VK(CmdDispatch) VR_VK(CmdResolveImage) VR_VK(CreateQueryPool) VR_VK(CmdResetQueryPool) VR_VK(CmdWriteTimestamp) VR_VK(GetQueryPoolResults)
      VR_VK(CreateBuffer) VR_VK(GetBufferMemoryRequirements) VR_VK(BindBufferMemory) VR_VK(MapMemory) VR_VK(CmdFillBuffer)
      VR_VK(CmdCopyImageToBuffer)
#undef VR_VK
    } vkf;

    VkInstance       g_instance = VK_NULL_HANDLE;
    VkPhysicalDevice g_physical = VK_NULL_HANDLE;
    VkDevice         g_device   = VK_NULL_HANDLE;
    VkQueue          g_queue    = VK_NULL_HANDLE;
    uint32_t         g_family   = 0;
    VkCommandPool    g_pool     = VK_NULL_HANDLE;
    bool             g_ready    = false;
    // 19/11: the GPU time of each eye's work (two timestamps per slot)
    VkQueryPool      g_queries  = VK_NULL_HANDLE;
    float            g_tickNs   = 0.0f;

    // The motion pass
    VkDescriptorSetLayout g_motionSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout      g_motionLayout    = VK_NULL_HANDLE;
    VkPipeline            g_motionPipeline  = VK_NULL_HANDLE;
    VkPipeline            g_motionPipelineMs = VK_NULL_HANDLE;   // 19/11: the multisampled depth's
    VkDescriptorPool      g_descriptorPool  = VK_NULL_HANDLE;
    // The colour pass
    VkDescriptorSetLayout g_colourSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout      g_colourLayout    = VK_NULL_HANDLE;
    VkPipeline            g_colourPipeline  = VK_NULL_HANDLE;

    struct Image {
      VkImage        image  = VK_NULL_HANDLE;
      VkDeviceMemory memory = VK_NULL_HANDLE;
      VkImageView    view   = VK_NULL_HANDLE;
      VkImageLayout  layout = VK_IMAGE_LAYOUT_UNDEFINED;
      VkFormat       format = VK_FORMAT_UNDEFINED;
      uint32_t       width  = 0;
      uint32_t       height = 0;
      VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
      VkDeviceSize   bytes  = 0;   // 05/12: its memory (the 5 s line)
    };

    // A view on one of the game's images, kept while it is the same image
    struct GameView {
      VkImage     image = VK_NULL_HANDLE;
      VkImageView view  = VK_NULL_HANDLE;
    };

    struct Eye {
      FfxFsr2Context*  context = nullptr;
      std::vector<uint8_t> scratch;
      uint32_t         renderWidth = 0, renderHeight = 0, displayWidth = 0, displayHeight = 0;
      Image            motion;
      Image            output;
      GameView         color, depth;
      VkCommandBuffer  commands[Slots] = { };
      VkFence          fences[Slots] = { };
      VkDescriptorSet  sets[Slots] = { };
      VkDescriptorSet  colourSets[Slots] = { };
      bool             used[Slots] = { };
      uint32_t         slot = 0;
      bool             hasBefore = false;
      VrFsr2View       before;
      std::chrono::steady_clock::time_point at;
      uint32_t         frames = 0;
      // 19/11: the log's window
      double           cpuMs = 0.0, gpuMs = 0.0;
      double           jitterPx = 0.0, motionPx[2] = { };
      // 19/11: the previous frame's colour (the check), the reactive mask, the check's sums per slot
      Image            previous;
      Image            cropColor, cropDepth;
      VkSampleCountFlagBits cropSamples = VK_SAMPLE_COUNT_1_BIT;
      Image            post;   // 19/11: the colour / CAS pass's picture
      Image            cleanDepth;   // 19/11: the depth FSR reads, cleaned by the motion pass
      uint64_t         badDepth = 0, badMotion = 0;
      uint64_t         transPixels = 0, transMarked = 0, transFrames = 0;
      VkDescriptorSet  transSets[Slots] = { };
      // 19/11 (item B): the hands' capsules and motion for the motion pass, per slot
      VkBuffer         handBuffers[Slots] = { };
      float*           handData[Slots] = { };
      uint64_t         handFrames = 0, handPixelsFrames = 0;
      GameView         opaqueView, fullView;
      bool             fsr3Ready = false;
      Image            reactive;
      bool             hasPrevious = false;
      VkBuffer         sumBuffers[Slots] = { };
      uint32_t*        sums[Slots] = { };
      bool             checked[Slots] = { };
      double           errors[10] = { };
      uint64_t         checkPixels = 0, checkMoving = 0;
      // 05/12 (FSR 4 quality round): the same check split by how the camera moved that frame (0 still, 1 head turning,
      // 2 walking, 3 fast = a vehicle), each slot's class kept until its sums are read
      uint32_t         checkClass[Slots] = { };
      double           classErrors[4][10] = { };
      uint64_t         classPixels[4] = { }, classFrames[4] = { };
      float            jitterBefore[2] = { };
      // 19/11: the camera as the scene was drawn with it (vr_render_passes), against ours
      VrGameCameraState scene = { };
      uint64_t         sceneFrame = ~0ull;
      double           posDiffMax = 0.0, angleDiffMax = 0.0;
      uint32_t         sceneUsed = 0;
      // 19/11 (the wobble): the frustum we set (widened, jittered) against the scene's; the jitter in the picture's own
      // frames against the one told
      // 19/11 (the dump of e5d918735b82: the depth FSR got was 1.0 everywhere - the depth buffer bound when the eye is copied,
      // after the image space, is not the scene's): the scene's depth copied right after the first-person pass
      Image            sceneDepth;
      VkImageLayout    sceneDepthLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      uint64_t         sceneDepthFrame = ~0ull;
      VkCommandBuffer  keepCmd = VK_NULL_HANDLE;
      VkFence          keepFence = VK_NULL_HANDLE;
      void*            keptSurface = nullptr;
      bool             loggedKeep = false;
      uint64_t         skyPixels = 0;
      VrGameFrustum    meant = { };
      bool             hasMeant = false;
      double           jitterOffMax = 0.0, sizeOffMax = 0.0;
      uint32_t         jitterOffFrames = 0, jitterMeasured = 0;
      bool             loggedFov = false;
      uint32_t         cpuN = 0, gpuN = 0;
      // 05/12: the MODWVR way's 5 s window
      double           winGpuMs = 0.0, winCpuMs = 0.0, winWaitMs = 0.0;
      uint32_t         winGpuN = 0, winN = 0;
      uint64_t         winBadDepth = 0, winBadMotion = 0, winHandPixels = 0, winCheckPixels = 0, winTransMarked = 0, winTransPixels = 0;
      // 05/12 round 3: the actor mask's columns (vr_actor_mask.cpp), its pixels on the check grid and its draws, this 5 s window
      Image            cropMask;
      int32_t          lastQuery = -1;   // 05/12 round 3: this frame's end-of-copy stamp's index (the panel probe)
      uint64_t         winActorPixels = 0, winMaskDraws = 0, winMaskFrames = 0;
      uint64_t         winOwnPixels = 0, winActorNumbers = 0;   // 05/12 round 3 step 2: pixels moved by their own actor; actors a frame
      uint64_t         winMaskSeen = 0;   // 06/12 round 8
      // 06/12 round 9: the check split - [0] as they are, [1] not moved; attached (nearer than the distance, riding) / the world beyond
      double           attErr[2] = { }, worldErr[2] = { };
      uint64_t         attPixels = 0, worldPixels = 0, ridingFrames = 0;
      bool             maskInfoLogged = false;
      uint32_t         lastRw = 0, lastRh = 0, lastDw = 0, lastDh = 0;
    } g_eyes[2];

    template<typename Fn>
    bool load(Fn& fn, const char* name) {
      fn = reinterpret_cast<Fn>(vkf.getDeviceProcAddr(g_device, name));
      if (!fn)
        Logger::err(str::format("VR: FSR temporal: the Vulkan function ", name, " is missing"));
      return fn != nullptr;
    }

    // 05/12: the 32-bit process's address space (sessions reach 3.4 GB): free MB and the largest free block
    void addressSpace(uint32_t& freeMb, uint32_t& largestMb) {
      MEMORY_BASIC_INFORMATION info = { };
      uintptr_t at = 0x10000;
      uint64_t free = 0, largest = 0;

      while (at < 0xFFFF0000u && VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof(info)) == sizeof(info)) {
        if (info.State == MEM_FREE) {
          free += info.RegionSize;
          largest = std::max<uint64_t>(largest, info.RegionSize);
        }

        uintptr_t next = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;

        if (next <= at)
          break;

        at = next;
      }

      freeMb    = uint32_t(free >> 20);
      largestMb = uint32_t(largest >> 20);
    }

    bool fail(const std::string& why) {
      Logger::err("VR: FSR temporal: " + why + "; the eyes go back to FSR 1 / the plain copy");
      g_failed = true;
      return false;
    }

    uint32_t memoryType(uint32_t bits) {
      VkPhysicalDeviceMemoryProperties props = { };
      vkf.memoryProperties(g_physical, &props);

      for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
          return i;
      }

      for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
        if (bits & (1u << i))
          return i;
      }

      return 0;
    }

    uint32_t hostMemoryType(uint32_t bits) {
      VkPhysicalDeviceMemoryProperties props = { };
      vkf.memoryProperties(g_physical, &props);
      const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

      for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want)
          return i;
      }

      return 0;
    }

    void destroyImage(Image& image) {
      if (image.view)   vkf.DestroyImageView(g_device, image.view, nullptr);
      if (image.image)  vkf.DestroyImage(g_device, image.image, nullptr);
      if (image.memory) vkf.FreeMemory(g_device, image.memory, nullptr);
      g_imageBytes -= std::min<uint64_t>(g_imageBytes, image.bytes);
      image = Image();
    }

    bool createImage(Image& image, VkFormat format, uint32_t width, uint32_t height, VkImageUsageFlags usage,
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT, VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT) {
      destroyImage(image);
      VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
      info.imageType     = VK_IMAGE_TYPE_2D;
      info.format        = format;
      info.extent        = { width, height, 1 };
      info.mipLevels     = 1;
      info.arrayLayers   = 1;
      info.samples       = samples;
      info.tiling        = VK_IMAGE_TILING_OPTIMAL;
      info.usage         = usage;
      info.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
      info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

      if (vkf.CreateImage(g_device, &info, nullptr, &image.image) != VK_SUCCESS)
        return false;

      VkMemoryRequirements needs = { };
      vkf.GetImageMemoryRequirements(g_device, image.image, &needs);
      VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      alloc.allocationSize  = needs.size;
      alloc.memoryTypeIndex = memoryType(needs.memoryTypeBits);

      if (vkf.AllocateMemory(g_device, &alloc, nullptr, &image.memory) != VK_SUCCESS
       || vkf.BindImageMemory(g_device, image.image, image.memory, 0) != VK_SUCCESS)
        return false;

      VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
      view.image            = image.image;
      view.viewType         = VK_IMAGE_VIEW_TYPE_2D;
      view.format           = format;
      view.subresourceRange = { aspect, 0, 1, 0, 1 };

      if (vkf.CreateImageView(g_device, &view, nullptr, &image.view) != VK_SUCCESS)
        return false;

      image.format = format;
      image.width  = width;
      image.height = height;
      image.layout = VK_IMAGE_LAYOUT_UNDEFINED;
      image.samples = samples;
      image.bytes   = needs.size;
      g_imageBytes += needs.size;
      return true;
    }

    bool isDepthFormat(VkFormat format) {
      return format == VK_FORMAT_D16_UNORM || format == VK_FORMAT_D32_SFLOAT || format == VK_FORMAT_D16_UNORM_S8_UINT
          || format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT || format == VK_FORMAT_X8_D24_UNORM_PACK32;
    }

    bool hasStencil(VkFormat format) {
      return format == VK_FORMAT_D16_UNORM_S8_UINT || format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    }

    // The eye's format without its sRGB (the same bits): FSR 2 writes the values as it reads them
    VkFormat linearOf(VkFormat format) {
      switch (format) {
        case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
        case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
        default: return format;
      }
    }

    bool viewOf(GameView& kept, VkImage image, VkFormat format) {
      if (kept.image == image && kept.view)
        return true;

      if (kept.view)
        vkf.DestroyImageView(g_device, kept.view, nullptr);

      kept = GameView();
      VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
      view.image            = image;
      view.viewType         = VK_IMAGE_VIEW_TYPE_2D;
      view.format           = format;
      view.subresourceRange = { VkImageAspectFlags(isDepthFormat(format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, 1, 0, 1 };

      if (vkf.CreateImageView(g_device, &view, nullptr, &kept.view) != VK_SUCCESS)
        return false;

      kept.image = image;
      return true;
    }

    void barrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to) {
      VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
      b.srcAccessMask       = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      b.dstAccessMask       = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      b.oldLayout           = from;
      b.newLayout           = to;
      b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image               = image;
      b.subresourceRange    = { aspect, 0, 1, 0, 1 };
      vkf.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
        0, nullptr, 0, nullptr, 1, &b);
    }

    // 19/11 (the wobble, d3d9.vrFsr3Dump): eye 0's FSR output, its input colour, motion vectors and depth written to
    // fnvvr\fsr3-debug at three moments, two frames in a row each, with the cameras, for offline analysis
    bool           g_dump        = false;
    bool           g_keepDepth   = true;    // 19/11: d3d9.vrFsr3KeepSceneDepth (the scene's depth kept after the first-person pass)
    VkBuffer       g_dumpBuffer  = VK_NULL_HANDLE;
    VkDeviceMemory g_dumpMemory  = VK_NULL_HANDLE;
    uint8_t*       g_dumpMapped  = nullptr;
    VkDeviceSize   g_dumpSize    = 0;

    bool dumpFrame(uint32_t eye, uint32_t frame) {
      return g_dump && eye == 0 && (frame == 600 || frame == 601 || frame == 1500 || frame == 1501 || frame == 2400 || frame == 2401);
    }

    bool dumpBuffer(VkDeviceSize size) {
      if (g_dumpBuffer && g_dumpSize >= size)
        return true;

      if (g_dumpBuffer)
        return false;   // one size only (the first): sizes do not change in a session

      VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
      info.size  = size;
      info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      VkMemoryRequirements req = { };

      if (vkf.CreateBuffer(g_device, &info, nullptr, &g_dumpBuffer) != VK_SUCCESS) {
        g_dumpBuffer = VK_NULL_HANDLE;
        return false;
      }

      vkf.GetBufferMemoryRequirements(g_device, g_dumpBuffer, &req);
      VkMemoryAllocateInfo mem = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      mem.allocationSize  = req.size;
      mem.memoryTypeIndex = hostMemoryType(req.memoryTypeBits);
      void* mapped = nullptr;

      if (vkf.AllocateMemory(g_device, &mem, nullptr, &g_dumpMemory) != VK_SUCCESS
       || vkf.BindBufferMemory(g_device, g_dumpBuffer, g_dumpMemory, 0) != VK_SUCCESS
       || vkf.MapMemory(g_device, g_dumpMemory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
        Logger::warn("VR: FSR 3.1: no memory for the dump");
        return false;
      }

      g_dumpMapped = static_cast<uint8_t*>(mapped);
      g_dumpSize   = size;
      return true;
    }

    void dumpCopy(VkCommandBuffer cmd, VkImage image, VkImageLayout layout, uint32_t w, uint32_t h, VkDeviceSize offset) {
      barrier(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      VkBufferImageCopy region = { };
      region.bufferOffset     = offset;
      region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      region.imageExtent      = { w, h, 1 };
      vkf.CmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_dumpBuffer, 1, &region);
      barrier(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout);
    }

    // A BGRA picture as a 24-bit BMP (bottom-up rows, BGR)
    void writeBmp(const std::string& path, const uint8_t* bgra, uint32_t w, uint32_t h) {
      uint32_t row = (w * 3 + 3) & ~3u;
      uint32_t size = 54 + row * h;
      uint8_t head[54] = { 'B', 'M' };
      auto put32 = [&](uint32_t at, uint32_t v) { std::memcpy(head + at, &v, 4); };
      put32(2, size); put32(10, 54); put32(14, 40); put32(18, w); put32(22, h);
      head[26] = 1; head[28] = 24; put32(34, row * h);
      std::ofstream out(path, std::ios::binary);
      out.write(reinterpret_cast<const char*>(head), 54);
      std::vector<uint8_t> line(row, 0);

      for (uint32_t y = 0; y < h; y++) {
        const uint8_t* src = bgra + size_t(h - 1 - y) * w * 4;

        for (uint32_t x = 0; x < w; x++) {
          line[x * 3 + 0] = src[x * 4 + 0];
          line[x * 3 + 1] = src[x * 4 + 1];
          line[x * 3 + 2] = src[x * 4 + 2];
        }

        out.write(reinterpret_cast<const char*>(line.data()), row);
      }
    }

    // 11/12 (fsr31onda-1112, d3d9.vrFsr31NativeDump): the native way's BURST dump, for the 'swimming / waves' report: eye 0, 8 frames in a
    // row with FFX's normal output and a 9th with its debug view, at eye 0's frames 2400, 4800 and 7200; the middle 1024x1024 of the
    // output and the input colour / vectors / depth under it go into host memory the GPU writes (no wait between the frames) and the
    // files are written after the burst's last frame: fnvvr\fsr3-debug\nat<start>-<k>-output.bmp, input.bmp, motion.bin, depth.bin,
    // meta.txt (offline: C:\src\fnv-re\fsr31-onda-analise.py)
    constexpr uint32_t NatBurst = 9, NatOut = 1024;
    bool           g_natDump        = false;
    VkBuffer       g_natDumpBuffer  = VK_NULL_HANDLE;
    VkDeviceMemory g_natDumpMemory  = VK_NULL_HANDLE;
    uint8_t*       g_natDumpMapped  = nullptr;
    VkDeviceSize   g_natDumpSlot    = 0;
    uint32_t       g_natDumpRect[8] = { };   // output x y w h, input x y w h
    std::string    g_natDumpMeta[NatBurst];
    // 11/12 (fsr31dumpcedo-1112, d3d9.vrFsr31NativeDumpFrames): the bursts' first frames (log 0075: the session closed at frame 2341, before 2400)
    uint32_t       g_natDumpAt[3]   = { 300u, 900u, 1800u };

    int32_t natBurstIndex(uint32_t eye, uint32_t frame) {
      if (!g_natDump || !g_native || eye != 0)
        return -1;

      for (uint32_t start : g_natDumpAt) {   // 11/12 (fsr31dumpcedo-1112): d3d9.vrFsr31NativeDumpFrames (was 2400 4800 7200)
        if (frame >= start && frame < start + NatBurst)
          return int32_t(frame - start);
      }

      return -1;
    }

    bool natDumpPrepare(uint32_t rw, uint32_t rh, uint32_t dw, uint32_t dh) {
      const uint32_t ow = std::min(NatOut, dw) & ~1u, oh = std::min(NatOut, dh) & ~1u;
      const uint32_t ox = ((dw - ow) / 2) & ~1u, oy = ((dh - oh) / 2) & ~1u;
      const double sx = double(rw) / double(dw), sy = double(rh) / double(dh);
      const uint32_t ix = uint32_t(std::max(0.0, std::floor(ox * sx) - 8.0)), iy = uint32_t(std::max(0.0, std::floor(oy * sy) - 8.0));
      const uint32_t iw = std::min(rw - ix, uint32_t(std::ceil(ow * sx)) + 16u), ih = std::min(rh - iy, uint32_t(std::ceil(oh * sy)) + 16u);
      const uint32_t rect[8] = { ox, oy, ow, oh, ix, iy, iw, ih };
      const VkDeviceSize slot = VkDeviceSize(ow) * oh * 4 + VkDeviceSize(iw) * ih * 12;

      if (g_natDumpBuffer)
        return slot == g_natDumpSlot && std::memcmp(rect, g_natDumpRect, sizeof(rect)) == 0;   // one size a session

      VkBufferCreateInfo info = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
      info.size  = slot * NatBurst;
      info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      VkMemoryRequirements req = { };

      if (vkf.CreateBuffer(g_device, &info, nullptr, &g_natDumpBuffer) != VK_SUCCESS) {
        g_natDumpBuffer = VK_NULL_HANDLE;
        Logger::warn("VR: FSR 3.1 native dump: no buffer");
        return false;
      }

      vkf.GetBufferMemoryRequirements(g_device, g_natDumpBuffer, &req);
      VkMemoryAllocateInfo mem = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      mem.allocationSize  = req.size;
      mem.memoryTypeIndex = hostMemoryType(req.memoryTypeBits);
      void* mapped = nullptr;

      if (vkf.AllocateMemory(g_device, &mem, nullptr, &g_natDumpMemory) != VK_SUCCESS
       || vkf.BindBufferMemory(g_device, g_natDumpBuffer, g_natDumpMemory, 0) != VK_SUCCESS
       || vkf.MapMemory(g_device, g_natDumpMemory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
        Logger::warn(str::format("VR: FSR 3.1 native dump: no memory (", (slot * NatBurst) >> 20, " MB)"));
        return false;
      }

      g_natDumpMapped = static_cast<uint8_t*>(mapped);
      g_natDumpSlot   = slot;
      std::memcpy(g_natDumpRect, rect, sizeof(rect));
      Logger::info(str::format("VR: FSR 3.1 native dump: ", (slot * NatBurst) >> 20, " MB kept for the bursts; output ", ow, "x", oh, " at ", ox, ",", oy,
        " of ", dw, "x", dh, ", input ", iw, "x", ih, " at ", ix, ",", iy, " of ", rw, "x", rh));
      return true;
    }

    void natDumpCopy(VkCommandBuffer cmd, VkImage image, VkImageLayout layout, uint32_t x, uint32_t y, uint32_t w, uint32_t h, VkDeviceSize offset) {
      barrier(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      VkBufferImageCopy region = { };
      region.bufferOffset     = offset;
      region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      region.imageOffset      = { int32_t(x), int32_t(y), 0 };
      region.imageExtent      = { w, h, 1 };
      vkf.CmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_natDumpBuffer, 1, &region);
      barrier(cmd, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout);
    }

    std::string poseText(const char* name, const VrFsr2View& v) {
      return str::format(name, " forward ", v.pose.forward.x, " ", v.pose.forward.y, " ", v.pose.forward.z,
        " up ", v.pose.up.x, " ", v.pose.up.y, " ", v.pose.up.z, " right ", v.pose.right.x, " ", v.pose.right.y, " ", v.pose.right.z,
        " position ", v.pose.position.x, " ", v.pose.position.y, " ", v.pose.position.z,
        " frustum ", v.frustum.left, " ", v.frustum.right, " ", v.frustum.top, " ", v.frustum.bottom,
        " near ", v.nearPlane, " far ", v.farPlane, "\n");
    }

    bool initialise(IDirect3DDevice9* device) {
      if (g_ready)
        return true;

      Logger::info("VR: FSR temporal: setting up its Vulkan work");
      Com<ID3D9VkInteropDevice> interop;

      if (FAILED(device->QueryInterface(__uuidof(ID3D9VkInteropDevice), reinterpret_cast<void**>(&interop))))
        return fail("the device has no Vulkan interop");

      interop->GetVulkanHandles(&g_instance, &g_physical, &g_device);
      uint32_t queueIndex = 0;
      interop->GetSubmissionQueue(&g_queue, &queueIndex, &g_family);

      HMODULE loader = GetModuleHandleA("vulkan-1.dll");
      vkf.getDeviceProcAddr = loader ? reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        reinterpret_cast<void*>(GetProcAddress(loader, "vkGetDeviceProcAddr"))) : nullptr;
      vkf.memoryProperties  = loader ? reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        reinterpret_cast<void*>(GetProcAddress(loader, "vkGetPhysicalDeviceMemoryProperties"))) : nullptr;

      if (!vkf.getDeviceProcAddr || !vkf.memoryProperties || !g_device || !g_queue)
        return fail("the Vulkan loader or device is not reachable");

      bool ok = true;
#define VR_LOAD(name) ok = load(vkf.name, "vk" #name) && ok;
      VR_LOAD(CreateCommandPool) VR_LOAD(AllocateCommandBuffers) VR_LOAD(BeginCommandBuffer) VR_LOAD(EndCommandBuffer)
      VR_LOAD(ResetCommandBuffer) VR_LOAD(QueueSubmit) VR_LOAD(CreateFence) VR_LOAD(WaitForFences) VR_LOAD(ResetFences)
      VR_LOAD(CmdPipelineBarrier) VR_LOAD(CreateImage) VR_LOAD(DestroyImage) VR_LOAD(GetImageMemoryRequirements)
      VR_LOAD(AllocateMemory) VR_LOAD(FreeMemory) VR_LOAD(BindImageMemory) VR_LOAD(CreateImageView) VR_LOAD(DestroyImageView)
      VR_LOAD(CmdCopyImage) VR_LOAD(CmdBlitImage) VR_LOAD(CreateShaderModule) VR_LOAD(CreateDescriptorSetLayout) VR_LOAD(CreatePipelineLayout)
      VR_LOAD(CreateComputePipelines) VR_LOAD(CreateDescriptorPool) VR_LOAD(AllocateDescriptorSets)
      VR_LOAD(UpdateDescriptorSets) VR_LOAD(CmdBindPipeline) VR_LOAD(CmdBindDescriptorSets) VR_LOAD(CmdPushConstants)
      VR_LOAD(CmdDispatch) VR_LOAD(CmdResolveImage) VR_LOAD(CreateQueryPool) VR_LOAD(CmdResetQueryPool) VR_LOAD(CmdWriteTimestamp) VR_LOAD(GetQueryPoolResults)
      VR_LOAD(CreateBuffer) VR_LOAD(GetBufferMemoryRequirements) VR_LOAD(BindBufferMemory) VR_LOAD(MapMemory) VR_LOAD(CmdFillBuffer)
      VR_LOAD(CmdCopyImageToBuffer)
#undef VR_LOAD

      if (!ok)
        return fail("Vulkan functions missing");

      VkCommandPoolCreateInfo poolInfo = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
      poolInfo.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
      poolInfo.queueFamilyIndex = g_family;

      if (vkf.CreateCommandPool(g_device, &poolInfo, nullptr, &g_pool) != VK_SUCCESS)
        return fail("no command pool");

      // The motion pass: the depth sampled, the motion written
      // 19/11: + the previous and current colour (sampled), the reactive mask (storage), the check's sums (buffer)
      // 05/12 round 3: + binding 8, the actor mask's columns (sampled)
      const VkDescriptorType types[9] = { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE };
      VkDescriptorSetLayoutBinding bindings[9] = { };
      for (uint32_t b = 0; b < 9; b++) {
        bindings[b].binding         = b;
        bindings[b].descriptorType  = types[b];
        bindings[b].descriptorCount = 1;
        bindings[b].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
      }
      VkDescriptorSetLayoutCreateInfo setInfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
      setInfo.bindingCount = 9;
      setInfo.pBindings    = bindings;
      VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 8 * 16 };
      VkPipelineLayoutCreateInfo layoutInfo = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
      layoutInfo.setLayoutCount         = 1;
      layoutInfo.pSetLayouts            = &g_motionSetLayout;
      layoutInfo.pushConstantRangeCount = 1;
      layoutInfo.pPushConstantRanges    = &push;
      VkShaderModuleCreateInfo moduleInfo = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
      moduleInfo.codeSize = sizeof(g_vrFsr2MotionSpirv);
      moduleInfo.pCode    = g_vrFsr2MotionSpirv;
      VkShaderModule module = VK_NULL_HANDLE;

      if (vkf.CreateDescriptorSetLayout(g_device, &setInfo, nullptr, &g_motionSetLayout) != VK_SUCCESS
       || vkf.CreatePipelineLayout(g_device, &layoutInfo, nullptr, &g_motionLayout) != VK_SUCCESS
       || vkf.CreateShaderModule(g_device, &moduleInfo, nullptr, &module) != VK_SUCCESS)
        return fail("the motion pass could not be made");

      VkComputePipelineCreateInfo pipeInfo = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
      pipeInfo.stage        = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
      pipeInfo.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
      pipeInfo.stage.module = module;
      pipeInfo.stage.pName  = "main";
      pipeInfo.layout       = g_motionLayout;

      Logger::info("VR: FSR temporal: compiling the motion pass");

      if (vkf.CreateComputePipelines(g_device, VK_NULL_HANDLE, 1, &pipeInfo, nullptr, &g_motionPipeline) != VK_SUCCESS)
        return fail("the motion pass's pipeline could not be made");

      // 19/11: its twin for a multisampled depth (the game's MSAA with FSR 3.1)
      {
        VkShaderModuleCreateInfo msInfo = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        msInfo.codeSize = sizeof(g_vrFsr2MotionMsSpirv);
        msInfo.pCode    = g_vrFsr2MotionMsSpirv;
        VkShaderModule msModule = VK_NULL_HANDLE;
        VkComputePipelineCreateInfo msPipe = pipeInfo;

        if (vkf.CreateShaderModule(g_device, &msInfo, nullptr, &msModule) != VK_SUCCESS)
          return fail("the multisampled motion pass could not be made");

        msPipe.stage.module = msModule;

        if (vkf.CreateComputePipelines(g_device, VK_NULL_HANDLE, 1, &msPipe, nullptr, &g_motionPipelineMs) != VK_SUCCESS)
          return fail("the multisampled motion pass's pipeline could not be made");
      }

      // 19/11 (item C): the transparency's reactive mask pass
      {
        const VkDescriptorType tt[4] = { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
          VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER };
        VkDescriptorSetLayoutBinding tb[4] = { };

        for (uint32_t b = 0; b < 4; b++) {
          tb[b].binding = b;
          tb[b].descriptorType = tt[b];
          tb[b].descriptorCount = 1;
          tb[b].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }

        VkDescriptorSetLayoutCreateInfo ts = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        ts.bindingCount = 4;
        ts.pBindings    = tb;
        VkPushConstantRange tp = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 32 };
        VkPipelineLayoutCreateInfo tl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        tl.setLayoutCount = 1;
        tl.pSetLayouts = &g_transSetLayout;
        tl.pushConstantRangeCount = 1;
        tl.pPushConstantRanges = &tp;
        VkShaderModuleCreateInfo tm = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        tm.codeSize = sizeof(g_vrFsr2TransparencySpirv);
        tm.pCode    = g_vrFsr2TransparencySpirv;
        VkShaderModule module3 = VK_NULL_HANDLE;

        if (vkf.CreateDescriptorSetLayout(g_device, &ts, nullptr, &g_transSetLayout) != VK_SUCCESS
         || vkf.CreatePipelineLayout(g_device, &tl, nullptr, &g_transLayout) != VK_SUCCESS
         || vkf.CreateShaderModule(g_device, &tm, nullptr, &module3) != VK_SUCCESS)
          return fail("the transparency pass could not be made");

        VkComputePipelineCreateInfo tpipe = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        tpipe.stage        = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
        tpipe.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
        tpipe.stage.module = module3;
        tpipe.stage.pName  = "main";
        tpipe.layout       = g_transLayout;

        if (vkf.CreateComputePipelines(g_device, VK_NULL_HANDLE, 1, &tpipe, nullptr, &g_transPipeline) != VK_SUCCESS)
          return fail("the transparency pass's pipeline could not be made");
      }

      // The colour pass: the output read and written in place
      {
        // 19/11: written into its own picture, FSR's output read (sampled): the colour and the extra CAS
        VkDescriptorSetLayoutBinding colourBindings[2] = { };
        colourBindings[0].binding         = 0;
        colourBindings[0].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        colourBindings[0].descriptorCount = 1;
        colourBindings[0].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
        colourBindings[1].binding         = 1;
        colourBindings[1].descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        colourBindings[1].descriptorCount = 1;
        colourBindings[1].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;
        VkDescriptorSetLayoutCreateInfo colourSet = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
        colourSet.bindingCount = 2;
        colourSet.pBindings    = colourBindings;
        VkPushConstantRange colourPush = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 32 };
        VkPipelineLayoutCreateInfo colourLayout = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        colourLayout.setLayoutCount         = 1;
        colourLayout.pSetLayouts            = &g_colourSetLayout;
        colourLayout.pushConstantRangeCount = 1;
        colourLayout.pPushConstantRanges    = &colourPush;
        VkShaderModuleCreateInfo colourModule = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
        colourModule.codeSize = sizeof(g_vrFsr2ColourSpirv);
        colourModule.pCode    = g_vrFsr2ColourSpirv;
        VkShaderModule module2 = VK_NULL_HANDLE;

        if (vkf.CreateDescriptorSetLayout(g_device, &colourSet, nullptr, &g_colourSetLayout) != VK_SUCCESS
         || vkf.CreatePipelineLayout(g_device, &colourLayout, nullptr, &g_colourLayout) != VK_SUCCESS
         || vkf.CreateShaderModule(g_device, &colourModule, nullptr, &module2) != VK_SUCCESS)
          return fail("the colour pass could not be made");

        VkComputePipelineCreateInfo colourPipe = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
        colourPipe.stage        = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
        colourPipe.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
        colourPipe.stage.module = module2;
        colourPipe.stage.pName  = "main";
        colourPipe.layout       = g_colourLayout;

        if (vkf.CreateComputePipelines(g_device, VK_NULL_HANDLE, 1, &colourPipe, nullptr, &g_colourPipeline) != VK_SUCCESS)
          return fail("the colour pass's pipeline could not be made");
      }

      VkDescriptorPoolSize sizes[3] = { { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 16 * Slots }, { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 10 * Slots },
        { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8 * Slots } };
      VkDescriptorPoolCreateInfo descriptorInfo = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
      descriptorInfo.maxSets       = 6 * Slots;
      descriptorInfo.poolSizeCount = 3;
      descriptorInfo.pPoolSizes    = sizes;

      if (vkf.CreateDescriptorPool(g_device, &descriptorInfo, nullptr, &g_descriptorPool) != VK_SUCCESS)
        return fail("no descriptor pool");

      for (Eye& e : g_eyes) {
        VkCommandBufferAllocateInfo alloc = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        alloc.commandPool        = g_pool;
        alloc.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc.commandBufferCount = Slots;
        VkDescriptorSetLayout layouts[Slots];
        std::fill(std::begin(layouts), std::end(layouts), g_motionSetLayout);
        VkDescriptorSetAllocateInfo sets = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        sets.descriptorPool     = g_descriptorPool;
        sets.descriptorSetCount = Slots;
        sets.pSetLayouts        = layouts;

        VkDescriptorSetLayout colourLayouts[Slots];
        std::fill(std::begin(colourLayouts), std::end(colourLayouts), g_colourSetLayout);
        VkDescriptorSetAllocateInfo colourSets = sets;
        colourSets.pSetLayouts = colourLayouts;

        VkDescriptorSetLayout transLayouts[Slots];
        std::fill(std::begin(transLayouts), std::end(transLayouts), g_transSetLayout);
        VkDescriptorSetAllocateInfo transSets = sets;
        transSets.pSetLayouts = transLayouts;

        if (vkf.AllocateCommandBuffers(g_device, &alloc, e.commands) != VK_SUCCESS
         || vkf.AllocateDescriptorSets(g_device, &sets, e.sets) != VK_SUCCESS
         || vkf.AllocateDescriptorSets(g_device, &colourSets, e.colourSets) != VK_SUCCESS
         || vkf.AllocateDescriptorSets(g_device, &transSets, e.transSets) != VK_SUCCESS)
          return fail("no command buffers");

        for (VkFence& fence : e.fences) {
          VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
          fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

          if (vkf.CreateFence(g_device, &fenceInfo, nullptr, &fence) != VK_SUCCESS)
            return fail("no fences");
        }

        // 19/11: the check's four sums, read by the CPU after the slot's fence
        for (uint32_t i = 0; i < Slots; i++) {
          VkBufferCreateInfo bufferInfo = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
          bufferInfo.size  = 128;
          bufferInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
          VkMemoryRequirements req = { };

          if (vkf.CreateBuffer(g_device, &bufferInfo, nullptr, &e.sumBuffers[i]) != VK_SUCCESS)
            return fail("no check buffer");

          vkf.GetBufferMemoryRequirements(g_device, e.sumBuffers[i], &req);
          VkMemoryAllocateInfo memInfo = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
          memInfo.allocationSize  = req.size;
          memInfo.memoryTypeIndex = hostMemoryType(req.memoryTypeBits);
          VkDeviceMemory memory = VK_NULL_HANDLE;
          void* mapped = nullptr;

          if (vkf.AllocateMemory(g_device, &memInfo, nullptr, &memory) != VK_SUCCESS
           || vkf.BindBufferMemory(g_device, e.sumBuffers[i], memory, 0) != VK_SUCCESS
           || vkf.MapMemory(g_device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS)
            return fail("no check memory");

          e.sums[i] = static_cast<uint32_t*>(mapped);

          // 19/11 (item B): the hands' data (11 vec4)
          VkBufferCreateInfo handInfo = bufferInfo;
          handInfo.size  = HandActorBytes;   // 05/12 round 3 step 2: + the actors' rows
          handInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
          VkMemoryRequirements handReq = { };

          if (vkf.CreateBuffer(g_device, &handInfo, nullptr, &e.handBuffers[i]) != VK_SUCCESS)
            return fail("no hands buffer");

          vkf.GetBufferMemoryRequirements(g_device, e.handBuffers[i], &handReq);
          VkMemoryAllocateInfo handMem = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
          handMem.allocationSize  = handReq.size;
          handMem.memoryTypeIndex = hostMemoryType(handReq.memoryTypeBits);
          VkDeviceMemory handMemory = VK_NULL_HANDLE;
          void* handMapped = nullptr;

          if (vkf.AllocateMemory(g_device, &handMem, nullptr, &handMemory) != VK_SUCCESS
           || vkf.BindBufferMemory(g_device, e.handBuffers[i], handMemory, 0) != VK_SUCCESS
           || vkf.MapMemory(g_device, handMemory, 0, VK_WHOLE_SIZE, 0, &handMapped) != VK_SUCCESS)
            return fail("no hands memory");

          e.handData[i] = static_cast<float*>(handMapped);
          std::memset(e.handData[i], 0, 176);
        }
      }

      // 19/11: timestamps for the GPU time (none if the queue cannot time: then only the CPU's is logged)
      {
        HMODULE vk = GetModuleHandleA("vulkan-1.dll");
        auto properties = vk ? reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
          reinterpret_cast<void*>(GetProcAddress(vk, "vkGetPhysicalDeviceProperties"))) : nullptr;
        VkPhysicalDeviceProperties props = { };

        if (properties) {
          properties(g_physical, &props);
          g_tickNs = props.limits.timestampPeriod;
        }

        VkQueryPoolCreateInfo queryInfo = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
        queryInfo.queryType  = VK_QUERY_TYPE_TIMESTAMP;
        queryInfo.queryCount = 2 * 2 * Slots;

        if (g_tickNs <= 0.0f || vkf.CreateQueryPool(g_device, &queryInfo, nullptr, &g_queries) != VK_SUCCESS)
          g_queries = VK_NULL_HANDLE;
      }

      g_ready = true;
      Logger::info("VR: FSR temporal: its Vulkan work set up");
      return true;
    }

    void waitEye(Eye& e) {
      vkf.WaitForFences(g_device, Slots, e.fences, VK_TRUE, 2000000000ull);
    }

    bool prepareEye(Eye& e, uint32_t eye, uint32_t rw, uint32_t rh, uint32_t dw, uint32_t dh, VkFormat outputFormat) {
      if ((e.context || e.fsr3Ready) && e.renderWidth == rw && e.renderHeight == rh && e.displayWidth == dw && e.displayHeight == dh
       && e.output.format == outputFormat)
        return true;

      waitEye(e);

      if (e.context) {
        ffxFsr2ContextDestroy(e.context);
        delete e.context;
        e.context = nullptr;
      }

      if (!createImage(e.motion, VK_FORMAT_R16G16_SFLOAT, rw, rh, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
        return fail("the motion image could not be made");

      if (!createImage(e.post, outputFormat, dw, dh, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
        return fail("the colour pass's picture could not be made");

      if (!createImage(e.cleanDepth, VK_FORMAT_R32_SFLOAT, rw, rh, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
        return fail("the clean depth could not be made");

      if (!createImage(e.output, outputFormat, dw, dh, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT
                                                 | VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return fail(str::format("the output image (format ", int(outputFormat), ") could not be made"));

      // 05/12 stage 1: the host upscales; no FFX context here (nothing of FFX is loaded in the game for it)
      if (g_hostWay) {
        e.fsr3Ready     = true;
        e.renderWidth   = rw;
        e.renderHeight  = rh;
        e.displayWidth  = dw;
        e.displayHeight = dh;
        e.hasBefore     = false;
        Logger::info(str::format("VR: Upscaler host: eye ", eye, "'s inputs made in the game (", rw, "x", rh, " -> ", dw, "x", dh, "), the upscaler in the host"));
        return true;
      }

      // 19/11: FSR 3.1's context for this eye (the same images given to it)
      if (g_version == 3) {
        std::string error;
        Logger::info(str::format("VR: FSR 3.1: making eye ", eye, "'s context (", rw, "x", rh, " -> ", dw, "x", dh, ")"));
        markCompiling(true);
        bool made = vrFsr3Prepare(eye, g_device, g_physical, vkf.getDeviceProcAddr, rw, rh, dw, dh, error);

        if (!made)
          markCompiling(false);

        if (!made)
          return fail("FSR 3.1: " + error);

        Logger::info(str::format("VR: FSR 3.1: eye ", eye, "'s context made (", vrFsr3LastMessage(), "): FSR 3.1 is drawing this eye"));

        e.fsr3Ready     = true;
        e.renderWidth   = rw;
        e.renderHeight  = rh;
        e.displayWidth  = dw;
        e.displayHeight = dh;
        e.hasBefore     = false;
        return true;
      }

      e.scratch.assign(ffxFsr2GetScratchMemorySizeVK(g_physical), 0);
      FfxFsr2ContextDescription desc = { };
      // 07/11 (user: the image black): the game's picture is not HDR, its exposure is 1 (FSR 2's own when none is
      // given); the automatic one came from the luminance pass, whose result made it black
      desc.flags         = 0;
      desc.maxRenderSize = { rw, rh };
      desc.displaySize   = { dw, dh };
      desc.device        = ffxGetDeviceVK(g_device);

      if (ffxFsr2GetInterfaceVK(&desc.callbacks, e.scratch.data(), e.scratch.size(), g_physical, vkf.getDeviceProcAddr) != FFX_OK)
        return fail("the Vulkan backend could not be set up");

      e.context = new FfxFsr2Context();
      Logger::info(str::format("VR: FSR temporal: making eye ", eye, "'s context (compiling its passes)"));
      markCompiling(true);
      FfxErrorCode made = ffxFsr2ContextCreate(e.context, &desc);
      markCompiling(false);

      if (made != FFX_OK) {
        delete e.context;
        e.context = nullptr;
        return fail("the context could not be made");
      }

      e.renderWidth  = rw;
      e.renderHeight = rh;
      e.displayWidth = dw;
      e.displayHeight = dh;
      e.hasBefore    = false;
      Logger::info(str::format("VR: FSR temporal: eye ", eye, " drawn at ", rw, "x", rh, ", enlarged to ", dw, "x", dh,
        " (output format ", int(outputFormat), ")"));
      return true;
    }

    // 19/11 (item B): a point's coordinates on a pose's axes (forward, right, up), and back
    VrVector3 onAxes(const VrGameCameraPose& p, const VrVector3& w) {
      return { vrDot(p.forward, w), vrDot(p.right, w), vrDot(p.up, w) };
    }

    VrVector3 offAxes(const VrGameCameraPose& p, const VrVector3& l) {
      return p.forward * l.x + p.right * l.y + p.up * l.z;
    }

    // The hands' capsules (from 12 cm behind the grip to 55 cm ahead of it: the gun; 13 cm round) in this camera's axes, and
    // each hand's motion: a point of this camera's axes, held by the hand, where it was in the previous camera's axes
    // 05/12 round 3 step 2: an actor's rigid motion as rows from this camera's axes to the previous camera's (as the hands'):
    // p_before = tB + sB RB RN^T (p - tN) / sN in the world; without a frame before (or on a reset) it stays put with the world
    void actorRows(const VrFsr2View& now, const VrFsr2View& before, const VrActorEntry& a, bool still, float* out) {
      auto apply = [&] (VrVector3 p, bool point) -> VrVector3 {
        if (still)
          return p;

        if (point)
          p = VrVector3 { p.x - a.now.pos[0], p.y - a.now.pos[1], p.z - a.now.pos[2] };

        const float* N = a.now.rot;
        const float* B = a.before.rot;
        VrVector3 l = { N[0] * p.x + N[3] * p.y + N[6] * p.z, N[1] * p.x + N[4] * p.y + N[7] * p.z, N[2] * p.x + N[5] * p.y + N[8] * p.z };
        float k = a.before.scale / a.now.scale;
        VrVector3 w = { k * (B[0] * l.x + B[1] * l.y + B[2] * l.z), k * (B[3] * l.x + B[4] * l.y + B[5] * l.z), k * (B[6] * l.x + B[7] * l.y + B[8] * l.z) };

        if (point)
          w = VrVector3 { w.x + a.before.pos[0], w.y + a.before.pos[1], w.z + a.before.pos[2] };

        return w;
      };

      const VrVector3 basis[3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
      VrVector3 col[3];

      for (uint32_t j = 0; j < 3; j++)
        col[j] = onAxes(before.pose, apply(offAxes(now.pose, basis[j]), false));

      VrVector3 t = onAxes(before.pose, apply(now.pose.position, true) - before.pose.position);
      const float tt[3] = { t.x, t.y, t.z };
      const VrVector3* c = col;

      for (uint32_t i = 0; i < 3; i++) {
        float* row = out + i * 4;
        row[0] = i == 0 ? c[0].x : i == 1 ? c[0].y : c[0].z;
        row[1] = i == 0 ? c[1].x : i == 1 ? c[1].y : c[1].z;
        row[2] = i == 0 ? c[2].x : i == 1 ? c[2].y : c[2].z;
        row[3] = tt[i];
      }
    }

    void fillHands(Eye& e, uint32_t slot, const VrFsr2View& now, const VrFsr2View& before, bool reset) {
      float* out = e.handData[slot];

      if (!out)
        return;

      std::memset(out, 0, 176);
      const float u = 70.0f;
      bool any = false;

      for (uint32_t h = 0; h < 2 && g_handMotion && !reset; h++) {
        if (!g_handsNowValid[h] || !g_handsBeforeValid[h])
          continue;

        const VrGameCameraPose& hn = g_handsNow[h];
        const VrGameCameraPose& hb = g_handsBefore[h];
        VrVector3 a = onAxes(now.pose, hn.position - hn.forward * (0.12f * u) - now.pose.position);
        VrVector3 b = onAxes(now.pose, hn.position + hn.forward * (0.55f * u) - now.pose.position);
        out[h * 4 + 0] = a.x; out[h * 4 + 1] = a.y; out[h * 4 + 2] = a.z; out[h * 4 + 3] = 0.13f * u;
        out[8 + h * 4 + 0] = b.x; out[8 + h * 4 + 1] = b.y; out[8 + h * 4 + 2] = b.z;

        // q = before-camera axes of ( Hb + Rhb * Rhn^T * (Pn + Rn v - Hn) - Pb )
        const VrVector3 basis[3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };
        VrVector3 col[3];

        for (uint32_t j = 0; j < 3; j++)
          col[j] = onAxes(before.pose, offAxes(hb, onAxes(hn, offAxes(now.pose, basis[j]))));

        VrVector3 t = onAxes(before.pose, hb.position + offAxes(hb, onAxes(hn, now.pose.position - hn.position)) - before.pose.position);
        const float cols[3][3] = { { col[0].x, col[0].y, col[0].z }, { col[1].x, col[1].y, col[1].z }, { col[2].x, col[2].y, col[2].z } };
        const float tt[3] = { t.x, t.y, t.z };

        for (uint32_t i = 0; i < 3; i++) {
          float* row = out + 16 + (h * 3 + i) * 4;
          row[0] = cols[0][i];
          row[1] = cols[1][i];
          row[2] = cols[2][i];
          row[3] = tt[i];
        }

        any = true;
      }

      out[40] = any ? 1.0f : 0.0f;
      out[41] = g_modwvrWay ? g_handReactive : 0.0f;   // 05/12: the capsules' pixels reactive (the MODWVR way; 0 = as before)

      if (any)
        e.handFrames++;
    }

    // The previous camera seen from the current one: its axes' rows and the current place, for the motion pass
    void motionPush(const VrFsr2View& now, const VrFsr2View& before, uint32_t w, uint32_t h, float out[24]) {
      const VrVector3 nowAxes[3]    = { now.pose.forward, now.pose.right, now.pose.up };
      const VrVector3 beforeAxes[3] = { before.pose.forward, before.pose.right, before.pose.up };
      VrVector3 delta = now.pose.position - before.pose.position;

      for (uint32_t i = 0; i < 3; i++) {
        for (uint32_t j = 0; j < 3; j++)
          out[i * 4 + j] = vrDot(beforeAxes[i], nowAxes[j]);

        out[i * 4 + 3] = vrDot(beforeAxes[i], delta);
      }

      out[12] = now.frustum.left;    out[13] = now.frustum.right;    out[14] = now.frustum.top;    out[15] = now.frustum.bottom;
      out[16] = before.frustum.left; out[17] = before.frustum.right; out[18] = before.frustum.top; out[19] = before.frustum.bottom;
      out[20] = now.nearPlane;       out[21] = now.farPlane;         out[22] = float(w);           out[23] = float(h);
    }

  }


  // d3d9_device.cpp
  extern float g_vrTemporalLodBias;

  // d3d9_common_texture.cpp reads this as images are made
  bool g_vrSampledAttachments = false;


  void vrFsr2Configure(bool enabled, float sharpness) {
    if (enabled) {
      if (FILE* f = std::fopen(CompilingMark, "r")) {
        std::fclose(f);
        Logger::warn("VR: FSR 3.1: the game stopped while FSR 3.1 was starting last time (fnvvr\\fsr3-compiling.txt): FSR 1 this time; delete the file to try again");
        enabled = false;
      }
    }

    g_wanted    = enabled;
    g_sharpness = std::clamp(sharpness, 0.0f, 1.0f);
    g_vrSampledAttachments = enabled;
    Logger::info(enabled ? str::format("VR: FSR temporal enlarges the eyes drawn smaller, sharpness ", g_sharpness)
                         : std::string("VR: FSR temporal off"));
  }


  void vrFsr2SetKeepSceneDepth(bool on) {
    g_keepDepth = on;
    Logger::info(on ? "VR: FSR 3.1: the depth FSR reads is the scene's, kept right after the first-person pass (d3d9.vrFsr3KeepSceneDepth)"
                    : "VR: FSR 3.1: the depth FSR reads is the one bound when the eye is copied (d3d9.vrFsr3KeepSceneDepth False: as before, all far)");
  }


  void vrFsr2SetNativeDump(bool on) {
    g_natDump = on;

    if (on)
      Logger::info("VR: FSR 3.1 native dump ON (d3d9.vrFsr31NativeDump): eye 0, 9 frames in a row (the 9th FFX's debug view, one flash) at its frames 2400, 4800 and 7200, the middle 1024x1024 of the output, into fnvvr\\fsr3-debug\\nat*");
  }

  // 11/12 (fsr31dumpcedo-1112): up to 3 burst starts, "300 900 1800" by default (each at least 30 frames after the context: the history full)
  void vrFsr2SetNativeDumpFrames(const std::string& frames) {
    uint32_t at[3] = { 300u, 900u, 1800u };
    uint32_t n = 0;
    const char* s = frames.c_str();

    while (*s && n < 3) {
      char* end = nullptr;
      unsigned long v = std::strtoul(s, &end, 10);

      if (end == s) {
        s++;
        continue;
      }

      at[n++] = uint32_t(std::max(30ul, std::min(v, 1000000ul)));
      s = end;
    }

    std::memcpy(g_natDumpAt, at, sizeof(at));

    if (g_natDump)
      Logger::info(str::format("VR: FSR 3.1 native dump (fsr31dumpcedo-1112, d3d9.vrFsr31NativeDumpFrames): the bursts start at eye 0's FSR frames ",
        g_natDumpAt[0], ", ", g_natDumpAt[1], " and ", g_natDumpAt[2], " (9 frames each, the 9th FFX's debug view = one flash); files fnvvr\fsr3-debug\nat<start>-*"));
  }

  void vrFsr2SetDump(bool on) {
    g_dump = on;

    if (on)
      Logger::info("VR: FSR 3.1: eye 0 dumped at frames 600, 601, 1500, 1501, 2400, 2401 into fnvvr\\fsr3-debug (d3d9.vrFsr3Dump)");
  }


  void vrFsr2SetFsr3Diagnosis(bool debugView, float mvX, float mvY, bool depthInverted, bool depthInfinite, bool swapNearFar) {
    vrFsr3SetDiagnosis(debugView, mvX, mvY, depthInverted, depthInfinite, swapNearFar);
    Logger::info(str::format("VR: FSR 3.1: diagnosis: debug view ", debugView ? "ON" : "off", " (d3d9.vrFsr3DebugView), motion vector scale x ",
      mvX, " ", mvY, " (d3d9.vrFsr3MvScale), depth told inverted ", depthInverted ? "ON" : "off", " (d3d9.vrFsr3DepthInverted), infinite ",
      depthInfinite ? "ON" : "off", " (d3d9.vrFsr3DepthInfinite), near and far swapped ", swapNearFar ? "ON" : "off", " (d3d9.vrFsr3SwapNearFar)"));
  }


  void vrFsr2KeepSceneDepth(uint32_t eye) {
    if (eye > 1 || !g_keepDepth || !vrFsr2Wanted() || !g_ready || !g_d3d9)
      return;

    Eye& e = g_eyes[eye];
    Com<IDirect3DSurface9> depth;
    Com<ID3D9VkInteropDevice> interop;
    Com<ID3D9VkInteropTexture> depthTex;

    if (FAILED(g_d3d9->GetDepthStencilSurface(&depth)) || depth == nullptr
     || FAILED(g_d3d9->QueryInterface(__uuidof(ID3D9VkInteropDevice), reinterpret_cast<void**>(&interop)))
     || FAILED(depth->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&depthTex))))
      return;

    VkImage image = VK_NULL_HANDLE;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageCreateInfo info = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };

    if (FAILED(depthTex->GetVulkanImageInfo(&image, &layout, &info)) || !isDepthFormat(info.format))
      return;

    if (!e.keepCmd) {
      VkCommandBufferAllocateInfo alloc = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
      alloc.commandPool        = g_pool;
      alloc.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      alloc.commandBufferCount = 1;
      VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
      fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;

      if (vkf.AllocateCommandBuffers(g_device, &alloc, &e.keepCmd) != VK_SUCCESS
       || vkf.CreateFence(g_device, &fenceInfo, nullptr, &e.keepFence) != VK_SUCCESS) {
        e.keepCmd = VK_NULL_HANDLE;
        Logger::warn("VR: FSR 3.1: the scene's depth cannot be kept (no command buffer)");
        g_keepDepth = false;
        return;
      }
    }

    VkImageAspectFlags aspect = VK_IMAGE_ASPECT_DEPTH_BIT | (hasStencil(info.format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);

    if (e.sceneDepth.image == VK_NULL_HANDLE || e.sceneDepth.width != info.extent.width || e.sceneDepth.height != info.extent.height
     || e.sceneDepth.format != info.format || e.sceneDepth.samples != info.samples) {
      vkf.WaitForFences(g_device, 1, &e.keepFence, VK_TRUE, 2000000000ull);

      if (!createImage(e.sceneDepth, info.format, info.extent.width, info.extent.height,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, info.samples)) {
        Logger::warn("VR: FSR 3.1: the scene's depth cannot be kept (no image)");
        g_keepDepth = false;
        return;
      }

      e.sceneDepth.samples = info.samples;
      e.sceneDepthLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    }

    // The last copy done before this one is recorded (its command buffer is reused)
    vkf.WaitForFences(g_device, 1, &e.keepFence, VK_TRUE, 2000000000ull);
    vkf.ResetFences(g_device, 1, &e.keepFence);
    VkCommandBuffer cmd = e.keepCmd;
    vkf.ResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkf.BeginCommandBuffer(cmd, &begin);
    barrier(cmd, image, aspect, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    barrier(cmd, e.sceneDepth.image, aspect, e.sceneDepthLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy copy = { };
    copy.srcSubresource = { aspect, 0, 0, 1 };
    copy.dstSubresource = { aspect, 0, 0, 1 };
    copy.extent         = { info.extent.width, info.extent.height, 1 };
    vkf.CmdCopyImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e.sceneDepth.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    barrier(cmd, e.sceneDepth.image, aspect, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    barrier(cmd, image, aspect, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout);

    if (vkf.EndCommandBuffer(cmd) != VK_SUCCESS)
      return;

    // After all the game has drawn so far (the scene and the first-person pass)
    interop->FlushRenderingCommands();
    interop->LockSubmissionQueue();
    VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.commandBufferCount = 1;
    submit.pCommandBuffers    = &cmd;
    VkResult result = vkf.QueueSubmit(g_queue, 1, &submit, e.keepFence);
    interop->ReleaseSubmissionQueue();

    if (result != VK_SUCCESS)
      return;

    e.sceneDepthLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    e.sceneDepthFrame  = g_sceneFrame;
    e.keptSurface      = depth.ptr();
  }


  // 08/12 (fgfsr4-0812, d3d9.vrFrameGenTemporalLens): the last upscaled eye's lenses (tangents left right top bottom)
  namespace {
    struct LensNote { bool valid = false, crop = false; float full[4] = { }, colour[4] = { }, eye[4] = { }; };
    LensNote g_lensNote[2];
  }

  bool vrFsr2LensOf(uint32_t eye, float full[4], float colour[4], float eyeLens[4], bool& crop) {
    if (eye > 1 || !g_lensNote[eye].valid)
      return false;

    const LensNote& n = g_lensNote[eye];
    std::memcpy(full, n.full, sizeof(n.full));
    std::memcpy(colour, n.colour, sizeof(n.colour));
    std::memcpy(eyeLens, n.eye, sizeof(n.eye));
    crop = n.crop;
    return true;
  }


  void vrFsr2NoteMeant(uint32_t eye, const VrGameFrustum& frustum) {
    if (eye > 1)
      return;

    g_eyes[eye].meant    = frustum;
    g_eyes[eye].hasMeant = true;
  }


  void vrFsr2NoteSceneCamera(uint32_t eye, const VrGameCameraState& camera) {
    if (eye > 1)
      return;

    g_eyes[eye].scene      = camera;
    g_eyes[eye].sceneFrame = g_sceneFrame;
  }


  void vrFsr2SetNear(float metres, bool check) {
    g_nearReactive = std::max(0.0f, metres) * 70.0f;
    g_check        = check;
  }


  void vrFsr2SetDiagnosis(float jitterScale, const std::string& tell, bool zeroMotion, bool squarePixels) {
    g_squarePixels = squarePixels;
    g_jitterScale = std::clamp(jitterScale, -1.0f, 2.0f);
    g_tellFlipX   = tell == "flipx" || tell == "flipxy";
    g_tellFlipY   = tell == "flipy" || tell == "flipxy";
    g_zeroMotion  = zeroMotion;
    Logger::info(str::format("VR: FSR temporal: diagnosis: jitter scale ", g_jitterScale, " (d3d9.vrFsr2Jitter), told to FSR ",
      tell, " (d3d9.vrFsr2JitterTell), motion vectors ", zeroMotion ? "zero" : "on", " (d3d9.vrFsr2MotionVectors), the same enlargement both ways ",
      squarePixels ? "yes" : "no", " (d3d9.vrFsr2SquarePixels)"));
  }


  void vrFsr2SetColour(float cool, float saturation) {
    g_cool     = std::clamp(cool, 0.0f, 6.0f);
    g_saturate = std::clamp(saturation, 0.5f, 2.0f);
  }


  void vrFsr2SetSharpness(float sharpness) {
    g_sharpness = std::clamp(sharpness, 0.0f, 1.0f);
  }


  bool vrFsr2Wanted() {
    return g_wanted && !g_failed;
  }


  void vrFsr2SetTest(uint32_t test) {
    if (test != g_test)
      Logger::info(str::format("VR: FSR temporal: test ", test, " (0 as made, 1 no motion, 2 no jitter, 3 jitter reversed, 4 Y reversed, 5 X reversed)"));

    g_test = test;
  }


  uint32_t vrFsr2Test() {
    return g_test;
  }


  void vrFsr2Jitter(VrGameFrustum& frustum) {
    if (!vrFsr2Wanted() || !g_renderWidth || !g_renderHeight || !g_displayWidth || g_test == 2 || g_jitterScale == 0.0f)
      return;

    float x = 0.0f, y = 0.0f;
    int32_t phases = ffxFsr2GetJitterPhaseCount(int32_t(g_cropWidth ? g_cropWidth : g_renderWidth), int32_t(g_displayWidth));
    ffxFsr2GetJitterOffset(&x, &y, g_jitterIndex, phases);
    x *= g_jitterScale;
    y *= g_jitterScale;

    // As FSR 2 has it: the projection moved by (2x / width, -2y / height) in clip space
    float dx = -x * (frustum.right - frustum.left) / float(g_renderWidth);
    float dy =  y * (frustum.top - frustum.bottom) / float(g_renderHeight);
    frustum.left   += dx;
    frustum.right  += dx;
    frustum.top    += dy;
    frustum.bottom += dy;
  }


  static bool g_fallbackColumns = true;

  void vrFsr2SetFallbackColumns(bool on) {
    g_fallbackColumns = on;
    Logger::info(on ? "VR: FSR 1 under the temporal upscaler (asyncfix0812, d3d9.vrFsr2FallbackColumns): a frame FSR 1 draws (the host starting, "
                      "its slot busy, a post effect) enlarges only the eye's own columns of the widened drawing, and the frame gen reads it through "
                      "their lenses"
                    : "VR: FSR 1 under the temporal upscaler: the whole widened drawing enlarged into the eye, as before (d3d9.vrFsr2FallbackColumns False)");
  }


  bool vrFsr2ColumnsOf(const VrGameFrustum& view, uint32_t targetW, uint32_t targetH, uint32_t& x, uint32_t& w,
                       float full[4], float colour[4], float eyeLens[4]) {
    if (!g_fallbackColumns || !vrFsr2Wanted() || !g_crop || !targetW || !targetH || view.right <= view.left || view.top <= view.bottom)
      return false;

    // 08/12 (eyeshape0812): the eye's own frustum over the whole target: its "columns" are all of it, every lens the eye's
    if (g_eyeShape) {
      x = 0;
      w = targetW;
      full[0] = colour[0] = eyeLens[0] = view.left;
      full[1] = colour[1] = eyeLens[1] = view.right;
      full[2] = colour[2] = eyeLens[2] = view.top;
      full[3] = colour[3] = eyeLens[3] = view.bottom;
      return true;
    }

    // (vr_fsr2's own crop, vrFsr2Upscale: the same whole columns)
    const float wide = (view.top - view.bottom) * float(targetW) / float(targetH);
    const float left = 0.5f * (view.left + view.right) - 0.5f * wide;
    x = uint32_t(std::max(0L, std::lround((view.left - left) / wide * float(targetW))));
    if (x >= targetW)
      return false;
    w = uint32_t(std::lround((view.right - view.left) / wide * float(targetW)));
    w = std::min(w, targetW - x);
    if (!w)
      return false;

    full[0] = left; full[1] = left + wide; full[2] = view.top; full[3] = view.bottom;
    colour[0] = left + wide * float(x) / float(targetW);
    colour[1] = left + wide * float(x + w) / float(targetW);
    colour[2] = view.top; colour[3] = view.bottom;
    eyeLens[0] = view.left; eyeLens[1] = view.right; eyeLens[2] = view.top; eyeLens[3] = view.bottom;
    return true;
  }


  void vrFsr2Widen(VrGameFrustum& frustum, float aspect) {
    // 08/12 (eyeshape0812): not widened - the eye's own frustum over the whole target
    if (!vrFsr2Wanted() || !g_crop || g_eyeShape || aspect <= 0.0f)
      return;

    float wide = (frustum.top - frustum.bottom) * aspect;
    float mid  = 0.5f * (frustum.left + frustum.right);
    frustum.left  = mid - 0.5f * wide;
    frustum.right = mid + 0.5f * wide;
  }


  void vrFsr2SetLive(float sharpness, float reactive, float nearMetres, bool jitter, float velocity, bool resetOnJump) {
    bool changed = sharpness != g_sharpness || reactive != g_reactiveValue || nearMetres * 70.0f != g_nearReactive
                || (jitter ? 1.0f : 0.0f) != g_jitterScale || velocity != g_velocity || resetOnJump != g_resetOnJump;
    g_sharpness     = std::clamp(sharpness, 0.0f, 1.0f);
    g_reactiveValue = std::clamp(reactive, 0.0f, 1.0f);
    g_nearReactive  = std::max(0.0f, nearMetres) * 70.0f;
    g_jitterScale   = jitter ? 1.0f : 0.0f;
    g_velocity      = std::clamp(velocity, 0.0f, 1.0f);
    g_resetOnJump   = resetOnJump;

    if (changed)
      Logger::info(str::format("VR: FSR 3.1: sharpness ", g_sharpness, ", near reactive ", g_reactiveValue, " under ", nearMetres,
        " m, jitter ", jitter ? "on" : "off", ", velocity factor ", g_velocity, ", history reset on jumps ", resetOnJump ? "on" : "off"));
  }


  void vrFsr2SetGameMsaa(uint32_t samples) {
    g_gameMsaa = samples > 1;
    Logger::info(str::format("VR: FSR 3.1: the game's MSAA ", samples > 1 ? str::format(samples, "x with alpha to coverage, resolved before FSR 3.1")
      : std::string("off"), " (the VR menu)"));
  }


  void vrFsr2CaptureScene(uint32_t eye, uint32_t which) {
    if (eye > 1 || which > 1 || g_transparency <= 0.0f || g_version != 3 || !vrFsr2Wanted() || !g_d3d9)
      return;

    Com<IDirect3DSurface9> target;
    D3DSURFACE_DESC desc = { };

    if (FAILED(g_d3d9->GetRenderTarget(0, &target)) || target == nullptr || FAILED(target->GetDesc(&desc))) {
      g_sceneCopyFailed++;
      return;
    }

    if (g_sceneCopy[eye][which] == nullptr || g_sceneCopyW[eye] != desc.Width || g_sceneCopyH[eye] != desc.Height
     || g_sceneCopyFormat[eye] != desc.Format) {
      for (uint32_t k = 0; k < 2; k++) {
        g_sceneCopy[eye][k] = nullptr;

        if (FAILED(g_d3d9->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT,
              &g_sceneCopy[eye][k], nullptr))) {
          g_sceneCopy[eye][0] = g_sceneCopy[eye][1] = nullptr;
          g_sceneCopyFailed++;
          return;
        }
      }

      g_sceneCopyW[eye] = desc.Width;
      g_sceneCopyH[eye] = desc.Height;
      g_sceneCopyFormat[eye] = desc.Format;
      Logger::info(str::format("VR: FSR 3.1: eye ", eye, "'s scene copied before and after its transparent draws (item C): ",
        desc.Width, "x", desc.Height, " format ", uint32_t(desc.Format), ", multisample ", uint32_t(desc.MultiSampleType)));
    }

    Com<IDirect3DSurface9> copy;

    if (FAILED(g_sceneCopy[eye][which]->GetSurfaceLevel(0, &copy))
     || FAILED(g_d3d9->StretchRect(target.ptr(), nullptr, copy.ptr(), nullptr, D3DTEXF_NONE))) {
      g_sceneCopyFailed++;
      return;
    }

    g_sceneCopyFrame[eye][which] = g_sceneFrame;
  }


  void vrFsr2SetHands(const VrGameCameraPose hands[2], const bool valid[2]) {
    for (uint32_t h = 0; h < 2; h++) {
      g_handsNow[h]      = hands[h];
      g_handsNowValid[h] = valid[h];
    }
  }


  void vrFsr2SetHandMotion(bool on) {
    if (on != g_handMotion)
      Logger::info(on ? "VR: FSR 3.1: the hands and the gun move with the controllers (item B: their capsules' own motion vectors)"
                      : "VR: FSR 3.1: the hands and the gun move with the world (item B off)");

    g_handMotion = on;
  }


  void vrFsr2SetTransparency(float strength) {
    if (strength != g_transparency)
      Logger::info(strength > 0.0f ? str::format("VR: FSR 3.1: reactive mask of the transparent draws (item C) on, strength ", strength)
                                   : std::string("VR: FSR 3.1: reactive mask of the transparent draws (item C) off"));

    g_transparency = std::max(0.0f, strength);
  }


  void vrFsr2SetCleanDots(bool on) {
    if (on != g_cleanDots)
      Logger::info(on ? "VR: FSR 3.1: black dots cleaned (the depth and the vectors FSR reads never NaN, its output never NaN)"
                      : "VR: FSR 3.1: black dots not cleaned");

    g_cleanDots = on;
  }


  void vrFsr2SetExtraCas(float strength) {
    strength = std::clamp(strength, 0.0f, 1.0f);

    if (strength != g_extraCas)
      Logger::info(str::format("VR: FSR 3.1: extra CAS sharpening ", strength > 0.0f ? str::format(strength) : std::string("off")));

    g_extraCas = strength;
  }


  // d3d9_device.cpp
  extern float    g_vrSoftAlpha;
  extern uint32_t g_vrSoftAlphaFrame;

  void vrFsr2SetSoftAlpha(bool on) {
    // 19/11: with the game's MSAA, alpha to coverage softens the edges: no moving of the reference
    on = on && !g_gameMsaa;

    // 05/12 (FSR 4 quality round, self-test --fsr-foliage): with the external upscaler the moved reference is what flickers -
    // still blades through FSR 4: 14.76 / 255 of spread with it against 0.96 without, the error 13.27 against 5.45
    if (on && g_hostWay) {
      Logger::info("VR: FSR 3.1: soft foliage and fences OFF with the external upscaler (FSR 4 turns the moved alpha reference into "
                   "flicker: self-test 14.76 / 255 against 0.96 without)");
      on = false;
    }
    float value = on ? 48.0f : 0.0f;

    if (value != g_vrSoftAlpha)
      Logger::info(on ? "VR: FSR 3.1: soft foliage and fences (the alpha test's reference moved +-48 of 255 over 8 frames)"
                      : "VR: FSR 3.1: soft foliage and fences off");

    g_vrSoftAlpha = value;
  }


  void vrFsr2SetLodBiasValue(float bias) {
    g_vrTemporalLodBias = bias;
    Logger::info(str::format("VR: FSR temporal: texture LOD bias ", bias, " (the VR menu)"));
  }


  void vrFsr2SetVersion(uint32_t version) {
    g_version = version == 3 ? 3 : 2;
  }


  void vrFsr2SetCrop(bool crop) {
    g_crop = crop;
  }


  void vrFsr2SetModwvrWay(bool on, float handReactive, float sharpness, float ratio, const char* name) {
    g_modwvrWay    = on;
    g_handReactive = std::clamp(handReactive, 0.0f, 1.0f);
    g_waySharpness = std::clamp(sharpness, 0.0f, 1.0f);
    g_wayRatio     = ratio;
    g_wayName      = name ? name : "";
    Logger::info(str::format("VR: FSR 3.1 (the MODWVR way, d3d9.vrImageMode 1): ", g_wayName, " (the game drawn 1/", ratio, " of the output a side);",
      " held every frame: the game's MSAA OFF (no resolved picture), jitter ON (told to FSR as drawn), only the eye's own columns,",
      " the scene's depth kept after the first-person pass, the hands' capsules moved with the controllers and reactive ", g_handReactive,
      " (d3d9.vrTemporalHandReactive; no object motion yet), particles / water by the transparency mask, mip bias log2(1/", ratio,
      ") - 1, RCAS sharpness ", g_waySharpness, "; FSR 1's tunnel / thermal / night vision / marks / rest frame / blink drawn over its output"));
  }


  void vrFsr2SetModwvrImage(bool on) {
    g_mwImage = on;
    if (on)
      Logger::info("VR: Image: 'Imagem: como o MODWVR (FSR 4)' (fsr4-0812): held every frame: extra CAS 0, the hands' reactive 0, the MODWVR way's "
        "settings; the external upscaler draws only the Fov Render window (d3d9.vrFovRender), the host's edge pass the rest; every history reset logged");
  }


  void vrFsr2SetNative(bool on, float sharpness, uint32_t poolPerSet) {
    g_native      = on;
    g_nativeSharp = std::clamp(sharpness, 0.0f, 1.0f);
    vrFsr3SetNative(on, poolPerSet);
    if (on)
      Logger::info(str::format("VR: FSR 3.1 native (fsr31nativo-1112): held every frame: RCAS ", g_nativeSharp, ", extra CAS 0, reactive 0 (hands, near,",
        " transparency), soft foliage off, velocity factor 1 (AMD's), the actor vectors / object motion read without the host; contexts with",
        " DYNAMIC_RESOLUTION only; the FFX descriptor pool ", poolPerSet ? str::format(poolPerSet, " of each type a set") : std::string("AMD's (512 a set)")));
  }


  bool vrFsr2Native() {
    return g_native && g_modwvrWay && vrFsr2Wanted();
  }


  void vrFsr2SetNativeParity(bool ownSharpen, bool noAttached, bool hisFov, bool reactive, bool bodyMotion) {
    g_natOwnSharpen = ownSharpen;
    g_natNoAttached = noAttached;
    g_natHisFov     = hisFov;
    g_natReactive   = reactive;
    g_natBody       = bodyMotion;
    vrFsr3SetNativeOwnSharpen(ownSharpen);
    Logger::info(str::format("VR: FSR 3.1 native as MODWVR (fsr31igual-1112): FFX's RCAS ", ownSharpen ? "OFF, his lobe clamp(..,-0.1875,0) x Sharpness in our output pass"
      : "on (s = 1 + log2(Sharpness)/2, the first build)", " (d3d9.vrFsr31NativeOutputSharpen); the riding cabin's 'not moved' ",
      noAttached ? "off" : "on", " (d3d9.vrFsr31NativeNoAttached); vertical FOV ", hisFov ? "atan(top) - atan(bottom)" : "2 atan(half height)",
      " (d3d9.vrFsr31NativeFov); reactive ", reactive ? "ONLY his masked draws (PARTICLE / PRECIP / BEAM / BOLT / WATER), min(.., 0.9)" : "0 everywhere",
      " (d3d9.vrFsr31NativeReactive); body motion for palettes past c127 ", bodyMotion ? "on" : "off", " (d3d9.vrFsr31NativeBodyMotion)"));
  }


  void vrFsr2SetEyeShape(bool on) {
    g_eyeShape = on;
  }


  void vrFsr2SetHostWay(bool on) {
    g_hostWay = on;
  }


  // 06/12 round 9: riding a vehicle (vr_openxr_backend's ride note, from the renderer each frame)
  void vrFsr2SetRiding(bool riding) {
    static bool logged = false;

    if (riding && !logged && g_attachedUnits > 0.0f) {
      logged = true;
      Logger::info(str::format("VR: FSR temporal: riding: what is nearer than ", g_attachedUnits / 70.0f, " m rides with the camera, its vectors "
        "'not moved' (d3d9.vrFsr2VehicleAttachedMetres; line 'check attached/world')"));
    }

    g_riding = riding && g_attachedUnits > 0.0f;
  }


  void vrFsr2SetVehicleAttached(float metres) {
    g_attachedUnits = std::clamp(metres, 0.0f, 20.0f) * 70.0f;
  }


  // 06/12 round 9: the address space ran low in this mode last time (fnvvr\fsr3-memoria-baixa.txt)
  bool vrFsr2MemoryLowLastTime(std::string& why) {
    std::ifstream f("fnvvr\\fsr3-memoria-baixa.txt");

    if (!f)
      return false;

    std::getline(f, why);
    return true;
  }


  // 06/12 round 10: the size step the guard asks for (0 none, 1 = 125 %, 2 = 100 % of the headset's area at most)
  int vrFsr2MemoryStep() {
    std::ifstream f("fnvvr\\fsr3-memoria-baixa.txt");
    int step = 0;

    if (f)
      f >> step;

    return std::clamp(step, 0, 2);
  }


  // 05/12 (FSR 4 quality round, the VR menu's "Nitidez do upscaler externo"): FSR 4's own RCAS (0 = off), sent with every post
  // 05/12 round 4: FSR temporal's Vulkan work (its passes compiled) made on a main-menu / loading frame, not on the first frame of play
  void vrFsr2Warmup(IDirect3DDevice9* device) {
    static bool done = false;

    if (done || !device || !vrFsr2Wanted() || g_ready)
      return;

    done = true;
    auto t0 = std::chrono::steady_clock::now();
    bool ok = initialise(device);
    Logger::info(str::format("VR: Main menu warm-up: FSR temporal's Vulkan work made ahead in ",
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), " ms", ok ? "" : " (it FAILED: FSR 1 as before)"));
  }


  void vrFsr2SetHostSharpness(float sharpness) {
    float value = std::clamp(sharpness, 0.0f, 1.0f);

    if (value != g_waySharpness)
      Logger::info(str::format("VR: Upscaler host: its sharpening (FSR 4's RCAS) ", value, value > 0.0f ? "" : " = off",
        " (the VR menu's 'Nitidez do upscaler externo'; the extra CAS row is separate and runs after it)"));

    g_waySharpness = value;
  }


  bool vrFsr2ModwvrWay() {
    return g_modwvrWay && vrFsr2Wanted();
  }



  void vrFsr2SetLodBias(float drawnScale) {
    g_vrTemporalLodBias = drawnScale > 0.0f && drawnScale < 1.0f ? std::log2(drawnScale) - 1.0f : 0.0f;

    // 05/12 (FSR 4 quality round): the external upscaler at native AA (drawn = output): AMD's table gives -1 there too
    if (g_hostWay && drawnScale >= 0.999f && drawnScale <= 1.001f)
      g_vrTemporalLodBias = -1.0f;
    Logger::info(str::format("VR: FSR temporal: texture LOD bias ", g_vrTemporalLodBias, " (AMD: log2(drawn / output) - 1)"));
  }


  // 05/12 round 3 (item 3): the panel probe (see vr_fsr2.h)
  namespace {
    constexpr uint32_t ProbeRing = 4;
    VkQueryPool     g_probePool = VK_NULL_HANDLE;
    VkCommandBuffer g_probeCmd[ProbeRing] = { };
    VkFence         g_probeFence[ProbeRing] = { };
    bool            g_probeUsed[ProbeRing] = { }, g_probeFailed = false;
    int32_t         g_probeEye[ProbeRing][2] = { };
    uint32_t        g_probeNext = 0;
    uint64_t        g_probeFrames = 0, g_probeEarly = 0, g_probeLogged = 0;
    double          g_probeMinMs = 1e9, g_probeSumMs = 0.0;

    void probeRead(uint32_t k) {
      uint64_t probe = 0, ends[2] = { };

      if (vkf.GetQueryPoolResults(g_device, g_probePool, k, 1, sizeof(probe), &probe, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
        return;

      double margin = 1e9;

      for (uint32_t eye = 0; eye < 2; eye++) {
        if (g_probeEye[k][eye] < 0)
          continue;

        if (vkf.GetQueryPoolResults(g_device, g_queries, uint32_t(g_probeEye[k][eye]), 1, sizeof(uint64_t), &ends[eye], sizeof(uint64_t),
              VK_QUERY_RESULT_64_BIT) != VK_SUCCESS || !ends[eye])
          return;

        margin = std::min(margin, (double(probe) - double(ends[eye])) * double(g_tickNs) / 1.0e6);
      }

      if (margin > 1e8)
        return;

      g_probeFrames++;
      g_probeSumMs += margin;
      g_probeMinMs = std::min(g_probeMinMs, margin);

      if (margin < -1.0)
        g_probeEarly++;

      if (g_probeFrames >= 900) {
        Logger::info(str::format("VR: Upscaler host: panel order over ", g_probeFrames, " frames: the panels' submission started ",
          g_probeSumMs / double(g_probeFrames), " ms after the later eye's copy of the host's result ended on average (least ", g_probeMinMs,
          " ms); ", g_probeEarly, " frames started over 1 ms BEFORE it (", g_probeEarly ? "the queue went past the wait: panels can be overwritten"
          : "none: the panels always come after the result", ")"));
        g_probeFrames = g_probeEarly = 0;
        g_probeSumMs = 0.0;
        g_probeMinMs = 1e9;
      }
    }
  }


  void vrFsr2PanelProbe(IDirect3DDevice9* device) {
    if (!g_hostWay || !g_ready || !g_queries || g_probeFailed || !device)
      return;

    if (g_probePool == VK_NULL_HANDLE) {
      VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
      qi.queryType  = VK_QUERY_TYPE_TIMESTAMP;
      qi.queryCount = ProbeRing;
      VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
      ai.commandPool = g_pool;
      ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      ai.commandBufferCount = ProbeRing;
      VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
      bool ok = vkf.CreateQueryPool(g_device, &qi, nullptr, &g_probePool) == VK_SUCCESS
             && vkf.AllocateCommandBuffers(g_device, &ai, g_probeCmd) == VK_SUCCESS;

      for (uint32_t k = 0; ok && k < ProbeRing; k++)
        ok = vkf.CreateFence(g_device, &fi, nullptr, &g_probeFence[k]) == VK_SUCCESS;

      if (!ok) {
        g_probeFailed = true;
        Logger::warn("VR: Upscaler host: the panel probe could not be made (no proof of the panels' order this session)");
        return;
      }

      Logger::info("VR: Upscaler host: panel probe on (a timestamp just before the panels against each eye's copy of the host's result)");
    }

    // the probes done since: read
    for (uint32_t k = 0; k < ProbeRing; k++) {
      if (g_probeUsed[k] && vkf.WaitForFences(g_device, 1, &g_probeFence[k], VK_TRUE, 0) == VK_SUCCESS) {
        probeRead(k);
        g_probeUsed[k] = false;
      }
    }

    uint32_t k = g_probeNext;

    if (g_probeUsed[k])
      return;   // (still running: this frame not probed)

    g_probeNext = (g_probeNext + 1) % ProbeRing;
    Com<ID3D9VkInteropDevice> interop;

    if (FAILED(device->QueryInterface(__uuidof(ID3D9VkInteropDevice), reinterpret_cast<void**>(&interop))))
      return;

    vkf.ResetFences(g_device, 1, &g_probeFence[k]);
    vkf.ResetCommandBuffer(g_probeCmd[k], 0);
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkf.BeginCommandBuffer(g_probeCmd[k], &bi);
    vkf.CmdResetQueryPool(g_probeCmd[k], g_probePool, k, 1);
    vkf.CmdWriteTimestamp(g_probeCmd[k], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_probePool, k);
    vkf.EndCommandBuffer(g_probeCmd[k]);
    g_probeEye[k][0] = g_eyes[0].lastQuery;
    g_probeEye[k][1] = g_eyes[1].lastQuery;

    interop->FlushRenderingCommands();
    interop->LockSubmissionQueue();
    VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &g_probeCmd[k];
    VkResult r = vkf.QueueSubmit(g_queue, 1, &submit, g_probeFence[k]);
    interop->ReleaseSubmissionQueue();
    g_probeUsed[k] = r == VK_SUCCESS;
  }


  void vrFsr2EndFrame() {
    vrActorMaskEndFrame();   // 05/12 round 3 step 2
    // 19/11 (item B): this frame's hands are the next frame's previous ones
    for (uint32_t h = 0; h < 2; h++) {
      g_handsBefore[h]      = g_handsNow[h];
      g_handsBeforeValid[h] = g_handsNowValid[h];
      g_handsNowValid[h]    = false;
    }

    g_jitterIndex++;
    g_vrSoftAlphaFrame++;
    g_sceneFrame++;
  }


  bool vrFsr2Upscale(IDirect3DDevice9* device, uint32_t eye, IDirect3DSurface9* color, IDirect3DSurface9* depth,
      IDirect3DSurface9* destination, const VrFsr2View& view) {
    if (!vrFsr2Wanted() || eye > 1 || !color || !depth || !destination || !initialise(device))
      return false;

    g_d3d9 = device;

    Com<ID3D9VkInteropDevice>  interop;
    Com<ID3D9VkInteropTexture> colorTex, depthTex, eyeTex;

    if (FAILED(device->QueryInterface(__uuidof(ID3D9VkInteropDevice), reinterpret_cast<void**>(&interop)))
     || FAILED(color->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&colorTex)))
     || FAILED(depth->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&depthTex)))
     || FAILED(destination->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&eyeTex))))
      return fail("the images have no Vulkan interop");

    VkImage colorImage = VK_NULL_HANDLE, depthImage = VK_NULL_HANDLE, eyeImage = VK_NULL_HANDLE;
    VkImageLayout colorLayout, depthLayout, eyeLayout;
    VkImageCreateInfo colorInfo = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    VkImageCreateInfo depthInfo = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    VkImageCreateInfo eyeInfo   = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };

    if (FAILED(colorTex->GetVulkanImageInfo(&colorImage, &colorLayout, &colorInfo))
     || FAILED(depthTex->GetVulkanImageInfo(&depthImage, &depthLayout, &depthInfo))
     || FAILED(eyeTex->GetVulkanImageInfo(&eyeImage, &eyeLayout, &eyeInfo)))
      return fail("the images' Vulkan handles could not be read");

    Eye& e = g_eyes[eye];

    // 05/12 (FSR 4 quality round): no soft foliage with the external upscaler, whatever set it (see vrFsr2SetSoftAlpha)
    if (g_hostWay && g_vrSoftAlpha != 0.0f) {
      static bool softAlphaHostLogged = false;

      if (!softAlphaHostLogged) {
        softAlphaHostLogged = true;
        Logger::info("VR: FSR 3.1: soft foliage held OFF with the external upscaler");
      }

      g_vrSoftAlpha = 0.0f;
    }

    // 05/12 (d3d9.vrImageMode 1): the MODWVR way's settings held (the old FSR 3.1 rows and dxvk.conf's diagnosis cannot undo them)
    if (g_modwvrWay) {
      g_jitterScale  = 1.0f;
      g_tellFlipX    = false;
      g_tellFlipY    = false;
      g_zeroMotion   = false;
      g_handMotion   = true;
      g_cleanDots    = true;
      g_resetOnJump  = true;
      g_crop         = true;
      g_keepDepth    = true;
      g_sharpness    = g_waySharpness;
      g_transparency = g_hostWay ? 0.0f : std::max(g_transparency, 2.0f);
      if (g_hostWay)
        g_nearReactive = 0.0f;   // 05/12 stage 1: the near-distance mask off (the vehicle's cabin was all reactive)
      if (g_mwImage) {           // 08/12 (fsr4-0812): as MODWVR: no extra CAS after the upscaler, no reactive hands
        g_extraCas     = 0.0f;
        g_handReactive = 0.0f;
      }
      // 11/12 (fsr31nativo-1112): MODWVR's native FSR: no transparency mask (the old FSR 3.1's 70-89 % reactive picture), nothing near
      // reactive, no soft foliage (its alpha-reference wobble against FSR's 23 phases), AMD's velocity factor, his sharpness only
      if (g_native) {
        g_transparency = 0.0f;
        g_nearReactive = 0.0f;
        g_handReactive = 0.0f;
        g_extraCas     = 0.0f;
        g_velocity     = 1.0f;
        g_sharpness    = g_nativeSharp;
        g_vrSoftAlpha  = 0.0f;
      }

      if (!g_wayLogged) {
        g_wayLogged = true;
        Logger::info("VR: FSR 3.1 (the MODWVR way): its settings held from the first frame");
      }

      // each eye's first frame: room in the 32-bit address space for its pictures (else FSR 1 for the session, as before)
      if (!g_wayChecked[eye]) {
        g_wayChecked[eye] = true;
        uint32_t freeMb = 0, largestMb = 0;
        addressSpace(freeMb, largestMb);
        Logger::info(str::format("VR: FSR 3.1 (the MODWVR way): eye ", eye, " starts with ", freeMb, " MB of the address space free, the largest block ", largestMb, " MB"));

        if (largestMb < 96)
          return fail(str::format("only ", largestMb, " MB in the largest free block of the 32-bit address space (", freeMb, " MB free): no room for FSR 3.1's pictures"));
      }

      // the 19/11 attempt's first defect: an MSAA-resolved picture (its jitter lost in the resolve)
      if (colorInfo.samples != VK_SAMPLE_COUNT_1_BIT || depthInfo.samples != VK_SAMPLE_COUNT_1_BIT)
        return fail(str::format("the game still draws with MSAA (", int(colorInfo.samples), " samples): the MODWVR way needs it off - restart the game",
          " (its iMultiSample is answered 0 only at its start)"));
    }

    if (!(colorInfo.usage & VK_IMAGE_USAGE_SAMPLED_BIT) || !(depthInfo.usage & VK_IMAGE_USAGE_SAMPLED_BIT)
     || ((colorInfo.samples != VK_SAMPLE_COUNT_1_BIT || depthInfo.samples != VK_SAMPLE_COUNT_1_BIT) && !g_crop)
     || !isDepthFormat(depthInfo.format) || !(eyeInfo.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)
     || depthInfo.extent.width != colorInfo.extent.width || depthInfo.extent.height != colorInfo.extent.height)
      return fail(str::format("the game's images cannot be read (colour usage ", colorInfo.usage, " samples ", int(colorInfo.samples),
        ", depth usage ", depthInfo.usage, " format ", int(depthInfo.format), " ", depthInfo.extent.width, "x", depthInfo.extent.height,
        ", eye usage ", eyeInfo.usage, "); the game must start with d3d9.vrFsr2 on"));

    uint32_t rw = colorInfo.extent.width, rh = colorInfo.extent.height;
    // 07/11 (crash at the first frame; the log: the game drew 3260x2445 (4:3) for a 2672x2876 eye): FSR 2 only enlarges,
    // its output as big as the drawing on each side, then a filtered copy to the eye's size
    uint32_t ew = eyeInfo.extent.width,   eh = eyeInfo.extent.height;
    uint32_t dw = std::max(ew, rw),       dh = std::max(eh, rh);

    // 19/11 (user: the picture trembles; the log: 2570x1927 (4:3) into 2672x2876, enlarged 1.04 across and 1.49 up): FSR 2
    // takes the pixels as square and picks its jitter's phases by the width's ratio only (9 for 1.04, 18 wanted for 1.49):
    // the same enlargement both ways (the 4:3 picture to 3835x2876), then squeezed to the eye as FSR 1's picture is
    if (g_squarePixels) {
      float scale = std::max(float(ew) / float(rw), float(eh) / float(rh));
      dw = std::max(rw, uint32_t(std::ceil(float(rw) * scale)));
      dh = std::max(rh, uint32_t(std::ceil(float(rh) * scale)));
    }

    // 19/11: the eye's own columns of the widened drawing, given to FSR as their own pictures; FSR's output the eye's size
    VrFsr2View cropView = view;
    uint32_t fullW = rw, cropX = 0;
    VkImage gameColor = colorImage, gameDepth = depthImage;
    VkImageLayout gameColorLayout = colorLayout, gameDepthLayout = depthLayout;
    // 05/12 round 3: the actor mask (the external upscaler's way only), this eye's columns of it
    VkImage maskImage = VK_NULL_HANDLE;
    VkImageLayout maskLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    uint32_t maskDraws = 0;

    if (g_crop && (g_hostWay || g_native)) {   // 11/12 (fsr31nativo-1112): the native FSR reads the object motion too
      vrActorMaskSetTargetSize(rw, rh);
      IDirect3DTexture9* maskTex = vrActorMaskTake(maskDraws);
      Com<ID3D9VkInteropTexture> maskInterop;
      VkImageCreateInfo maskInfo = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };

      if (maskTex && SUCCEEDED(maskTex->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&maskInterop)))
       && SUCCEEDED(maskInterop->GetVulkanImageInfo(&maskImage, &maskLayout, &maskInfo)) && maskImage != VK_NULL_HANDLE
       && maskInfo.extent.width == rw && maskInfo.extent.height == rh && maskInfo.samples == VK_SAMPLE_COUNT_1_BIT) {
        uint32_t cwm = g_eyeShape ? rw   // 08/12 (eyeshape0812): the whole mask
          : std::min(uint32_t(std::lround((view.frustum.right - view.frustum.left) / ((view.frustum.top - view.frustum.bottom)
          * float(rw) / float(rh)) * float(rw))), rw);

        if ((e.cropMask.image == VK_NULL_HANDLE || e.cropMask.width != cwm || e.cropMask.height != rh || e.cropMask.format != maskInfo.format)
         && !createImage(e.cropMask, maskInfo.format, cwm, rh, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT))
          maskImage = VK_NULL_HANDLE;
      } else {
        maskImage = VK_NULL_HANDLE;
      }
    }

    if (g_crop) {
      uint32_t cw = rw;

      // 08/12 (eyeshape0812): with the eye's own frustum over the whole target: column 0, all of it, cropView = the eye's view
      if (!g_eyeShape) {
        float aspect = float(rw) / float(rh);
        float wide   = (view.frustum.top - view.frustum.bottom) * aspect;
        float left   = 0.5f * (view.frustum.left + view.frustum.right) - 0.5f * wide;
        cropX = uint32_t(std::max(0L, std::lround((view.frustum.left - left) / wide * float(rw))));
        cw = uint32_t(std::lround((view.frustum.right - view.frustum.left) / wide * float(rw)));
        cw = std::min(cw, rw - cropX);
        // The columns' own tangents (whole pixels of the drawing)
        cropView.frustum.left  = left + wide * float(cropX) / float(rw);
        cropView.frustum.right = left + wide * float(cropX + cw) / float(rw);
      }

      if (e.cropColor.image == VK_NULL_HANDLE || e.cropColor.width != cw || e.cropColor.height != rh || e.cropColor.format != colorInfo.format
       || e.cropDepth.format != depthInfo.format || e.cropSamples != depthInfo.samples) {
        if (!createImage(e.cropColor, colorInfo.format, cw, rh,
              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
         || !createImage(e.cropDepth, depthInfo.format, cw, rh, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
              VK_IMAGE_ASPECT_DEPTH_BIT, depthInfo.samples))
          return fail("the eye's columns could not be made");

        // 19/11: the game's MSAA: its colour resolved (box), its depth kept multisampled for the motion pass (the nearest sample)
        e.cropSamples = depthInfo.samples;

        if (depthInfo.samples != VK_SAMPLE_COUNT_1_BIT || colorInfo.samples != VK_SAMPLE_COUNT_1_BIT)
          Logger::info(str::format("VR: FSR 3.1: the game draws with MSAA (colour ", int(colorInfo.samples), " samples, resolved; depth ",
            int(depthInfo.samples), " samples, its nearest taken): FSR 3.1 gets the resolved picture"));

        if (g_eyeShape)
          Logger::info(str::format("VR: FSR temporal: eye ", eye, " drawn ", rw, "x", rh, " over the eye's whole view (non-square pixels, d3d9.vrModwvrEyeShape), all of it (",
            cw, "x", rh, " from column ", cropX, ") given to FSR, out at the eye's ", ew, "x", eh, " (", float(ew) / float(cw), " x ", float(eh) / float(rh), ")"));
        else
          Logger::info(str::format("VR: FSR temporal: eye ", eye, " drawn ", rw, "x", rh, " with square pixels, its own ", cw, "x", rh,
            " from column ", cropX, " given to FSR, out at the eye's ", ew, "x", eh, " (", float(ew) / float(cw), " x ", float(eh) / float(rh), ")"));
      }

      colorImage  = e.cropColor.image;
      depthImage  = e.cropDepth.image;
      colorLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      depthLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      rw = cw;
      dw = ew;
      dh = eh;
    }

    // 08/12 (fgfsr4-0812): the lenses of this eye's pictures for the frame gen (vrFsr2LensOf): the drawing (widened, unjittered), the
    // output (the eye's own columns, whole pixels of the drawing), the eye's own frustum
    {
      LensNote& n = g_lensNote[eye];
      // (as vrFsr2Widen made it for the drawing: the eye's middle kept, square pixels across the whole target)
      const float wide = (view.frustum.top - view.frustum.bottom) * float(fullW) / float(std::max<uint32_t>(rh, 1));
      const float mid  = 0.5f * (view.frustum.left + view.frustum.right);
      // (08/12 eyeshape0812: not widened - the eye's own frustum over the whole target)
      n.full[0] = g_crop && !g_eyeShape ? mid - 0.5f * wide : view.frustum.left;
      n.full[1] = g_crop && !g_eyeShape ? mid + 0.5f * wide : view.frustum.right;
      n.full[2] = view.frustum.top;
      n.full[3] = view.frustum.bottom;
      n.colour[0] = cropView.frustum.left;
      n.colour[1] = cropView.frustum.right;
      n.colour[2] = cropView.frustum.top;
      n.colour[3] = cropView.frustum.bottom;
      n.eye[0] = view.frustum.left;
      n.eye[1] = view.frustum.right;
      n.eye[2] = view.frustum.top;
      n.eye[3] = view.frustum.bottom;
      n.crop = g_crop;
      n.valid = true;
    }

    // 05/12 stage 1: the host starting = FSR 1 for this eye (nothing recorded yet); the host failed = FSR 1 for the session
    if (g_hostWay) {
      std::string why;

      if (!vrUpscalerHostTemporalReady(device, rw, rh, dw, dh, why)) {
        if (vrUpscalerHostTemporalKind() == 0)
          return fail("the upscaler host is off: " + why);
        return false;
      }

      // 08/12 (hostasync0812, d3d9.vrUpscalerHostAsync): MODWVR's async way - eye 0 checks the frame's slot (his 0x105f77c0); a frame the
      // host cannot draw this way (a colour pass on the eye, an eye of another size or format, a post effect FSR 1's pass would draw INTO the
      // eye) or whose slot is not free in 12 ms is drawn by FSR 1, both eyes (the same-frame way is never mixed in)
      if (vrUpscalerHostAsyncOn()) {
        if (eye == 0) {
          // 08/12 (asyncfix0812, d3d9.vrUpscalerHostAsyncColour): the menu's colour (cool / saturation) is drawn by the fill thread's compose on
          // the host's output (log 0016: ColourCool 5 / ColourSaturation 5 sent EVERY frame to FSR 1 here - 0 posts in the session)
          const bool colourPass = g_cool > 0.0f || g_saturate != 1.0f;
          const bool colourByFill = colourPass && vrUpscalerHostAsyncColourWanted();
          vrUpscalerHostAsyncSetColour(colourByFill, g_cool, g_saturate);
          const char* no = g_extraCas > 0.0f ? "the extra CAS pass on the eye"
            : (colourPass && !colourByFill) ? "the colour pass on the eye (d3d9.vrUpscalerHostAsyncColour False)"
            : (dw != ew || dh != eh) ? "the eye is not the output's size"
            : (eyeInfo.format != VK_FORMAT_B8G8R8A8_UNORM && eyeInfo.format != VK_FORMAT_B8G8R8A8_SRGB) ? "the eye's format"
            : vrFsrPostNeedsEye() ? "a post effect drawn into the eye (rest frame, blink, thermal, a tunnel not left to the panels)" : nullptr;
          vrUpscalerHostAsyncBegin(no == nullptr, no);
        }

        if (!vrUpscalerHostAsyncFrameOn())
          return false;   // FSR 1 draws this eye
      }
    }

    const bool hostAsyncNow = g_hostWay && vrUpscalerHostAsyncFrameOn();   // 08/12 (hostasync0812)

    if (!prepareEye(e, eye, rw, rh, dw, dh, linearOf(eyeInfo.format))
     || !viewOf(e.color, colorImage, colorInfo.format) || !viewOf(e.depth, depthImage, depthInfo.format))
      return g_failed ? false : fail("the views could not be made");

    g_renderWidth  = fullW;
    g_renderHeight = rh;
    g_displayWidth = dw;
    g_cropWidth    = g_crop ? rw : 0;

    // This slot's last use done
    auto cpuStart = std::chrono::steady_clock::now();
    uint32_t slot = e.slot;
    e.slot = (e.slot + 1) % Slots;
    auto waitStart = std::chrono::steady_clock::now();   // 05/12: the game's thread waiting for this slot (the 5 s line)
    vkf.WaitForFences(g_device, 1, &e.fences[slot], VK_TRUE, 2000000000ull);
    vkf.ResetFences(g_device, 1, &e.fences[slot]);
    e.winWaitMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - waitStart).count();

    // 19/11: the GPU time of this slot's last use
    uint32_t query = (eye * Slots + slot) * 2;
    e.lastQuery = g_queries ? int32_t(query + 1) : -1;

    if (g_queries && e.used[slot]) {
      uint64_t stamps[2] = { };

      if (vkf.GetQueryPoolResults(g_device, g_queries, query, 2, sizeof(stamps), stamps, sizeof(uint64_t),
            VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && stamps[1] > stamps[0]) {
        e.gpuMs += double(stamps[1] - stamps[0]) * double(g_tickNs) / 1.0e6;
        e.gpuN++;
        e.winGpuMs += double(stamps[1] - stamps[0]) * double(g_tickNs) / 1.0e6;
        e.winGpuN++;

        if (g_native) {   // 11/12 (fsr31nativo-1112)
          const double ms = double(stamps[1] - stamps[0]) * double(g_tickNs) / 1.0e6;
          g_natGpuSum[eye] += ms;
          g_natGpuMax[eye] = std::max(g_natGpuMax[eye], ms);
          g_natGpuN[eye]++;
        }
      }
    }

    // 19/11: the check this slot made last time
    if (e.checked[slot] && e.sums[slot] && e.sums[slot][8]) {
      for (uint32_t k = 0; k < 8; k++)
        e.errors[k] += double(e.sums[slot][k]) / 10000.0;

      // 19/11 (the wobble): the picture as if drawn without its jitter, and with it the other way
      e.errors[8] += double(e.sums[slot][14]) / 10000.0;
      e.errors[9] += double(e.sums[slot][15]) / 10000.0;

      e.checkPixels += e.sums[slot][8];
      e.winCheckPixels += e.sums[slot][8];

      // 05/12: by motion class
      uint32_t c = std::min(e.checkClass[slot], 3u);

      for (uint32_t k = 0; k < 8; k++)
        e.classErrors[c][k] += double(e.sums[slot][k]) / 10000.0;

      e.classErrors[c][8] += double(e.sums[slot][14]) / 10000.0;
      e.classErrors[c][9] += double(e.sums[slot][15]) / 10000.0;
      e.classPixels[c] += e.sums[slot][8];
      e.classFrames[c]++;
      e.checkMoving += e.sums[slot][9];
      e.skyPixels   += e.sums[slot][16];
    }

    if (e.checked[slot] && e.sums[slot]) {
      e.badDepth  += e.sums[slot][10];
      e.badMotion += e.sums[slot][11];
      e.transPixels += e.sums[slot][12];
      e.transMarked += e.sums[slot][13];
      e.winBadDepth    += e.sums[slot][10];
      e.winBadMotion   += e.sums[slot][11];
      e.winTransPixels += e.sums[slot][12];
      e.winTransMarked += e.sums[slot][13];
      e.winHandPixels  += e.sums[slot][17];   // 05/12: the check grid's pixels inside a hand's capsule
      e.winActorPixels += e.sums[slot][18];   // 05/12 round 3: ... in the actor mask
      e.winOwnPixels   += e.sums[slot][19];   // 05/12 round 3 step 2: ... moved by their own actor
      e.winMaskSeen    += e.sums[slot][20];   // 06/12 round 8: the mask's pixels the motion pass sees, with no other condition
      if (g_native) {   // 11/12 (fsr31igual-1112): the reactive share (his masked draws)
        g_natReactGrid += e.sums[slot][31];
        g_natGrid      += uint64_t(e.lastRw / 8) * uint64_t(e.lastRh / 8);
      }
      // 06/12 round 9: attached / world split of the check
      e.attErr[0] += double(e.sums[slot][21]) / 10000.0; e.attErr[1] += double(e.sums[slot][22]) / 10000.0; e.attPixels += e.sums[slot][23];
      e.worldErr[0] += double(e.sums[slot][24]) / 10000.0; e.worldErr[1] += double(e.sums[slot][25]) / 10000.0; e.worldPixels += e.sums[slot][26];
      // 08/12 (objmv0812): the check on the pixels with an object vector (the 'VR: Stats objmv' line)
      if (vrActorMaskObjectMotion())
        vrObjMotionNoteCheck(eye, e.sums[slot][8], e.sums[slot][27], e.sums[slot][28], e.sums[slot][29], e.sums[slot][30]);
    }

    e.checked[slot] = false;

    // 19/11: the previous colour and the reactive mask, made at the drawing's size
    if (e.previous.image == VK_NULL_HANDLE || e.previous.width != rw || e.previous.height != rh || e.previous.format != colorInfo.format) {
      e.hasPrevious = false;

      if (!createImage(e.previous, colorInfo.format, rw, rh, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)
       || !createImage(e.reactive, VK_FORMAT_R8_UNORM, rw, rh, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))
        return fail("the previous colour or the reactive mask could not be made");
    }

    VkCommandBuffer cmd = e.commands[slot];
    vkf.ResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkf.BeginCommandBuffer(cmd, &begin);

    // 19/11: the eye's columns copied out of the game's pictures, which go straight back to DXVK
    // 19/11: the scene's depth kept after the first-person pass, in place of the one bound now (after the image space)
    if (g_crop && g_keepDepth && e.sceneDepthFrame == g_sceneFrame && e.sceneDepth.image != VK_NULL_HANDLE
     && e.sceneDepth.width == depthInfo.extent.width && e.sceneDepth.height == depthInfo.extent.height
     && e.sceneDepth.format == depthInfo.format && e.sceneDepth.samples == depthInfo.samples) {
      if (!e.loggedKeep) {
        e.loggedKeep = true;
        Logger::info(str::format("VR: FSR 3.1: eye ", eye, " reads the scene's depth kept after the first-person pass (",
          depthInfo.extent.width, "x", depthInfo.extent.height, " format ", int(depthInfo.format), ", ", int(depthInfo.samples),
          " samples); the depth buffer bound at the copy is ", e.keptSurface == static_cast<void*>(depth) ? "the SAME one" : "ANOTHER one"));
      }

      gameDepth = e.sceneDepth.image;
      gameDepthLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    }

    if (g_crop) {
      VkImageAspectFlags gameDepthAspect = VK_IMAGE_ASPECT_DEPTH_BIT | (hasStencil(depthInfo.format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
      bool fresh = !e.cropColor.layout;
      barrier(cmd, gameColor, VK_IMAGE_ASPECT_COLOR_BIT, gameColorLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      barrier(cmd, gameDepth, gameDepthAspect, gameDepthLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      barrier(cmd, e.cropColor.image, VK_IMAGE_ASPECT_COLOR_BIT, fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      barrier(cmd, e.cropDepth.image, VK_IMAGE_ASPECT_DEPTH_BIT | (hasStencil(depthInfo.format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0),
        fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
      VkImageCopy copyColor = { };
      copyColor.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      copyColor.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      copyColor.srcOffset      = { int32_t(cropX), 0, 0 };
      copyColor.extent         = { rw, rh, 1 };
      VkImageCopy copyDepth = copyColor;
      copyDepth.srcSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
      copyDepth.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
      // 19/11: a multisampled colour resolved (the box of its samples) into the eye's columns
      if (colorInfo.samples != VK_SAMPLE_COUNT_1_BIT) {
        VkImageResolve resolve = { };
        resolve.srcSubresource = copyColor.srcSubresource;
        resolve.dstSubresource = copyColor.dstSubresource;
        resolve.srcOffset      = copyColor.srcOffset;
        resolve.extent         = copyColor.extent;
        vkf.CmdResolveImage(cmd, gameColor, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e.cropColor.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &resolve);
      } else {
        vkf.CmdCopyImage(cmd, gameColor, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e.cropColor.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copyColor);
      }
      vkf.CmdCopyImage(cmd, gameDepth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e.cropDepth.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copyDepth);
      barrier(cmd, e.cropColor.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      barrier(cmd, e.cropDepth.image, VK_IMAGE_ASPECT_DEPTH_BIT | (hasStencil(depthInfo.format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0),
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      barrier(cmd, gameColor, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, gameColorLayout);
      barrier(cmd, gameDepth, gameDepthAspect, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, gameDepthLayout);
      e.cropColor.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

      // 05/12 round 3: the actor mask's same columns (the eye's scene's skinned draws, vr_actor_mask.cpp)
      if (maskImage != VK_NULL_HANDLE && e.cropMask.width == rw) {
        barrier(cmd, maskImage, VK_IMAGE_ASPECT_COLOR_BIT, maskLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        barrier(cmd, e.cropMask.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkf.CmdCopyImage(cmd, maskImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e.cropMask.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copyColor);
        barrier(cmd, e.cropMask.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        barrier(cmd, maskImage, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, maskLayout);
        e.winMaskDraws += maskDraws;
        e.winMaskFrames++;

        if (!e.maskInfoLogged) {
          e.maskInfoLogged = true;
          Logger::info(str::format("VR: Actor mask diag: eye ", eye, " takes the mask: Vulkan format ", int(e.cropMask.format), ", the mask ", fullW, "x", rh,
            " layout ", int(maskLayout), "; its columns ", rw, "x", rh, " from ", cropX, " copied into our picture (the scene's colour ",
            int(colorInfo.format), " ", fullW, "x", rh, ", samples ", int(colorInfo.samples), "); ", maskDraws, " mask draws this eye"));
        }
      } else {
        maskImage = VK_NULL_HANDLE;
      }
    }

    if (g_queries) {
      vkf.CmdResetQueryPool(cmd, g_queries, query, 2);
      vkf.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_queries, query);
    }

    VkImageAspectFlags depthAspect = VK_IMAGE_ASPECT_DEPTH_BIT | (hasStencil(depthInfo.format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    barrier(cmd, colorImage, VK_IMAGE_ASPECT_COLOR_BIT, colorLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier(cmd, depthImage, depthAspect, depthLayout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier(cmd, e.motion.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    barrier(cmd, e.output.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    barrier(cmd, e.reactive.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    barrier(cmd, e.cleanDepth.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);

    if (!e.hasPrevious)
      barrier(cmd, e.previous.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    bool check = (g_check || g_cleanDots) && e.hasPrevious && e.sums[slot];
    vkf.CmdFillBuffer(cmd, e.sumBuffers[slot], 0, 128, 0);
    {
      VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
      mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
      vkf.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }

    // 19/11: this frame's jitter as drawn (the projection's), before the motion pass: FSR reads a sample at "centre - jitter"
    float drawnX = 0.0f, drawnY = 0.0f;
    ffxFsr2GetJitterOffset(&drawnX, &drawnY, g_jitterIndex, ffxFsr2GetJitterPhaseCount(int32_t(rw), int32_t(dw)));

    if (g_test == 2 || g_jitterScale == 0.0f)
      drawnX = drawnY = 0.0f;

    drawnX *= g_jitterScale;
    drawnY *= g_jitterScale;

    // 19/11: the pose as the scene was drawn with it this frame (the camera read at the scene pass), not as we meant it
    VrFsr2View drawn = cropView;

    if (e.sceneFrame == g_sceneFrame) {
      const float* r = e.scene.rotation;
      drawn.pose.forward  = { r[0], r[3], r[6] };
      drawn.pose.up       = { r[1], r[4], r[7] };
      drawn.pose.right    = { r[2], r[5], r[8] };
      drawn.pose.position = { e.scene.translation[0], e.scene.translation[1], e.scene.translation[2] };
      drawn.nearPlane     = e.scene.frustum[4];
      drawn.farPlane      = e.scene.frustum[5];
      double apart = vrLength(drawn.pose.position - view.pose.position);
      double turn  = std::acos(std::clamp(double(vrDot(drawn.pose.forward, view.pose.forward)), -1.0, 1.0)) * 57.29578;
      e.posDiffMax   = std::max(e.posDiffMax, apart);
      e.angleDiffMax = std::max(e.angleDiffMax, turn);
      e.sceneUsed++;

      // 19/11 (the wobble): the frustum the scene was drawn with against the one we set (widened and jittered), in the
      // drawing's pixels: its middle moved = a jitter other than the one told; its size off = another field of view
      if (e.hasMeant) {
        const float* f = e.scene.frustum;
        float pxW = (e.meant.right - e.meant.left) / float(fullW);
        float pxH = (e.meant.top - e.meant.bottom) / float(rh);

        if (pxW > 0.0f && pxH > 0.0f) {
          double offX = -(0.5 * (f[0] + f[1]) - 0.5 * (e.meant.left + e.meant.right)) / pxW;
          double offY =  (0.5 * (f[2] + f[3]) - 0.5 * (e.meant.top + e.meant.bottom)) / pxH;
          double size = std::max(std::fabs((f[1] - f[0]) / pxW - double(fullW)), std::fabs((f[2] - f[3]) / pxH - double(rh)));
          double off  = std::sqrt(offX * offX + offY * offY);
          e.jitterOffMax = std::max(e.jitterOffMax, off);
          e.sizeOffMax   = std::max(e.sizeOffMax, size);
          e.jitterMeasured++;

          if (off > 0.02)
            e.jitterOffFrames++;
        }
      }

      // 19/11 (the wobble): the field of view at each step, once per eye: the headset's (OpenVR's raw projection, what
      // the compositor shows the eye with), the scene's, the columns given to FSR, the eye image's
      if (!e.loggedFov) {
        e.loggedFov = true;
        const float* f = e.scene.frustum;
        Logger::info(str::format("VR: FSR 3.1: eye ", eye, " field of view (tangents left/right/top/bottom): the headset's ",
          view.frustum.left, " ", view.frustum.right, " ", view.frustum.top, " ", view.frustum.bottom,
          " (submitted as the whole ", ew, "x", eh, " eye image); set to draw ", e.meant.left, " ", e.meant.right, " ", e.meant.top, " ",
          e.meant.bottom, g_eyeShape ? " (not widened, over the whole " : " (widened to ", fullW, "x", rh, ", jittered); the scene drawn with ", f[0], " ", f[1], " ", f[2], " ", f[3],
          "; FSR's columns ", cropView.frustum.left, " ", cropView.frustum.right, " (", rw, " px from ", cropX, "): off the headset's by ",
          (cropView.frustum.left - view.frustum.left) / ((view.frustum.right - view.frustum.left) / float(ew)), " and ",
          (cropView.frustum.right - view.frustum.right) / ((view.frustum.right - view.frustum.left) / float(ew)), " eye pixels"));
      }
    }

    // The motion of each pixel
    auto now = std::chrono::steady_clock::now();
    float dt = e.frames ? std::chrono::duration<float, std::milli>(now - e.at).count() : 11.0f;
    e.at = now;
    VrVector3 jump = e.hasBefore ? drawn.pose.position - e.before.pose.position : VrVector3 { };
    // 19/11: also a turn of over 45 degrees in one frame (a recentre, a seat); none of it with the menu's "reset on jumps" off
    bool turned = e.hasBefore && vrDot(drawn.pose.forward, e.before.pose.forward) < 0.7071f;
    bool reset = !e.hasBefore || (g_resetOnJump && (dt > 500.0f || vrLength(jump) > 3.0f * 70.0f || turned));

    // 11/12 (fsr31nativo-1112): MODWVR's native FSR resets on a jump over 2 m, a turn over 40 degrees, 2 s without a frame (MODWVR 0x1060a7a0)
    if (g_native && e.hasBefore) {
      turned = vrDot(drawn.pose.forward, e.before.pose.forward) < 0.76604f;
      reset  = dt > 2000.0f || vrLength(jump) > 2.0f * 70.0f || turned;
    }
    // 05/12 (FSR 4 quality round): this frame's motion class for the check: metres and degrees a second, the drawn camera against the last
    uint32_t motionClass = 0;

    if (e.hasBefore && dt > 0.0f) {
      float speed    = float(vrLength(jump)) / 70.0f * 1000.0f / dt;
      float facing   = std::clamp(float(vrDot(drawn.pose.forward, e.before.pose.forward)), -1.0f, 1.0f);
      float turnRate = std::acos(facing) * 57.29578f * 1000.0f / dt;
      motionClass = speed > 8.0f ? 3u : speed > 0.3f ? 2u : turnRate > 10.0f ? 1u : 0u;
    }
    const VrFsr2View& before = reset ? drawn : e.before;
    float push[32];
    motionPush(drawn, (g_test == 1 || g_zeroMotion) ? drawn : before, rw, rh, push);

    // 19/11: what the motion pass makes of the middle pixel at 2 m and 20 m (render pixels), for the log
    for (uint32_t k = 0; k < 2; k++) {
      float dist = (k ? 20.0f : 2.0f) * 70.0f;
      float tx = 0.5f * (push[12] + push[13]), ty = 0.5f * (push[14] + push[15]);
      float v[3] = { dist, dist * tx, dist * ty };
      float q[3];
      for (uint32_t i = 0; i < 3; i++)
        q[i] = push[i * 4] * v[0] + push[i * 4 + 1] * v[1] + push[i * 4 + 2] * v[2] + push[i * 4 + 3];
      if (q[0] > 1.0f) {
        float u = (q[1] / q[0] - push[16]) / (push[17] - push[16]);
        float w = (push[18] - q[2] / q[0]) / (push[18] - push[19]);
        float u0 = (tx - push[12]) / (push[13] - push[12]);
        float w0 = (push[14] - ty) / (push[14] - push[15]);
        e.motionPx[k] += std::sqrt((u - u0) * (u - u0) * float(rw) * float(rw) + (w - w0) * (w - w0) * float(rh) * float(rh));
      }
    }


    push[24] = drawnX;
    push[25] = drawnY;
    push[26] = g_nearReactive;
    push[27] = check ? 1.0f : 0.0f;
    push[28] = e.jitterBefore[0];
    push[29] = e.jitterBefore[1];
    push[30] = g_reactiveValue;
    push[31] = g_cleanDots ? 1.0f : 0.0f;
    e.jitterBefore[0] = drawnX;
    e.jitterBefore[1] = drawnY;

    VkDescriptorImageInfo depthDesc  = { VK_NULL_HANDLE, e.depth.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorImageInfo motionDesc = { VK_NULL_HANDLE, e.motion.view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorImageInfo prevDesc   = { VK_NULL_HANDLE, e.previous.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorImageInfo curDesc    = { VK_NULL_HANDLE, e.color.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorImageInfo reactDesc  = { VK_NULL_HANDLE, e.reactive.view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorBufferInfo sumDesc   = { e.sumBuffers[slot], 0, 128 };
    VkDescriptorImageInfo cleanDesc  = { VK_NULL_HANDLE, e.cleanDepth.view, VK_IMAGE_LAYOUT_GENERAL };
    VkDescriptorBufferInfo handDesc  = { e.handBuffers[slot], 0, HandActorBytes };
    VkDescriptorImageInfo actorDesc  = { VK_NULL_HANDLE, maskImage != VK_NULL_HANDLE ? e.cropMask.view : e.previous.view,
                                         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet writes[9] = { };

    // 19/11 (item B): this frame's hands for this eye
    fillHands(e, slot, drawn, before, reset);

    // 05/12 round 3: the actor mask's pixels reactive (flags.z its value, flags.w 1 = the mask is there this frame)
    if (e.handData[slot]) {
      e.handData[slot][42] = maskImage != VK_NULL_HANDLE ? vrActorMaskReactive() : 0.0f;
      e.handData[slot][43] = maskImage != VK_NULL_HANDLE ? 1.0f : 0.0f;

      // 05/12 round 3 step 2: the actors' own rigid motion (vec4 44: count, on; rows from float 48)
      float* head = e.handData[slot] + 44;
      uint32_t count = 0;
      const VrActorEntry* table = maskImage != VK_NULL_HANDLE && vrActorMaskVectors() ? vrActorMaskTable(count) : nullptr;
      count = table ? std::min(count, MaxActors) : 0u;
      head[0] = float(count);
      // 08/12 (objmv0812): 2 = the mask holds each pixel's own motion (vr_object_motion.cpp); not on a reset (the camera's is zero then)
      head[1] = maskImage != VK_NULL_HANDLE && !reset && vrActorMaskObjectMotion() ? 2.0f : count ? 1.0f : 0.0f;
      // 11/12 (fsr31igual-1112): MODWVR has no 'attached' cabin (his vehicle's own vectors come from its draws): off in his native mode
      const bool attachedNow = g_riding && !(g_native && g_natNoAttached);
      head[2] = attachedNow ? g_attachedUnits : 0.0f;   // 06/12 round 9: what rides with the camera while riding
      // bits: 1 riding (as before), 2 his reactive draws in the mask's alpha, 4 his body motion for big palettes (vr_fsr2_motion.comp)
      head[3] = float((attachedNow ? 1u : 0u) | (g_native && g_natReactive ? 2u : 0u) | (g_native && g_natBody ? 4u : 0u));

      if (g_riding)
        e.ridingFrames++;

      for (uint32_t k = 0; k < count; k++)
        actorRows(drawn, before, table[k], reset || !table[k].hasBefore, e.handData[slot] + 48 + k * 12);

      if (count)
        e.winActorNumbers += count;
    }

    for (uint32_t w = 0; w < 9; w++) {
      writes[w].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[w].dstSet          = e.sets[slot];
      writes[w].dstBinding      = w;
      writes[w].descriptorCount = 1;
    }

    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[2].pImageInfo     = &prevDesc;
    writes[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[3].pImageInfo     = &curDesc;
    writes[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[4].pImageInfo     = &reactDesc;
    writes[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[5].pBufferInfo    = &sumDesc;
    writes[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[6].pImageInfo     = &cleanDesc;
    writes[7].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[7].pBufferInfo    = &handDesc;
    writes[8].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[8].pImageInfo     = &actorDesc;
    writes[0].dstSet          = e.sets[slot];
    writes[0].dstBinding      = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType  = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    writes[0].pImageInfo      = &depthDesc;
    writes[1].dstSet          = e.sets[slot];
    writes[1].dstBinding      = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[1].pImageInfo      = &motionDesc;
    // 08/12 (objmv0812): all 9 (binding 8, the actor mask, was never written: the motion pass read no mask - 'ACTORS (mask) 0 %' of 06/12)
    vkf.UpdateDescriptorSets(g_device, 9, writes, 0, nullptr);
    vkf.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, e.cropSamples != VK_SAMPLE_COUNT_1_BIT ? g_motionPipelineMs : g_motionPipeline);
    vkf.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_motionLayout, 0, 1, &e.sets[slot], 0, nullptr);
    vkf.CmdPushConstants(cmd, g_motionLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), push);
    vkf.CmdDispatch(cmd, (rw + 7) / 8, (rh + 7) / 8, 1);
    barrier(cmd, e.motion.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    // 19/11 (item C): what the transparent draws changed, into the reactive mask (both copies of this frame, this eye)
    if (g_transparency > 0.0f && g_version == 3 && g_sceneCopyFrame[eye][0] == g_sceneFrame && g_sceneCopyFrame[eye][1] == g_sceneFrame
     && g_sceneCopy[eye][0] != nullptr && g_sceneCopy[eye][1] != nullptr) {
      VkImage scene[2] = { VK_NULL_HANDLE, VK_NULL_HANDLE };
      VkImageLayout sceneLayout[2] = { };
      VkImageCreateInfo sceneInfo[2] = { { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO }, { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO } };
      bool ok = true;

      for (uint32_t k = 0; k < 2 && ok; k++) {
        Com<IDirect3DSurface9> level;
        Com<ID3D9VkInteropTexture> interopTex;
        ok = SUCCEEDED(g_sceneCopy[eye][k]->GetSurfaceLevel(0, &level))
          && SUCCEEDED(level->QueryInterface(__uuidof(ID3D9VkInteropTexture), reinterpret_cast<void**>(&interopTex)))
          && SUCCEEDED(interopTex->GetVulkanImageInfo(&scene[k], &sceneLayout[k], &sceneInfo[k]))
          && sceneInfo[k].extent.width >= cropX + rw && sceneInfo[k].extent.height >= rh;
      }

      if (ok && viewOf(e.opaqueView, scene[0], sceneInfo[0].format) && viewOf(e.fullView, scene[1], sceneInfo[1].format)) {
        for (uint32_t k = 0; k < 2; k++)
          barrier(cmd, scene[k], VK_IMAGE_ASPECT_COLOR_BIT, sceneLayout[k], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

        VkDescriptorImageInfo oDesc = { VK_NULL_HANDLE, e.opaqueView.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorImageInfo fDesc = { VK_NULL_HANDLE, e.fullView.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorImageInfo rDesc = { VK_NULL_HANDLE, e.reactive.view, VK_IMAGE_LAYOUT_GENERAL };
        VkDescriptorBufferInfo bDesc = { e.sumBuffers[slot], 0, 64 };
        VkWriteDescriptorSet tw[4] = { };

        for (uint32_t w = 0; w < 4; w++) {
          tw[w].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          tw[w].dstSet = e.transSets[slot];
          tw[w].dstBinding = w;
          tw[w].descriptorCount = 1;
        }

        tw[0].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;  tw[0].pImageInfo = &oDesc;
        tw[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;  tw[1].pImageInfo = &fDesc;
        tw[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;  tw[2].pImageInfo = &rDesc;
        tw[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; tw[3].pBufferInfo = &bDesc;
        vkf.UpdateDescriptorSets(g_device, 4, tw, 0, nullptr);
        VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkf.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        const float tpush[8] = { float(cropX), g_transparency, g_reactiveValue > 0.0f ? g_reactiveValue : 0.9f, 0.04f,
                                 float(rw), float(rh), 0.0f, 0.0f };
        vkf.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_transPipeline);
        vkf.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_transLayout, 0, 1, &e.transSets[slot], 0, nullptr);
        vkf.CmdPushConstants(cmd, g_transLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(tpush), tpush);
        vkf.CmdDispatch(cmd, (rw + 7) / 8, (rh + 7) / 8, 1);

        for (uint32_t k = 0; k < 2; k++)
          barrier(cmd, scene[k], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, sceneLayout[k]);

        e.transFrames++;
        e.checked[slot] = true;
      }
    }

    barrier(cmd, e.reactive.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier(cmd, e.cleanDepth.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    e.checked[slot] = check || e.checked[slot];

    if (check)
      e.checkClass[slot] = motionClass;

    // FSR 2
    float jx = 0.0f, jy = 0.0f;
    ffxFsr2GetJitterOffset(&jx, &jy, g_jitterIndex, ffxFsr2GetJitterPhaseCount(int32_t(rw), int32_t(dw)));
    float fovY = 2.0f * std::atan(0.5f * (view.frustum.top - view.frustum.bottom));
    // 11/12 (fsr31igual-1112): his cameraFovAngleVertical = atan(t) - atan(b) of the frustum without the jitter (MODWVR E+0x234)
    if (g_native && g_natHisFov)
      fovY = std::atan(cropView.frustum.top) - std::atan(cropView.frustum.bottom);
    FfxFsr2DispatchDescription d = { };
    d.commandList             = ffxGetCommandListVK(cmd);
    d.color                   = ffxGetTextureResourceVK(e.context, colorImage, e.color.view, rw, rh, colorInfo.format, L"FSR2_Color");
    d.depth                   = ffxGetTextureResourceVK(e.context, depthImage, e.depth.view, rw, rh, depthInfo.format, L"FSR2_Depth");
    d.motionVectors           = ffxGetTextureResourceVK(e.context, e.motion.image, e.motion.view, rw, rh, e.motion.format, L"FSR2_Motion");
    // 19/11 (MODWVR gives FSR its mask too): the near things (hands, gun, own body) lean on this frame
    d.reactive                = ffxGetTextureResourceVK(e.context, e.reactive.image, e.reactive.view, rw, rh, VK_FORMAT_R8_UNORM, L"FSR2_Reactive");
    d.output                  = ffxGetTextureResourceVK(e.context, e.output.image, e.output.view, dw, dh, e.output.format, L"FSR2_Output",
      FFX_RESOURCE_STATE_UNORDERED_ACCESS);
    if (g_test == 2 || g_jitterScale == 0.0f) {
      jx = 0.0f;
      jy = 0.0f;
    }

    jx *= g_jitterScale;
    jy *= g_jitterScale;
    e.jitterPx += std::sqrt(jx * jx + jy * jy);

    d.jitterOffset            = { (g_test == 3 || g_test == 5 || g_tellFlipX) ? -jx : jx, (g_test == 3 || g_test == 4 || g_tellFlipY) ? -jy : jy };
    d.motionVectorScale       = { float(rw), float(rh) };
    d.renderSize              = { rw, rh };
    d.enableSharpening        = g_sharpness > 0.0f;
    d.sharpness               = g_sharpness;
    d.frameTimeDelta          = std::clamp(dt, 1.0f, 100.0f);
    d.preExposure             = 1.0f;
    d.reset                   = reset;
    d.cameraNear              = view.nearPlane;
    d.cameraFar               = view.farPlane;
    d.cameraFovAngleVertical  = fovY;
    d.viewSpaceToMetersFactor = 1.0f / 70.0f;
    FfxErrorCode code = FFX_OK;

    // 19/11: FSR 3.1 with the same inputs
    if (g_version == 3) {
      VrFsr3Frame f;
      f.color    = { colorImage, colorInfo.format, rw, rh };
      // 19/11: the depth cleaned by the motion pass (no NaN / infinite), as MODWVR gives FSR a depth of its own
      f.depth    = (g_cleanDots || e.cropSamples != VK_SAMPLE_COUNT_1_BIT) ? VrFsr3Image { e.cleanDepth.image, VK_FORMAT_R32_SFLOAT, rw, rh }
                 : VrFsr3Image { depthImage, depthInfo.format, rw, rh };
      f.motion   = { e.motion.image, e.motion.format, rw, rh };
      f.reactive = { e.reactive.image, e.reactive.format, rw, rh };
      f.output   = { e.output.image, e.output.format, dw, dh };
      f.jitterX  = d.jitterOffset.x;
      f.jitterY  = d.jitterOffset.y;
      f.motionScaleX = d.motionVectorScale.x;
      f.motionScaleY = d.motionVectorScale.y;
      f.sharpness = g_sharpness;
      f.frameMs   = d.frameTimeDelta;
      f.reset     = d.reset;
      f.nearPlane = d.cameraNear;
      f.farPlane  = d.cameraFar;
      f.fovY      = d.cameraFovAngleVertical;
      f.metresPerUnit = d.viewSpaceToMetersFactor;
      f.velocityFactor = g_velocity;
      f.debugView = natBurstIndex(eye, e.frames) == int32_t(NatBurst - 1);   // 11/12 (fsr31onda-1112): the burst's 9th frame only
      std::string error;

      bool firstOfEye = e.frames == 0;

      if (g_hostWay) {
        VrHostEyeInputs hi;
        hi.colour = colorImage;          hi.colourLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        hi.depth = e.cleanDepth.image;   hi.depthLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        hi.motion = e.motion.image;      hi.motionLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        hi.reactive = e.reactive.image;  hi.reactiveLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        hi.output = e.output.image;      hi.outputLayout = VK_IMAGE_LAYOUT_GENERAL;
        hi.rw = rw; hi.rh = rh; hi.ow = dw; hi.oh = dh;
        hi.jitterX = f.jitterX; hi.jitterY = f.jitterY; hi.mvScaleX = f.motionScaleX; hi.mvScaleY = f.motionScaleY;
        hi.nearZ = f.nearPlane; hi.farZ = f.farPlane; hi.fovY = f.fovY; hi.frameMs = f.frameMs; hi.sharpness = f.sharpness;
        hi.reset = f.reset;
        // 08/12 (edges0812): the camera as this scene was drawn (the motion pass's 'drawn': its axes, place, the columns' lens, the planes) -
        // the host steadies the edges by depth + camera from it (MODWVR's psPeriA), keeping the camera of its own history itself
        hi.camOn = true;
        hi.camForward[0] = drawn.pose.forward.x; hi.camForward[1] = drawn.pose.forward.y; hi.camForward[2] = drawn.pose.forward.z;
        hi.camRight[0] = drawn.pose.right.x;     hi.camRight[1] = drawn.pose.right.y;     hi.camRight[2] = drawn.pose.right.z;
        hi.camUp[0] = drawn.pose.up.x;           hi.camUp[1] = drawn.pose.up.y;           hi.camUp[2] = drawn.pose.up.z;
        hi.camPos[0] = drawn.pose.position.x;    hi.camPos[1] = drawn.pose.position.y;    hi.camPos[2] = drawn.pose.position.z;
        hi.camLens[0] = drawn.frustum.left; hi.camLens[1] = drawn.frustum.right; hi.camLens[2] = drawn.frustum.top; hi.camLens[3] = drawn.frustum.bottom;
        hi.camNear = drawn.nearPlane; hi.camFar = drawn.farPlane;

        if (g_mwImage && eye < 2) {
          // 08/12 (fsr4-0812): MODWVR's Fov Render through the external upscaler: only this window of the eye's columns is upscaled
          float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
          uint32_t win[4] = { 0, 0, 0, 0 };

          if (vrFsrFovWindowUv(eye, cropView.frustum.left, cropView.frustum.right, cropView.frustum.top, cropView.frustum.bottom, u0, v0, u1, v1)) {
            // his 16 output px of margin (8 render px at Performance), at least 32 render px; even corners and sizes
            float marginX = 16.0f * float(rw) / float(std::max(dw, 1u)), marginY = 16.0f * float(rh) / float(std::max(dh, 1u));
            int32_t x0 = int32_t(std::floor(u0 * float(rw) - marginX)) & ~1, y0 = int32_t(std::floor(v0 * float(rh) - marginY)) & ~1;
            int32_t x1 = int32_t(std::ceil(u1 * float(rw) + marginX)), y1 = int32_t(std::ceil(v1 * float(rh) + marginY));
            x0 = std::max(x0, 0); y0 = std::max(y0, 0);
            x1 = std::min(x1, int32_t(rw)); y1 = std::min(y1, int32_t(rh));
            int32_t ww = std::max(x1 - x0, 32) & ~1, wh = std::max(y1 - y0, 32) & ~1;
            x0 = std::min(x0, int32_t(rw) - ww); y0 = std::min(y0, int32_t(rh) - wh);

            if (x0 >= 0 && y0 >= 0 && ww > 0 && wh > 0 && (uint32_t(ww) < rw || uint32_t(wh) < rh)) {
              win[0] = uint32_t(x0); win[1] = uint32_t(y0); win[2] = uint32_t(ww); win[3] = uint32_t(wh);
            }
          }

          bool changed = std::memcmp(win, g_mwWin[eye], sizeof(win)) != 0;
          std::memcpy(g_mwWin[eye], win, sizeof(win));
          hi.winX = win[0]; hi.winY = win[1]; hi.winW = win[2]; hi.winH = win[3];

          if (changed && g_mwFrames[eye] > 0)
            hi.reset = true;   // a new window = a new history

          g_mwFrames[eye]++;

          if (hi.reset) {
            g_mwResets[eye]++;
            if (g_mwResets[eye] <= 20 || g_mwResets[eye] % 100 == 0)
              Logger::info(str::format("VR: Image (MODWVR FSR 4): eye ", eye, " history reset #", g_mwResets[eye], " at its frame ", g_mwFrames[eye], ": ",
                changed && g_mwFrames[eye] > 1 ? "the window changed" : !e.hasBefore || g_mwFrames[eye] == 1 ? "first frame" :
                dt > 500.0f ? str::format("a ", dt, " ms gap") : turned ? std::string("a turn over 45 degrees in one frame") : std::string("a jump over 3 m"),
                " | window ", win[2], "x", win[3], " at ", win[0], ",", win[1], " of ", rw, "x", rh, " render px -> output ", dw, "x", dh));
          }

          if (changed)
            Logger::info(str::format("VR: Image (MODWVR FSR 4): eye ", eye, " window ", win[2] ? str::format(win[2], "x", win[3], " at ", win[0], ",", win[1]) : std::string("OFF (the whole eye)"),
              " of ", rw, "x", rh, " render px (", 100.0 * double(win[2] ? win[2] * win[3] : rw * rh) / double(rw * rh), " % of the pixels) -> output ", dw, "x", dh,
              " (Fov Render ", vrFsrFovRender(), ", UV ", u0, " ", v0, " ", u1, " ", v1, ")"));
        }

        if (vrEyeFaultOn()) {
          // 08/12 (eyefault0812): the eye as drawn, before the host (read only: blits into the recorder's own images)
          VrEfGameEye ef;
          ef.lens[0] = cropView.frustum.left; ef.lens[1] = cropView.frustum.right; ef.lens[2] = cropView.frustum.top; ef.lens[3] = cropView.frustum.bottom;
          ef.jitter[0] = hi.jitterX; ef.jitter[1] = hi.jitterY;
          ef.window[0] = hi.winX; ef.window[1] = hi.winY; ef.window[2] = hi.winW; ef.window[3] = hi.winH;
          ef.renderW = rw; ef.renderH = rh; ef.outW = dw; ef.outH = dh;
          ef.reset = hi.reset; ef.async = hostAsyncNow;
          ef.samples = colorImage == e.cropColor.image ? 1u : uint32_t(colorInfo.samples);
          const bool readable = colorImage == e.cropColor.image || (colorInfo.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
          vrEyeFaultGame(eye, cmd, readable ? colorImage : VK_NULL_HANDLE, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, colorInfo.format, rw, rh, ef);
        }

        if (hostAsyncNow) {
          // 08/12 (hostasync0812): the inputs only; the host's result never comes back into this eye (the OpenXR fill thread shows it)
          if (!vrUpscalerHostAsyncEye(eye, cmd, hi)) {
            vkf.EndCommandBuffer(cmd);
            return fail("the upscaler host's async eye could not be recorded");
          }
        } else {
          VkCommandBuffer next = vrUpscalerHostTemporalEye(device, eye, slot, cmd, hi);

          if (next == VK_NULL_HANDLE)
            return fail("the upscaler host failed this eye (see the 'Upscaler host' lines)");

          cmd = next;   // (the eye's colour pass, its copy into the eye and the timestamps go on after the host's result)
          if (vrEyeFaultOn())
            vrEyeFaultHost(eye, cmd, e.output.image, VK_IMAGE_LAYOUT_GENERAL, e.output.format, dw, dh);   // 08/12 (eyefault0812): the host's output
        }
      } else if (!vrFsr3Dispatch(eye, cmd, f, error)) {
        vkf.EndCommandBuffer(cmd);
        if (g_native) {
          g_natFails++;
          g_natLastFail = error;
        }
        return fail(error);
      }

      if (g_native && f.reset)
        g_natResets[eye]++;

      if (firstOfEye && !g_hostWay)
        Logger::info(str::format("VR: FSR 3.1: eye ", eye, " ", vrFsr3LastMessage()));
    } else {
      code = ffxFsr2ContextDispatch(e.context, &d);
    }

    if (code != FFX_OK) {
      vkf.EndCommandBuffer(cmd);
      return fail(str::format("the dispatch failed (", int(code), ")"));
    }

    // 19/11 (the wobble, d3d9.vrFsr3Dump): this frame's output, input colour, vectors and depth kept for the files
    uint32_t dumpAt = e.frames;
    bool dumping = !hostAsyncNow && dumpFrame(eye, dumpAt) && dumpBuffer(VkDeviceSize(dw) * dh * 4 + VkDeviceSize(rw) * rh * 12);
    std::string dumpMeta;
    // 11/12 (fsr31onda-1112): the native way's burst (its own buffer, one slot a frame, no wait here)
    const int32_t natK = (!hostAsyncNow && !g_hostWay) ? natBurstIndex(eye, dumpAt) : -1;
    const bool natDumping = natK >= 0 && natDumpPrepare(rw, rh, dw, dh);

    if (natDumping) {
      const uint32_t* R = g_natDumpRect;
      const VkDeviceSize base = g_natDumpSlot * VkDeviceSize(natK), offIn = base + VkDeviceSize(R[2]) * R[3] * 4, plane = VkDeviceSize(R[6]) * R[7] * 4;
      natDumpCopy(cmd, e.output.image, VK_IMAGE_LAYOUT_GENERAL, R[0], R[1], R[2], R[3], base);
      natDumpCopy(cmd, colorImage, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, R[4], R[5], R[6], R[7], offIn);
      natDumpCopy(cmd, e.motion.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, R[4], R[5], R[6], R[7], offIn + plane);
      natDumpCopy(cmd, e.cleanDepth.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, R[4], R[5], R[6], R[7], offIn + plane * 2);
      g_natDumpMeta[natK] = str::format("eye ", eye, " frame ", dumpAt, " burst_index ", natK, " debug_view ", natK == int32_t(NatBurst - 1) ? 1 : 0,
        "\nrender ", rw, " ", rh, "\noutput ", dw, " ", dh, "\nfull ", fullW, " crop_x ", cropX,
        "\nout_rect ", R[0], " ", R[1], " ", R[2], " ", R[3], "\nin_rect ", R[4], " ", R[5], " ", R[6], " ", R[7],
        "\njitter_told ", d.jitterOffset.x, " ", d.jitterOffset.y, "\njitter_drawn ", drawnX, " ", drawnY, "\nmotion_scale ", d.motionVectorScale.x, " ", d.motionVectorScale.y,
        "\nreset ", reset ? 1 : 0, "\ndt_ms ", dt, "\nsharpness ", g_sharpness, " velocity ", g_velocity, " reactive_near ", g_nearReactive, " transparency ", g_transparency,
        "\nwall_ms ", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(), "\n")
        + poseText("now", drawn) + poseText("before", before) + poseText("crop", cropView)
        + "files: output.bmp (out_rect of the output), input.bmp (in_rect of the render), motion.bin (RG16F, uv of the whole render: previous - now), depth.bin (R32F, 0 near 1 far)\n";
    }

    if (dumping) {
      VkDeviceSize offColour = VkDeviceSize(dw) * dh * 4, offMotion = offColour + VkDeviceSize(rw) * rh * 4;
      dumpCopy(cmd, e.output.image, VK_IMAGE_LAYOUT_GENERAL, dw, dh, 0);
      dumpCopy(cmd, colorImage, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, rw, rh, offColour);
      dumpCopy(cmd, e.motion.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, rw, rh, offMotion);
      dumpCopy(cmd, e.cleanDepth.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, rw, rh, offMotion + VkDeviceSize(rw) * rh * 4);
      dumpMeta = str::format("eye ", eye, " frame ", dumpAt, "\nrender ", rw, " ", rh, "\noutput ", dw, " ", dh, "\nfull ", fullW,
        " crop_x ", cropX, "\njitter_told ", jx, " ", jy, "\njitter_drawn ", drawnX, " ", drawnY, "\nreset ", reset ? 1 : 0, "\ndt_ms ", dt,
        "\nversion ", g_version, " sharpness ", g_sharpness, " jitter_scale ", g_jitterScale, " velocity ", g_velocity, "\n")
        + poseText("now", drawn) + poseText("before", before) + poseText("crop", cropView)
        + "files: output.bmp (BGRA " + std::to_string(dw) + "x" + std::to_string(dh) + "), input.bmp, motion.bin (RG16F, uv: previous - now), depth.bin (R32F, 0 near 1 far)\n";
    }

    // The menu's colour (19/11: and the extra CAS) from the output into the pass's own picture, which then goes to the eye
    VkImage finalImage = e.output.image;

    if (hostAsyncNow) {
      // 08/12 (hostasync0812): nothing into the eye (no colour pass: such frames are not async)
    } else if (g_cool > 0.0f || g_saturate != 1.0f || g_extraCas > 0.0f || (g_native && g_natOwnSharpen && g_nativeSharp > 0.0f)) {
      barrier(cmd, e.output.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      barrier(cmd, e.post.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
      VkDescriptorImageInfo postDesc = { VK_NULL_HANDLE, e.post.view, VK_IMAGE_LAYOUT_GENERAL };
      VkDescriptorImageInfo srcDesc  = { VK_NULL_HANDLE, e.output.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
      VkWriteDescriptorSet cw[2] = { { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET }, { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET } };
      cw[0].dstSet = e.colourSets[slot]; cw[0].dstBinding = 0; cw[0].descriptorCount = 1;
      cw[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; cw[0].pImageInfo = &postDesc;
      cw[1].dstSet = e.colourSets[slot]; cw[1].dstBinding = 1; cw[1].descriptorCount = 1;
      cw[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; cw[1].pImageInfo = &srcDesc;
      vkf.UpdateDescriptorSets(g_device, 2, cw, 0, nullptr);
      // 11/12 (fsr31igual-1112): cas.y = MODWVR's own output lobe (his Sharpness; FFX's RCAS off)
      const float colour[8] = { g_cool, g_saturate, float(dw), float(dh), g_extraCas, (g_native && g_natOwnSharpen) ? g_nativeSharp : 0.0f, 0.0f, 0.0f };
      vkf.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_colourPipeline);
      vkf.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g_colourLayout, 0, 1, &e.colourSets[slot], 0, nullptr);
      vkf.CmdPushConstants(cmd, g_colourLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(colour), colour);
      vkf.CmdDispatch(cmd, (dw + 7) / 8, (dh + 7) / 8, 1);
      barrier(cmd, e.output.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL);
      barrier(cmd, e.post.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      finalImage = e.post.image;
    } else {
      barrier(cmd, e.output.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    }

    // Into the eye's image, every image back where DXVK has it (08/12 hostasync0812: not with the async way - the eye keeps what it had)
    if (hostAsyncNow) {
    } else {
    barrier(cmd, eyeImage, VK_IMAGE_ASPECT_COLOR_BIT, eyeLayout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (dw == ew && dh == eh) {
      VkImageCopy copy = { };
      copy.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      copy.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      copy.extent         = { dw, dh, 1 };
      vkf.CmdCopyImage(cmd, finalImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, eyeImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    } else {
      VkImageBlit blit = { };
      blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      blit.srcOffsets[1]  = { int32_t(dw), int32_t(dh), 1 };
      blit.dstOffsets[1]  = { int32_t(ew), int32_t(eh), 1 };
      vkf.CmdBlitImage(cmd, finalImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, eyeImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }
    barrier(cmd, eyeImage, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, eyeLayout);
    }
    // 19/11: this frame's colour kept for the next frame's check
    barrier(cmd, colorImage, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    barrier(cmd, e.previous.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    {
      VkImageCopy keep = { };
      keep.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      keep.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
      keep.extent         = { rw, rh, 1 };
      vkf.CmdCopyImage(cmd, colorImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, e.previous.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &keep);
    }
    barrier(cmd, e.previous.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier(cmd, colorImage, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, colorLayout);
    e.hasPrevious = true;
    barrier(cmd, depthImage, depthAspect, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, depthLayout);

    if (g_queries)
      vkf.CmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_queries, query + 1);

    if (vkf.EndCommandBuffer(cmd) != VK_SUCCESS)
      return fail("the command buffer could not be ended");

    // After all the game has drawn so far
    interop->FlushRenderingCommands();
    interop->LockSubmissionQueue();
    VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    submit.commandBufferCount = 1;
    submit.pCommandBuffers    = &cmd;
    if (hostAsyncNow)
      vrUpscalerHostAsyncSubmit(eye, submit);      // 08/12 (hostasync0812): eye 1 signals IN = the frame; NO wait for the host
    else if (g_hostWay)
      vrUpscalerHostTemporalSubmit(eye, submit);   // 05/12 stage 1: waits for the host's OUT, signals CONSUMED
    VkResult result = vkf.QueueSubmit(g_queue, 1, &submit, e.fences[slot]);
    if (hostAsyncNow && eye == 1 && result == VK_SUCCESS)
      vrUpscalerHostAsyncGpuWait(g_queue);   // 09/12 (hostgpuwait0912): the game's queue waits on the GPU for the host's OUT of F - depth
    interop->ReleaseSubmissionQueue();

    if (hostAsyncNow)
      vrUpscalerHostAsyncPosted(eye, result == VK_SUCCESS);   // 08/12 (hostasync0812): eye 1 posts the frame (both eyes, one record)

    if (result != VK_SUCCESS)
      return fail(str::format("the submission failed (", int(result), ")"));

    // 11/12 (fsr31onda-1112): the burst written after its last frame (all of this eye's slots done)
    if (natDumping && natK == int32_t(NatBurst - 1)) {
      auto t0 = std::chrono::steady_clock::now();
      waitEye(e);
      std::error_code ec;
      std::filesystem::create_directories("fnvvr\\fsr3-debug", ec);
      const uint32_t* R = g_natDumpRect;
      const uint32_t start = dumpAt - (NatBurst - 1);
      const size_t plane = size_t(R[6]) * R[7] * 4;

      for (uint32_t k = 0; k < NatBurst; k++) {
        const uint8_t* at = g_natDumpMapped + size_t(g_natDumpSlot) * k;
        const uint8_t* in = at + size_t(R[2]) * R[3] * 4;
        std::string base = str::format("fnvvr\\fsr3-debug\\nat", start, "-", k, "-");
        writeBmp(base + "output.bmp", at, R[2], R[3]);
        writeBmp(base + "input.bmp", in, R[6], R[7]);
        std::ofstream(base + "motion.bin", std::ios::binary).write(reinterpret_cast<const char*>(in + plane), std::streamsize(plane));
        std::ofstream(base + "depth.bin", std::ios::binary).write(reinterpret_cast<const char*>(in + plane * 2), std::streamsize(plane));
        std::ofstream(base + "meta.txt", std::ios::binary) << g_natDumpMeta[k];
      }

      Logger::info(str::format("VR: FSR 3.1 native dump: burst of eye 0's frames ", start, "..", dumpAt, " written to fnvvr\\fsr3-debug\\nat", start, "-* (",
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), " ms; the 9th frame is FFX's debug view)"));
    }

    // 19/11 (the wobble): the dump written once its frame is done (a hitch of this frame only)
    if (dumping) {
      auto t0 = std::chrono::steady_clock::now();

      if (vkf.WaitForFences(g_device, 1, &e.fences[slot], VK_TRUE, 2000000000ull) == VK_SUCCESS) {
        std::error_code ec;
        std::filesystem::create_directories("fnvvr\\fsr3-debug", ec);
        std::string base = str::format("fnvvr\\fsr3-debug\\f", dumpAt, "-");
        size_t offColour = size_t(dw) * dh * 4, offMotion = offColour + size_t(rw) * rh * 4;
        writeBmp(base + "output.bmp", g_dumpMapped, dw, dh);
        writeBmp(base + "input.bmp", g_dumpMapped + offColour, rw, rh);
        std::ofstream(base + "motion.bin", std::ios::binary).write(reinterpret_cast<const char*>(g_dumpMapped + offMotion), std::streamsize(rw) * rh * 4);
        std::ofstream(base + "depth.bin", std::ios::binary).write(reinterpret_cast<const char*>(g_dumpMapped + offMotion + size_t(rw) * rh * 4), std::streamsize(rw) * rh * 4);
        std::ofstream(base + "meta.txt", std::ios::binary) << dumpMeta;
        Logger::info(str::format("VR: FSR 3.1: dump of eye 0's frame ", dumpAt, " written to ", base, "* (",
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), " ms)"));
      } else {
        Logger::warn(str::format("VR: FSR 3.1: dump of frame ", dumpAt, ": its work did not finish"));
      }
    }

    e.before    = drawn;
    e.hasBefore = true;
    e.used[slot] = true;
    e.cpuMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cpuStart).count();
    e.cpuN++;

    // 05/12 (d3d9.vrImageMode 1): a line every 5 s, both eyes
    e.winCpuMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cpuStart).count();
    e.winN++;
    e.lastRw = rw;
    e.lastRh = rh;
    e.lastDw = dw;
    e.lastDh = dh;

    // 11/12 (fsr31nativo-1112): 'VR: Stats fsr31native' every 5 s - the GPU of both eyes' FSR work per frame (timestamps at the top and the
    // bottom of each eye's command buffer: the copies of the eye's columns, the motion pass, FSR 3.1's dispatch, the copy into the eye)
    if (g_native && eye == 1) {
      g_natFrames++;

      if (std::chrono::duration<float>(std::chrono::steady_clock::now() - g_natAt).count() >= 5.0f) {
        g_natAt = std::chrono::steady_clock::now();
        uint32_t freeMb = 0, largestMb = 0;
        addressSpace(freeMb, largestMb);
        const double a0 = g_natGpuN[0] ? g_natGpuSum[0] / g_natGpuN[0] : 0.0, a1 = g_natGpuN[1] ? g_natGpuSum[1] / g_natGpuN[1] : 0.0;
        Logger::info(str::format("VR: Stats fsr31native frames=", g_natFrames, " gpu_frame_ms=", a0 + a1, " gpu_eye0_ms=", a0, " gpu_eye1_ms=", a1,
          " gpu_max_eye0_ms=", g_natGpuMax[0], " gpu_max_eye1_ms=", g_natGpuMax[1], " timed=", g_natGpuN[0], "/", g_natGpuN[1],
          " render=", g_eyes[0].lastRw, "x", g_eyes[0].lastRh, " output=", g_eyes[0].lastDw, "x", g_eyes[0].lastDh,
          " resets=", g_natResets[0], "/", g_natResets[1], " fails=", g_natFails, g_natFails ? str::format(" last_fail='", g_natLastFail, "'") : std::string(),
          " rcas=", (g_native && g_natOwnSharpen) ? 0.0f : g_sharpness, " his_lobe=", (g_native && g_natOwnSharpen) ? g_nativeSharp : 0.0f,
          " reactive_pct=", g_natGrid ? 100.0 * double(g_natReactGrid) / double(g_natGrid) : 0.0, vrActorMaskNativeStatsText(),
          " reactive_near=", g_nearReactive, " transparency=", g_transparency, " obj_motion=", vrActorMaskObjectMotion() ? 1 : 0,
          " ffx_mb=", uint32_t(vrFsr3MemoryBytes() >> 20), " va_free_mb=", freeMb, " va_largest_mb=", largestMb, g_queries ? "" : " gpu_not_timed=1"));
        g_natFrames = g_natFails = 0;
        g_natReactGrid = g_natGrid = 0;
        for (uint32_t k = 0; k < 2; k++) {
          g_natGpuSum[k] = g_natGpuMax[k] = 0.0;
          g_natGpuN[k] = g_natResets[k] = 0;
        }
      }
    }

    if (g_modwvrWay && eye == 1 && std::chrono::duration<float>(std::chrono::steady_clock::now() - g_wayAt).count() >= 5.0f) {
      g_wayAt = std::chrono::steady_clock::now();
      uint32_t freeMb = 0, largestMb = 0;
      addressSpace(freeMb, largestMb);
      std::string eyes;

      for (uint32_t k = 0; k < 2; k++) {
        Eye& w = g_eyes[k];
        eyes += str::format(k ? "; " : "", "eye ", k, " ", w.lastRw, "x", w.lastRh, " -> ", w.lastDw, "x", w.lastDh, ", ", w.winN, " frames, GPU ",
          w.winGpuN ? w.winGpuMs / w.winGpuN : 0.0, " ms, CPU ", w.winN ? w.winCpuMs / w.winN : 0.0, " ms (of it waiting for its slot ",
          w.winN ? w.winWaitMs / w.winN : 0.0, " ms); bad inputs cleaned on the checked frames: depth ", w.winBadDepth, ", vectors ", w.winBadMotion,
          "; hands ", w.winCheckPixels ? 100.0 * double(w.winHandPixels) / double(w.winCheckPixels) : 0.0, " % of the picture",
          w.winMaskFrames ? str::format(", mask pixels the motion pass SEES ", w.winCheckPixels ? 100.0 * double(w.winMaskSeen) / double(w.winCheckPixels) : 0.0,
            " %") : std::string(),
          w.winMaskFrames ? str::format(", ACTORS (mask) ", w.winCheckPixels ? 100.0 * double(w.winActorPixels) / double(w.winCheckPixels) : 0.0,
            " % (", double(w.winMaskDraws) / double(w.winMaskFrames), " skinned draws a frame; with their OWN vectors ",
            w.winCheckPixels ? 100.0 * double(w.winOwnPixels) / double(w.winCheckPixels) : 0.0, " %, ", double(w.winActorNumbers) / double(w.winMaskFrames),
            " actors a frame)") : std::string(), ", particles / water ",
          w.winTransPixels ? 100.0 * double(w.winTransMarked) / double(w.winTransPixels) : 0.0, " %");
        w.winGpuMs = w.winCpuMs = w.winWaitMs = 0.0;
        w.winGpuN = w.winN = 0;
        w.winBadDepth = w.winBadMotion = w.winHandPixels = w.winCheckPixels = w.winTransMarked = w.winTransPixels = 0;
        w.winActorPixels = w.winMaskDraws = w.winMaskFrames = 0;
        w.winOwnPixels = w.winActorNumbers = 0;
        w.winMaskSeen = 0;
      }

      Logger::info(str::format("VR: FSR 3.1 (the MODWVR way, ", g_wayName, ") over 5 s: ", eyes, " | on the card: FSR's contexts ",
        uint32_t(vrFsr3MemoryBytes() >> 20), " MB + our pictures ", uint32_t(g_imageBytes >> 20), " MB | the address space: ", freeMb,
        " MB free, the largest block ", largestMb, " MB"));

      // 06/12 round 9: this mode's memory, once; the 32-bit address space guard (in-game FSR 3.1 only: the host's contexts are not ours)
      if (!g_hostWay) {
        if (!g_memLogged && vrFsr3MemoryBytes()) {
          g_memLogged = true;
          Logger::info(str::format("VR: FSR 3.1: memory: its two contexts ", uint32_t(vrFsr3MemoryBytes() >> 20), " MB, our pictures ",
            uint32_t(g_imageBytes >> 20), " MB, the 32-bit address space ", freeMb, " MB free (the largest block ", largestMb,
            " MB); the contexts are in this 32-bit process (with the external host they are not: ~1100 MB free there)"));
        }

        if (freeMb < 250 || largestMb < 32) {   // 06/12 round 10: the floor (crashes came at 52-69 MB free, a 2 MB largest block)
          g_memHealthySince = std::chrono::steady_clock::now();

          if (!g_memWarned) {
            g_memWarned = true;
            std::error_code ec;
            std::filesystem::create_directories("fnvvr", ec);
            // 06/12 round 10: one size step down a time (1 = 125 %, 2 = 100 % of the headset's area at most), kept in the file
            int step = 0;
            {
              std::ifstream old("fnvvr\\fsr3-memoria-baixa.txt");
              old >> step;
            }
            step = std::min(step + 1, 2);
            std::ofstream("fnvvr\\fsr3-memoria-baixa.txt") << step << " (" << freeMb << " MB free, the largest block " << largestMb << " MB)\n";
            Logger::warn(str::format("VR: FSR 3.1: memory LOW: ", freeMb, " MB of the 32-bit address space free (the largest block ", largestMb,
              " MB) - the game may crash; at the next start FSR 3.1's output is held at ", step >= 2 ? "100" : "125", " % of the headset's area "
              "(fnvvr\\fsr3-memoria-baixa.txt; the image mode is unchanged)"));
          }
        } else if (freeMb > 400 && std::chrono::duration<double>(std::chrono::steady_clock::now() - g_memHealthySince).count() > 600.0) {
          std::error_code ec;

          if (std::filesystem::remove("fnvvr\\fsr3-memoria-baixa.txt", ec))
            Logger::info("VR: FSR 3.1: memory healthy for 10 minutes (over 400 MB free): the output cap of the next start lifted");

          g_memHealthySince = std::chrono::steady_clock::now();
        }
      }
    }

    // 19/11: what it costs, per eye, every 900 frames
    if (e.cpuN >= 900) {
      Logger::info(str::format("VR: FSR temporal: eye ", eye, " drawn at ", rw, "x", rh, ", output ", dw, "x", dh, " into the ",
        ew, "x", eh, " eye; GPU ", e.gpuN ? e.gpuMs / e.gpuN : 0.0, " ms, CPU ", e.cpuMs / e.cpuN, " ms a frame (", e.cpuN, " frames",
        g_queries ? "" : ", the GPU not timed", "); jitter ", e.jitterPx / e.cpuN, " px on average (scale ", g_jitterScale,
        ", told ", g_tellFlipX ? "X reversed " : "", g_tellFlipY ? "Y reversed" : (g_tellFlipX ? "" : "as drawn"), "), the middle pixel moved ",
        e.motionPx[0] / e.cpuN, " px a frame at 2 m and ", e.motionPx[1] / e.cpuN, " at 20 m (motion vectors ", g_zeroMotion ? "ZERO" : "on", ")"));
      // 19/11: the proof of the vectors: this frame against the previous one moved by them (bilinear, the jitters taken into
      // account), not moved, and moved by them scaled and shifted; the smallest must be "as they are"
      if (e.checkPixels) {
        const char* names[10] = { "as they are", "not moved", "x0.8", "x1.2", "+0.5 px right", "+0.5 px left", "+0.5 px down", "+0.5 px up",
          "jitter NOT in the picture", "jitter the OTHER way" };
        uint32_t best = 0;
        std::string list;

        for (uint32_t k = 0; k < 10; k++) {
          if (e.errors[k] < e.errors[best])
            best = k;

          list += str::format(k ? ", " : "", names[k], " ", e.errors[k] / double(e.checkPixels));
        }

        Logger::info(str::format("VR: FSR temporal: eye ", eye, " check (", e.checkPixels, " pixels, ",
          100.0 * double(e.checkMoving) / double(e.checkPixels), " % moving over half a pixel): ", list, " -> the best: ", names[best],
          best == 0 ? " (the vectors are right)" : " (the vectors are OFF)", "; the drawn camera against ours: ", e.sceneUsed,
          " frames, at most ", e.posDiffMax, " units and ", e.angleDiffMax, " degrees apart"));

        // 05/12 (FSR 4 quality round): the same by how the camera moved; from the +-0.5 px and x0.8 / x1.2 errors (a parabola through
        // each three) the vectors' leftover offset in drawn pixels and their best scale: a systematic error shows as an offset or a
        // scale away from 1 (the mean over the class's frames; not a per-pixel spread)
        static const char* const classNames[4] = { "still", "head turning", "walking", "fast (vehicle)" };
        auto vertex = [] (double minus, double zero, double plus) {
          double den = minus + plus - 2.0 * zero;
          return den > 1.0e-12 ? (minus - plus) / (4.0 * den) : 0.0;
        };
        std::string classes;

        for (uint32_t c = 0; c < 4; c++) {
          if (!e.classPixels[c]) {
            classes += str::format(c ? " | " : "", classNames[c], ": no frames");
            continue;
          }

          const double* r = e.classErrors[c];
          uint32_t cb = 0;

          for (uint32_t k = 1; k < 10; k++)
            if (r[k] < r[cb])
              cb = k;

          classes += str::format(c ? " | " : "", classNames[c], ": ", e.classFrames[c], " frames, as they are ", r[0] / double(e.classPixels[c]),
            " (not moved ", r[1] / double(e.classPixels[c]), "), the best ", names[cb], ", leftover offset ", vertex(r[5], r[0], r[4]), " px right ",
            vertex(r[7], r[0], r[6]), " px down, best scale ", 1.0 + 0.4 * vertex(r[2], r[0], r[3]));
        }

        Logger::info(str::format("VR: FSR temporal: eye ", eye, " check by motion: ", classes));

        // 06/12 round 9: attached (nearer than the distance while riding, its vectors 'not moved') against the world beyond it
        Logger::info(str::format("VR: FSR temporal: eye ", eye, " check attached/world (riding ", e.ridingFrames, " frames, attached under ",
          g_attachedUnits / 70.0f, " m): attached ", e.attPixels, " pixels, as they are ", e.attPixels ? e.attErr[0] / double(e.attPixels) : 0.0,
          " / not moved ", e.attPixels ? e.attErr[1] / double(e.attPixels) : 0.0, " | world ", e.worldPixels, " pixels, as they are ",
          e.worldPixels ? e.worldErr[0] / double(e.worldPixels) : 0.0, " / not moved ", e.worldPixels ? e.worldErr[1] / double(e.worldPixels) : 0.0,
          " (the smaller should be 'as they are' in both)"));
        e.attErr[0] = e.attErr[1] = e.worldErr[0] = e.worldErr[1] = 0.0;
        e.attPixels = e.worldPixels = e.ridingFrames = 0;

        for (uint32_t c = 0; c < 4; c++) {
          for (double& err : e.classErrors[c])
            err = 0.0;

          e.classPixels[c] = e.classFrames[c] = 0;
        }
      }

      Logger::info(str::format("VR: FSR 3.1: the SDK's debug view scheduled ", vrFsr3DebugViewRuns(), " times so far (d3d9.vrFsr3DebugView)"));
      Logger::info(str::format("VR: FSR 3.1: eye ", eye, " depth: ", e.checkPixels ? 100.0 * double(e.skyPixels) / double(e.checkPixels) : 0.0,
        " % of the checked pixels at the far plane (all far = no depth: the vectors turn with the head only)"));
      e.skyPixels = 0;
      Logger::info(str::format("VR: FSR 3.1: eye ", eye, " jitter as drawn (the scene's frustum against the one set) in ", e.jitterMeasured,
        " frames: at most ", e.jitterOffMax, " px off the told jitter (", e.jitterOffFrames, " frames over 0.02 px), its size at most ",
        e.sizeOffMax, " px off"));
      e.jitterOffMax = e.sizeOffMax = 0.0;
      e.jitterOffFrames = e.jitterMeasured = 0;

      for (double& err : e.errors)
        err = 0.0;

      if (g_cleanDots)
        Logger::info(str::format("VR: FSR 3.1: eye ", eye, " cleaned for FSR in this window: ", e.badDepth, " depth pixels and ",
          e.badMotion, " motion vectors not a number / infinite (counted on the frames checked)"));

      if (g_transparency > 0.0f)
        Logger::info(str::format("VR: FSR 3.1: eye ", eye, " transparency mask (item C) in ", e.transFrames, " frames: ",
          e.transPixels ? 100.0 * double(e.transMarked) / double(e.transPixels) : 0.0, " % of the picture marked reactive (particles, fire,",
          " smoke, water, glass); the scene copies failed ", g_sceneCopyFailed, " times"));

      Logger::info(str::format("VR: FSR 3.1: eye ", eye, " hands' own motion (item B) in ", e.handFrames, " of ", e.cpuN,
        " frames", g_handMotion ? "" : " (off)"));
      e.handFrames = 0;
      e.transPixels = e.transMarked = e.transFrames = 0;
      e.badDepth = e.badMotion = 0;
      e.posDiffMax = e.angleDiffMax = 0.0;
      e.sceneUsed  = 0;
      e.checkPixels = e.checkMoving = 0;
      e.jitterPx = e.motionPx[0] = e.motionPx[1] = 0.0;
      e.cpuMs = e.gpuMs = 0.0;
      e.cpuN = e.gpuN = 0;
    }

    // 19/11: both eyes past their first 30 frames: FSR 3.1 started well, the mark goes
    if (e.frames + 1 == 30 && g_eyes[0].frames >= 29 && g_eyes[1].frames >= 29) {
      markCompiling(false);
      Logger::info("VR: FSR 3.1: 30 frames drawn by both eyes, its start went well (fsr3-compiling.txt removed)");
    }

    if (e.frames++ == 0 || (e.frames % 5400) == 0)
      Logger::info(str::format("VR: FSR temporal: eye ", eye, " frame ", e.frames, ", jitter (", jx, ", ", jy, ") px, colour format ",
        int(colorInfo.format), ", depth format ", int(depthInfo.format), ", eye format ", int(eyeInfo.format),
        ", near ", view.nearPlane, " far ", view.farPlane, reset ? " (history reset)" : ""));

    return true;
  }

}


// Called by the FSR 2 Vulkan backend around each pass's compilation
void vrFsr2LogPass(int pass, uint32_t flags, int done) {
  dxvk::Logger::info(dxvk::str::format("VR: FSR temporal: pass ", pass, done ? " compiled" : " compiling", " (variant flags ", flags, ")"));
}
