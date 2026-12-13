#include <windows.h>

#include <cstring>
#include <iterator>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_repeated_passes.h"

// 25/11: port of upstream v0.20 (e34ab549e "Stop the world passes after the left eye's from moving time on"), see the header.
// Addresses from upstream's vr_game_addresses.h, checked against the running game's decrypted image (fnv-re\FalloutNV.mem) by
// fnvvr-aviao\scripts\upstream_v1_check_exe.py: all 16 match.

namespace dxvk {

  namespace {

    // The game timer's step after the time multiplier (AppTimer + 0x0C = 0x011F63A0), read by BSFadeNode::OnVisible (0x00B4E490)
    // with the 6-byte fld at FadeStepReadSites
    constexpr uintptr_t TimerStepAfterMultiplier = 0x0C;
    constexpr uintptr_t FadeStepReadSites[]      = { 0x00B4E4DB, 0x00B4E85E, 0x00B4E945 };
    constexpr uint8_t   FadeStepRead[]           = { 0xD9, 0x05, 0xA0, 0x63, 0x1F, 0x01 };

    // BSShaderManager::fTimers[1]: the frame's step, returned by BSShaderManager::GetTimer(true) (light/shadow fades, the eye's
    // adaptation, the water's noise scroll, displacement and ripple timer)
    constexpr uintptr_t ShaderTimeStep           = 0x011F9410;
    constexpr uintptr_t ShaderGetTimer           = 0x00452E70;
    constexpr uint8_t   ShaderGetTimerCode[]     = {
      0x55, 0x8B, 0xEC, 0x0F, 0xB6, 0x45, 0x08, 0xF7, 0xD8, 0x1B, 0xC0,
      0xF7, 0xD8, 0xD9, 0x04, 0x85, 0x0C, 0x94, 0x1F, 0x01, 0x5D, 0xC3 };

    // Main::Swap: BSTimer::GetRealTimeSeconds for the loading fader, ScreenShot::TakeScreenShot;
    // TESWaterSystem::UpdateWaterSystem: UpdateActorsInWater, UpdateWaterSounds;
    // TESWaterSystem::UpdateWaterDisplacementSimulation: RenderDisplacementWaterStencil, BSSimpleArray::Add (x2),
    // ImageSpaceManager::RenderEffect; TESWaterSystem::UpdateWaterNoise: ImageSpaceManager::RenderEffect_2
    constexpr uintptr_t SwapFaderTimeCallSite        = 0x008700D2;
    constexpr uintptr_t TimerRealTimeSeconds         = 0x007013E0;
    constexpr uintptr_t SwapScreenshotCallSite       = 0x00870545;
    constexpr uintptr_t TakeScreenshot               = 0x00878860;
    constexpr uintptr_t WaterActorsCallSite          = 0x004E1FEC;
    constexpr uintptr_t WaterUpdateActors            = 0x004E8A00;
    constexpr uintptr_t WaterSoundsCallSite          = 0x004E1FFC;
    constexpr uintptr_t WaterUpdateSounds            = 0x004E6A80;
    constexpr uintptr_t WaterDisplaceStencilCallSite = 0x004E8F49;
    constexpr uintptr_t WaterDisplaceStencil         = 0x004E9550;
    constexpr uintptr_t WaterDisplaceAddCallSites[]  = { 0x004E93AC, 0x004E93BD };
    constexpr uintptr_t SimpleArrayAdd               = 0x006DB840;
    constexpr uintptr_t WaterDisplaceRenderCallSite  = 0x004E9424;
    constexpr uintptr_t ImageSpaceRenderEffect       = 0x00B97550;
    constexpr uintptr_t WaterNoiseRenderCallSite     = 0x004E43FD;
    constexpr uintptr_t ImageSpaceRenderEffect2      = 0x00B975F0;

    using RealTimeFn     = float (__fastcall*)(void* timer, void* unused);
    using ScreenshotFn   = void (__cdecl*)(const char* name);
    using WaterFn        = void (__fastcall*)(void* water, void* unused);
    using ArrayAddFn     = uintptr_t (__fastcall*)(void* array, void* unused, void* item);
    using RenderEffectFn = void (__fastcall*)(void* manager, void* unused,
      uint32_t effect, void* renderer, void* source, void* target, void* parameter, uint32_t flag);

    bool  g_enabled       = true;
    bool  g_installed     = false;
    bool  g_timeStepFound = false;
    bool  g_fadeStepFound = false;
    bool  g_repeating     = false;
    float g_savedTimeStep = 0.0f;

    // The step BSFadeNode::OnVisible reads instead of the game timer's
    float g_fadeStep = 0.0f;

    // The functions the redirected calls reached: the game's, or another mod's hook
    uintptr_t g_realTime        = TimerRealTimeSeconds;
    uintptr_t g_screenshot      = TakeScreenshot;
    uintptr_t g_waterActors     = WaterUpdateActors;
    uintptr_t g_waterSounds     = WaterUpdateSounds;
    uintptr_t g_displaceStencil = WaterDisplaceStencil;
    uintptr_t g_displaceAdd     = SimpleArrayAdd;
    uintptr_t g_displaceRender  = ImageSpaceRenderEffect;
    uintptr_t g_noiseRender     = ImageSpaceRenderEffect2;

    float& timerStep() {
      return *reinterpret_cast<float*>(VrGame::AppTimer + TimerStepAfterMultiplier);
    }

    float& shaderTimeStep() {
      return *reinterpret_cast<float*>(ShaderTimeStep);
    }

    bool skips() {
      return g_repeating;
    }

    // Code of another module (a plugin's hook on the call), not the game's nor ours (upstream's isForeignCode)
    bool foreignCode(uintptr_t target) {
      constexpr DWORD Executable = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
      MEMORY_BASIC_INFORMATION info = { };

      if (!VirtualQuery(reinterpret_cast<void*>(target), &info, sizeof(info))
       || info.State != MEM_COMMIT || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;

      if (!(info.Protect & Executable) && info.Type != MEM_IMAGE)
        return false;

      HMODULE self = nullptr;
      GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<const char*>(&foreignCode), &self);
      return info.AllocationBase != GetModuleHandleA(nullptr) && info.AllocationBase != self;
    }

    bool chainCall(uintptr_t site, uintptr_t expected, const void* hook, uintptr_t* previous);

  }


  bool vrChainGameCall(uintptr_t site, uintptr_t expected, const void* hook, uintptr_t* previous) {
    return chainCall(site, expected, hook, previous);
  }


  namespace {

    // The call redirected to our hook, which calls what it reached (the game's function, or a plugin's hook over it)
    bool chainCall(uintptr_t site, uintptr_t expected, const void* hook, uintptr_t* previous) {
      uintptr_t current = 0;

      if (!VrGameMemory::callTarget(site, &current) || (current != expected && !foreignCode(current)))
        return false;

      if (!VrGameMemory::redirectCall(site, current, hook))
        return false;

      if (current != expected)
        Logger::info(str::format("VR: Repeated passes: the call at 0x", std::hex, site, " already reached 0x", current,
          " (another module), kept in the chain"));

      *previous = current;
      return true;
    }

    void fadeStepRead(uint8_t (&code)[sizeof(FadeStepRead)], const float* step) {
      auto address = uint32_t(reinterpret_cast<uintptr_t>(step));
      std::memcpy(code, FadeStepRead, sizeof(code));
      std::memcpy(code + 2, &address, sizeof(address));
    }

    float __fastcall realTimeHook(void* timer, void* unused) {
      float seconds = reinterpret_cast<RealTimeFn>(g_realTime)(timer, nullptr);
      return skips() ? 0.0f : seconds;
    }

    void __cdecl screenshotHook(const char* name) {
      if (!skips())
        reinterpret_cast<ScreenshotFn>(g_screenshot)(name);
    }

    void __fastcall waterActorsHook(void* water, void* unused) {
      if (!skips())
        reinterpret_cast<WaterFn>(g_waterActors)(water, nullptr);
    }

    void __fastcall waterSoundsHook(void* water, void* unused) {
      if (!skips())
        reinterpret_cast<WaterFn>(g_waterSounds)(water, nullptr);
    }

    void __fastcall displaceStencilHook(void* water, void* unused) {
      if (!skips())
        reinterpret_cast<WaterFn>(g_displaceStencil)(water, nullptr);
    }

    uintptr_t __fastcall displaceAddHook(void* array, void* unused, void* item) {
      return skips() ? 0 : reinterpret_cast<ArrayAddFn>(g_displaceAdd)(array, nullptr, item);
    }

    void __fastcall displaceRenderHook(void* manager, void* unused,
        uint32_t effect, void* renderer, void* source, void* target, void* parameter, uint32_t flag) {
      if (!skips())
        reinterpret_cast<RenderEffectFn>(g_displaceRender)(manager, nullptr, effect, renderer, source, target, parameter, flag);
    }

    void __fastcall noiseRenderHook(void* manager, void* unused,
        uint32_t effect, void* renderer, void* source, void* target, void* parameter, uint32_t flag) {
      if (!skips())
        reinterpret_cast<RenderEffectFn>(g_noiseRender)(manager, nullptr, effect, renderer, source, target, parameter, flag);
    }

    void installFadeStep() {
      for (uintptr_t site : FadeStepReadSites) {
        if (!VrGameMemory::matches(site, FadeStepRead, sizeof(FadeStepRead))) {
          Logger::info(str::format("VR: Repeated passes: the fade step read at 0x", std::hex, site,
            " was not found, objects fade in and out once per eye"));
          return;
        }
      }

      g_fadeStep = timerStep();

      uint8_t patched[sizeof(FadeStepRead)];
      fadeStepRead(patched, &g_fadeStep);

      for (uintptr_t site : FadeStepReadSites)
        VrGameMemory::replaceBytes(site, FadeStepRead, patched, sizeof(patched));

      g_fadeStepFound = true;
    }

    uint32_t installSkips() {
      struct Skip {
        uintptr_t   site;
        uintptr_t   target;
        const void* hook;
        uintptr_t*  previous;
        const char* what;
      };

      const Skip list[] = {
        { SwapFaderTimeCallSite, TimerRealTimeSeconds, reinterpret_cast<const void*>(&realTimeHook), &g_realTime,
          "the loading screen's black fader goes twice as fast" },
        { SwapScreenshotCallSite, TakeScreenshot, reinterpret_cast<const void*>(&screenshotHook), &g_screenshot,
          "a screenshot is taken once per eye" },
        { WaterActorsCallSite, WaterUpdateActors, reinterpret_cast<const void*>(&waterActorsHook), &g_waterActors,
          "wading actors are updated once per eye" },
        { WaterSoundsCallSite, WaterUpdateSounds, reinterpret_cast<const void*>(&waterSoundsHook), &g_waterSounds,
          "the water sounds are placed once per eye" },
        { WaterDisplaceStencilCallSite, WaterDisplaceStencil, reinterpret_cast<const void*>(&displaceStencilHook), &g_displaceStencil,
          "the wading stencil is drawn once per eye" },
        { WaterDisplaceRenderCallSite, ImageSpaceRenderEffect, reinterpret_cast<const void*>(&displaceRenderHook), &g_displaceRender,
          "wading ripples are struck once per eye" },
        { WaterNoiseRenderCallSite, ImageSpaceRenderEffect2, reinterpret_cast<const void*>(&noiseRenderHook), &g_noiseRender,
          "the water's noise map is drawn once per eye" },
      };

      uint32_t taken = 0;

      for (const Skip& skip : list) {
        if (chainCall(skip.site, skip.target, skip.hook, skip.previous))
          taken += 1;
        else
          Logger::info(str::format("VR: Repeated passes: the call at 0x", std::hex, skip.site, " was not found, ", skip.what));
      }

      // Both calls fill the arrays the displacement effect empties: one without the other would leave half of them behind,
      // so both or neither, and both must reach the same function
      uintptr_t first = 0, second = 0;
      bool both = VrGameMemory::callTarget(WaterDisplaceAddCallSites[0], &first)
               && VrGameMemory::callTarget(WaterDisplaceAddCallSites[1], &second)
               && first == second && (first == SimpleArrayAdd || foreignCode(first));

      if (both) {
        uintptr_t previous = 0;
        both = chainCall(WaterDisplaceAddCallSites[0], SimpleArrayAdd, reinterpret_cast<const void*>(&displaceAddHook), &previous)
            && chainCall(WaterDisplaceAddCallSites[1], SimpleArrayAdd, reinterpret_cast<const void*>(&displaceAddHook), &previous);
        if (both)
          g_displaceAdd = previous;
      }

      if (both)
        taken += 1;
      else
        Logger::info("VR: Repeated passes: the wading offsets were not found, wading ripples are added once per eye");

      return taken;
    }

  }


  void vrRepeatedPassesConfigure(bool on) {
    g_enabled = on;
  }


  namespace {
    bool g_occlusionWanted = true;
  }


  void vrOcclusionCullingConfigure(bool on) {
    g_occlusionWanted = on;
  }


  bool vrOcclusionCullingWanted() {
    return g_occlusionWanted;
  }


  void vrRepeatedPassesInstall() {
    if (g_installed)
      return;

    if (!g_enabled) {
      Logger::info("VR: Repeated passes: off (d3d9.vrRepeatedPassesOnce False): fades, the eyes' adaptation and the water's time step run in every world pass");
      return;
    }

    if (!VrGameMemory::readable(VrGame::AppTimer, VrGame::TimerSize) || !VrGameMemory::readable(ShaderTimeStep, sizeof(float))) {
      Logger::info("VR: Repeated passes: the game's timers were not found, time moves on in every eye's world pass");
      return;
    }

    g_timeStepFound = VrGameMemory::matches(ShaderGetTimer, ShaderGetTimerCode, sizeof(ShaderGetTimerCode));

    if (!g_timeStepFound)
      Logger::info("VR: Repeated passes: the shader timers were not found, the water, light fades and the eyes' adaptation move once per eye");

    installFadeStep();
    uint32_t taken = installSkips();
    g_installed = true;

    Logger::info(str::format("VR: Repeated passes (d3d9.vrRepeatedPassesOnce): the world passes after the left eye's (right eye, scope's own view, ",
      "heal pass) see no time passing", g_timeStepFound ? ", shader timers included" : "", g_fadeStepFound ? ", fades included" : "",
      "; ", taken, " of 8 pieces of work they repeated are skipped"));
  }


  void vrRepeatedPassesBeginFrame() {
    if (g_installed && !g_repeating)
      g_fadeStep = timerStep();
  }


  void vrRepeatedPassesBegin() {
    if (!g_installed || g_repeating)
      return;

    g_repeating = true;
    g_fadeStep  = 0.0f;

    if (g_timeStepFound) {
      g_savedTimeStep  = shaderTimeStep();
      shaderTimeStep() = 0.0f;
    }

    static bool told = false;

    if (!told) {
      told = true;
      Logger::info("VR: Repeated passes: first world pass after the left eye's drawn with no time passing");
    }
  }


  void vrRepeatedPassesEnd() {
    if (!g_repeating)
      return;

    if (g_timeStepFound)
      shaderTimeStep() = g_savedTimeStep;

    g_fadeStep  = timerStep();
    g_repeating = false;
  }

}
