#include <cstring>
#include <iterator>
#include <string>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_hdr_scrub.h"
#include "vr_menu_scenes.h"
#include "vr_pipboy_render.h"
#include "vr_sky_anchor.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  namespace {

    // __thiscall functions on Main are called as __fastcall with an unused
    // second argument, which passes this in ECX and nothing in EDX
    using MainFn          = void  (__fastcall*)(void* main, void* unused);
    using RenderFn        = void  (__fastcall*)(void* main, void* unused,
      void* target, uint32_t renderedMenu, uint32_t flag);
    using InitTargetFn    = void* (__fastcall*)(void* main, void* unused,
      void* renderer, void* destination, uint32_t disableImageSpace, uint32_t multisampling);
    using CopyBackgroundFn = void (__fastcall*)(void* main, void* unused,
      void* imageSpaceManager, void* renderer, uint32_t multisampling, void* destination);
    using RestartTargetFn = void  (__fastcall*)(void* main, void* unused,
      void* target, uint32_t multisampling, uint32_t clearFlags);
    using DrawSceneFn     = void  (__fastcall*)(void* main, void* unused,
      void* sun, uint32_t drawHands, uint32_t wireframe, uint32_t vats);
    using AccumulatorPassFn = void (__fastcall*)(void* main, void* unused,
      void* accumulator, void* target);
    using ScreenFn        = void  (__fastcall*)(void* main, void* unused,
      void* screen, void* renderer);
    using ObjectFn        = uint32_t (__fastcall*)(void* object, void* unused);
    using GetEffectFn     = void* (__fastcall*)(void* manager, void* unused, uint32_t id);
    using SettingIntFn    = int32_t* (__fastcall*)(void* setting, void* unused);
    using BoolFn          = uint32_t (__cdecl*)();
    using PointerFn       = void* (__cdecl*)();

    VrPipBoyRender* g_pipBoyRender = nullptr;

    // Read instead of the thread count while the world is drawn behind the
    // Pip-Boy
    int32_t g_noThreads = 0;

    template<typename T>
    T read(uintptr_t address) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
      return value;
    }

    template<typename Fn>
    Fn game(uintptr_t address) {
      return reinterpret_cast<Fn>(address);
    }

    bool returnsTrue(uintptr_t function) {
      return (game<BoolFn>(function)() & 0xFF) != 0;
    }

    // 26/10: what each hooked call reached when it was taken over (the game's function, or another plugin's hook)
    uintptr_t g_background     = VrGame::PipBoyBackground;
    // 25/11: d3d9.vrWaitMenuLive (upstream v0.21 port)
    bool      g_waitMenuLive   = true;
    uintptr_t g_render         = VrGame::Render;
    uintptr_t g_initTarget     = VrGame::InitRenderTexture;
    uintptr_t g_copyBackground = VrGame::CopyMenuBackground;
    uintptr_t g_settingInt     = VrGame::SettingInt;
    uintptr_t g_renderPipBoy   = VrGame::RenderPipBoy;
    uintptr_t g_menuRender     = VrGame::Render;

    // 11/11 (user, online with Real Time Menus: the Pip-Boy open, the world in the game's own yellow, our colour gone,
    // the clouds lower; read statically from RealTimeMenus.dll): once the game is running, Real Time Menus rewrites the
    // rendered-menu render around the menu background's call. It NOPs 0x00870876..0x00870883, writes "push edx, push
    // eax" at 0x00870882 and calls its own world draw at 0x00870887 (two arguments, ret 8), which calls DrawWorld_Init
    // (0x00872B00) and the image space effects (0x00B55AC0) directly: our sky anchor and our single image space pass
    // left out; it also writes "mov byte [0x011DEA29], 1" over the background capture (0x00870009), so the game's own
    // DrawWorld_ImageSpace, run once more after the first-person model, takes the frozen background's HDR blend.
    // These bytes, as they were once ours were put in, are put back when found rewritten (the call alone cannot be
    // taken back: its arguments were rewritten with it)
    constexpr uintptr_t BackgroundRegion     = 0x00870870;   // the return of the target's call (0x0087086B)
    constexpr size_t    BackgroundRegionSize = 0x1C;         // up to the end of the background's call (0x0087088C)
    constexpr size_t    BackgroundKeep       = 6;            // 0x00870870..0x00870875: never rewritten by it
    uint8_t g_backgroundBytes[BackgroundRegionSize] = { };
    bool    g_backgroundSaved = false;

    std::string moduleOf(uintptr_t address) {
      HMODULE module = nullptr;

      if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCSTR>(address), &module) || !module)
        return "no module";

      char path[MAX_PATH] = { };
      GetModuleFileNameA(module, path, MAX_PATH);
      const char* name = std::strrchr(path, '\\');
      return name ? name + 1 : path;
    }

  }


  void vrWaitMenuLiveConfigure(bool on) {
    g_waitMenuLive = on;
  }


  VrPipBoyRender::~VrPipBoyRender() {
    // The patched calls stay in place and fall through to the game's functions
    g_pipBoyRender = nullptr;
  }


  std::unique_ptr<VrPipBoyRender> VrPipBoyRender::install(ScreenPassFn screenPass) {
    if (g_pipBoyRender)
      return nullptr;

    struct Redirect {
      uintptr_t   site;
      uintptr_t   target;
      const void* hook;
      uintptr_t*  reached;
    };

    const Redirect redirects[] = {
      { VrGame::PipBoyBackgroundCallSite,       VrGame::PipBoyBackground,   reinterpret_cast<const void*>(&backgroundHook),     &g_background },
      { VrGame::RaceSexBackgroundCallSite,      VrGame::PipBoyBackground,   reinterpret_cast<const void*>(&backgroundHook),     &g_background },
      { VrGame::WorldRenderCallSite,            VrGame::Render,             reinterpret_cast<const void*>(&worldRenderHook),    &g_render },
      { VrGame::MenuRenderCallSite,             VrGame::Render,             reinterpret_cast<const void*>(&menuRenderHook),     &g_menuRender },
      { VrGame::RenderedMenuTargetCallSite,     VrGame::InitRenderTexture,  reinterpret_cast<const void*>(&targetHook),         &g_initTarget },
      { VrGame::RenderedMenuBackgroundCallSite, VrGame::CopyMenuBackground, reinterpret_cast<const void*>(&copyBackgroundHook), &g_copyBackground },
      { VrGame::DrawSceneThreadsCallSite,       VrGame::SettingInt,         reinterpret_cast<const void*>(&threadsSettingHook), &g_settingInt },
      { VrGame::PipBoyScreenCallSite,           VrGame::RenderPipBoy,       reinterpret_cast<const void*>(&screenHook),         &g_renderPipBoy },
    };

    // All sites are checked before any is patched, so that a different executable is left as it is. 26/10: a call
    // another plugin already redirected is chained to it (calls sharing a hook must then reach the same one)
    uintptr_t targets[std::size(redirects)] = { };

    for (size_t i = 0; i < std::size(redirects); i++) {
      if (!VrGameMemory::callTarget(redirects[i].site, &targets[i])) {
        Logger::info("VR: The Pip-Boy render was not found, the Pip-Boy shows a frozen background");
        return nullptr;
      }

      for (size_t k = 0; k < i; k++) {
        if (redirects[k].reached == redirects[i].reached && targets[k] != targets[i]) {
          Logger::warn(str::format("VR: The Pip-Boy render's calls at 0x", std::hex, redirects[k].site, " and 0x",
            redirects[i].site, " reach different functions, the Pip-Boy shows a frozen background"));
          return nullptr;
        }
      }
    }

    for (size_t i = 0; i < std::size(redirects); i++) {
      if (targets[i] != redirects[i].target)
        Logger::info(str::format("VR: The Pip-Boy render's call at 0x", std::hex, redirects[i].site, " already goes to 0x",
          targets[i], std::dec, " (", moduleOf(targets[i]), "), the VR hook calls it in its place"));

      *redirects[i].reached = targets[i];
      VrGameMemory::redirectCall(redirects[i].site, targets[i], redirects[i].hook);
    }

    // 25/11 (upstream v0.21 port, 08e4d1f79; d3d9.vrWaitMenuLive True): TESMain::OnIdle captures the same frozen background each time
    // an hour passes in the sleep and wait menu (SleepWaitMenu::UpdateSleeping returned true; call at 0x0086ED86, Main in ECX), which set
    // the background flag, so the menu branch showed the blurred mono capture instead of the world from the first hour on. Sent to the
    // same hook as the Pip-Boy's capture when it reaches the same function (checked in the decrypted image: E8 -> 0x00871DC0)
    {
      constexpr uintptr_t SleepWaitBackgroundCallSite = 0x0086ED86;
      uintptr_t reached = 0;

      if (!g_waitMenuLive)
        Logger::info("VR: The wait menu's background stays the game's frozen capture (d3d9.vrWaitMenuLive False)");
      else if (VrGameMemory::callTarget(SleepWaitBackgroundCallSite, &reached) && reached == g_background
            && VrGameMemory::redirectCall(SleepWaitBackgroundCallSite, reached, reinterpret_cast<const void*>(&backgroundHook)))
        Logger::info("VR: The world stays live behind the wait menu while hours pass (d3d9.vrWaitMenuLive)");
      else
        Logger::info("VR: The wait menu's background capture was not found, waiting shows a frozen background");
    }

    // 11/11: the menu background's bytes as they are now, ours in them
    if (VrGameMemory::readable(BackgroundRegion, BackgroundRegionSize)) {
      std::memcpy(g_backgroundBytes, reinterpret_cast<const void*>(BackgroundRegion), BackgroundRegionSize);
      g_backgroundSaved = true;
    }

    std::unique_ptr<VrPipBoyRender> render(new VrPipBoyRender());
    render->m_screenPass = std::move(screenPass);
    g_pipBoyRender = render.get();
    return render;
  }


  void __fastcall VrPipBoyRender::backgroundHook(
          void*                 main,
          void*                 unused) {
    // Without the frozen background, its flag stays clear and the world
    // branch below draws the Pip-Boy or the character creation
    if (!g_pipBoyRender)
      game<MainFn>(g_background)(main, nullptr);
  }


  void __fastcall VrPipBoyRender::worldRenderHook(
          void*                 main,
          void*                 unused,
          void*                 target,
          uint32_t              renderedMenu,
          uint32_t              flag) {
    renderLive(g_render, main, target, renderedMenu, flag);
  }


  void __fastcall VrPipBoyRender::menuRenderHook(
          void*                 main,
          void*                 unused,
          void*                 target,
          uint32_t              renderedMenu,
          uint32_t              flag) {
    // 11/11: Swap's menu branch, the one taken while MenuBackgroundReady is set (by Real Time Menus with the Pip-Boy
    // open): the 10/11 clearing below was only on the world branch, where the flag is already clear
    renderLive(g_menuRender, main, target, renderedMenu, flag);
  }


  void VrPipBoyRender::renderLive(
          uintptr_t             function,
          void*                 main,
          void*                 target,
          uint32_t              renderedMenu,
          uint32_t              flag) {
    // The game's menu branch passes the same value: Render then draws the
    // rendered menu, unless the pause menu is open over it
    bool live = g_pipBoyRender && returnsTrue(VrGame::IsPipBoyOpen);

    if (g_pipBoyRender)
      g_pipBoyRender->noteOpen(live);

    if (live)
      renderedMenu = 1;

    // 10/11 (user: opening the Pip-Boy, the world all yellow, the sky yellow-green, paused or not; found: Real Time
    // Menus sets MenuBackgroundReady while the Pip-Boy is open, so DrawWorld_ImageSpace picks the HDR blend meant for a
    // frozen, already tone-mapped background, and the live world comes out without its tone map): clear for this draw
    auto ready = reinterpret_cast<volatile uint8_t*>(VrGame::MenuBackgroundReady);
    uint8_t wasReady = *ready;

    if (live) {
      g_pipBoyRender->m_renders++;

      if (wasReady) {
        if (!g_pipBoyRender->m_flagCleared)
          Logger::info(str::format("VR: Pip-Boy: the frozen background's flag (0x011DEA29) is set with the Pip-Boy open "
            "(another plugin's: Real Time Menus sets it), cleared while the frame is drawn (",
            function == g_menuRender ? "the menu branch" : "the world branch",
            "): the live world tone mapped as with the Pip-Boy closed"));

        g_pipBoyRender->m_flagCleared++;
      }

      *ready = 0;
    }

    game<RenderFn>(function)(main, nullptr, target, renderedMenu, flag);

    if (live)
      *ready = wasReady;
  }


  void VrPipBoyRender::noteOpen(bool open) {
    if (open && !m_openSeen) {
      m_openSeen    = true;
      m_openCount++;
      m_renders     = 0;
      m_worldDrawn  = 0;
      m_flagCleared = 0;
      return;
    }

    if (open || !m_openSeen)
      return;

    m_openSeen = false;
    Logger::info(str::format("VR: Pip-Boy: closed (opening ", m_openCount, "): ", m_renders, " frames drawn open; the live "
      "world drawn behind it by the VR layer (the sky on the eyes, one image space pass) in ", m_worldDrawn,
      " of them; the frozen background's flag cleared in ", m_flagCleared, "; the menu background's bytes put back ",
      m_retaken, " time(s) this session"));

    if (m_renders && m_worldDrawn < m_renders)
      Logger::warn(str::format("VR: Pip-Boy: in ", m_renders - m_worldDrawn, " frames open the world behind it was not "
        "drawn by the VR layer (another plugin's draw, or the game's frozen background)"));
  }


  void VrPipBoyRender::retakeBackgroundCall() {
    if (!g_backgroundSaved || !VrGameMemory::readable(BackgroundRegion, BackgroundRegionSize))
      return;

    uint8_t now[BackgroundRegionSize];
    std::memcpy(now, reinterpret_cast<const void*>(BackgroundRegion), BackgroundRegionSize);

    if (!std::memcmp(now, g_backgroundBytes, BackgroundRegionSize))
      return;

    // Only the bytes past the call's return: we are called from 0x0087086B and come back to 0x00870870
    uintptr_t theirs = 0;
    VrGameMemory::callTarget(VrGame::RenderedMenuBackgroundCallSite, &theirs);
    bool sameStart = !std::memcmp(now, g_backgroundBytes, BackgroundKeep);

    if (!sameStart || !VrGameMemory::replaceBytes(BackgroundRegion + BackgroundKeep, now + BackgroundKeep,
          g_backgroundBytes + BackgroundKeep, BackgroundRegionSize - BackgroundKeep)) {
      if (!m_retakeFailed) {
        m_retakeFailed = true;
        Logger::warn(str::format("VR: Pip-Boy: the menu background's bytes (0x00870870) were rewritten by ",
          moduleOf(theirs), " and could not be put back", sameStart ? "" : " (its start changed too)",
          ": that plugin draws the world behind the Pip-Boy"));
      }

      return;
    }

    m_retaken++;

    if (m_retaken <= 5)
      Logger::info(str::format("VR: Pip-Boy: the menu background's bytes (0x00870876..0x0087088B) were rewritten after "
        "the VR hook went in, its call going to ", moduleOf(theirs), " (0x", std::hex, theirs, std::dec, "): put back "
        "as they were (", m_retaken, "); the VR layer draws the live world behind the Pip-Boy (the sky on the eyes, the "
        "image space once)"));
  }


  void* __fastcall VrPipBoyRender::targetHook(
          void*                 main,
          void*                 unused,
          void*                 renderer,
          void*                 destination,
          uint32_t              disableImageSpace,
          uint32_t              multisampling) {
    void* target = game<InitTargetFn>(g_initTarget)(
      main, nullptr, renderer, destination, disableImageSpace, multisampling);

    if (g_pipBoyRender) {
      g_pipBoyRender->m_target = target;

      // 11/11: before the background's call this render makes right after this one returns
      g_pipBoyRender->retakeBackgroundCall();
    }

    return target;
  }


  void __fastcall VrPipBoyRender::copyBackgroundHook(
          void*                 main,
          void*                 unused,
          void*                 imageSpaceManager,
          void*                 renderer,
          uint32_t              multisampling,
          void*                 destination) {
    // Without a frozen background there is nothing to copy: the world
    // branch draws the rendered menu, and the world is drawn behind it
    bool frozen = read<uint8_t>(VrGame::MenuBackgroundReady) && !returnsTrue(VrGame::IsPipBoyShown);

    if (!g_pipBoyRender || !g_pipBoyRender->m_target || frozen || g_pipBoyRender->m_copying) {
      // 11/11: a plugin that found this hook and calls it back reaches the game's own
      uintptr_t function = g_pipBoyRender && g_pipBoyRender->m_copying ? VrGame::CopyMenuBackground : g_copyBackground;
      bool outer = g_pipBoyRender && !g_pipBoyRender->m_copying;

      if (outer)
        g_pipBoyRender->m_copying = true;

      game<CopyBackgroundFn>(function)(
        main, nullptr, imageSpaceManager, renderer, multisampling, destination);

      if (outer)
        g_pipBoyRender->m_copying = false;

      return;
    }

    g_pipBoyRender->drawWorld(static_cast<uint8_t*>(main), g_pipBoyRender->m_target);
    g_pipBoyRender->m_target = nullptr;
  }


  int32_t* __fastcall VrPipBoyRender::threadsSettingHook(
          void*                 setting,
          void*                 unused) {
    if (g_pipBoyRender && g_pipBoyRender->m_drawingWorld)
      return &g_noThreads;

    return game<SettingIntFn>(g_settingInt)(setting, nullptr);
  }


  void __fastcall VrPipBoyRender::screenHook(
          void*                 main,
          void*                 unused,
          void*                 screen,
          void*                 renderer) {
    // Other rendered menus, such as the character creation, are drawn on
    // the menu panel
    if (VrMenuScenes::movesRenderedMenu())
      return;

    VrVector3 shift;

    if (!g_pipBoyRender || !g_pipBoyRender->m_screenPass || !firstPersonShift(shift)) {
      game<ScreenFn>(g_renderPipBoy)(main, nullptr, screen, renderer);
      return;
    }

    if (!g_pipBoyRender->m_loggedScreen) {
      Logger::info("VR: The Pip-Boy screen is drawn with the eye's camera");
      g_pipBoyRender->m_loggedScreen = true;
    }

    // Copied first: the callback may replace itself
    ScreenPassFn screenPass = g_pipBoyRender->m_screenPass;

    screenPass(&shift);
    game<ScreenFn>(g_renderPipBoy)(main, nullptr, screen, renderer);
    screenPass(nullptr);
  }


  void VrPipBoyRender::drawWorld(uint8_t* main, void* target) {
    // The same steps as the game's normal world render, without the
    // first-person model, which the rendered-menu render draws after this
    uint32_t multisampling = game<BoolFn>(VrGame::IsMultisampling)() & 0xFF;

    auto shadowSceneNode = read<void*>(VrGame::ShadowSceneNodes);

    if (shadowSceneNode && (game<ObjectFn>(VrGame::IsWireframe)(shadowSceneNode, nullptr) & 0xFF))
      return;

    if (!m_loggedWorld) {
      Logger::info("VR: The live world is drawn behind the Pip-Boy and the character creation");
      m_loggedWorld = true;
    }

    if (m_openSeen)
      m_worldDrawn++;

    VrSkyAnchor::drawWorldInit(main);
    game<MainFn>(VrGame::DrawWorldUpdateWater)(main, nullptr);
    game<RestartTargetFn>(VrGame::DrawWorldRestartTarget)(main, nullptr, target, multisampling, VrGame::ClearBackAndDepth);

    m_drawingWorld = true;
    game<DrawSceneFn>(VrGame::DrawWorldDrawScene)(main, nullptr, nullptr, 0, 0, 0);
    m_drawingWorld = false;

    // 10/11 (the yellow staying after the Pip-Boy closed): the normal path scrubs the HDR scene in sceneHook; this draw
    // does not pass there, and one NaN in the HDR measure stays in the adapted brightness for good
    vrHdrScrub();

    auto accumulator = *reinterpret_cast<void**>(main + VrGame::MainWorldAccumulator);

    if (accumulator && returnsTrue(VrGame::IsRefractionEnabled)
     && game<ObjectFn>(VrGame::RefractivePassCount)(accumulator, nullptr))
      game<AccumulatorPassFn>(VrGame::DrawWorldRefraction)(main, nullptr, accumulator, target);

    void* imageSpace = game<PointerFn>(VrGame::ImageSpaceManagerSingleton)();
    void* depthOfField = imageSpace
      ? game<GetEffectFn>(VrGame::ImageSpaceGetEffect)(imageSpace, nullptr, VrGame::ImageSpaceDepthOfField)
      : nullptr;

    if (accumulator && depthOfField && (game<ObjectFn>(VrGame::ImageSpaceDoDepth)(depthOfField, nullptr) & 0xFF))
      game<AccumulatorPassFn>(VrGame::DrawWorldDoDepth)(main, nullptr, accumulator, target);

    // The rendered-menu render applies the image space effects once the
    // first-person model is drawn, as the normal world render does. With the
    // frozen background's flag clear it applies all of them, so applying
    // them here too would tone map and tint the world twice.
    game<RestartTargetFn>(VrGame::DrawWorldRestartTarget)(main, nullptr, target, multisampling, VrGame::ClearDepth);
  }


  bool VrPipBoyRender::firstPersonShift(VrVector3& shift) {
    // The model is drawn with its root's translation replaced by the draw
    // origin. Both points are brought to the world by the root's parent, so
    // the shift between the spaces is the parent's transform of their
    // difference.
    auto player = read<uint8_t*>(VrGame::Player);
    auto root   = player ? *reinterpret_cast<uint8_t**>(player + VrGame::PlayerFirstPersonRoot) : nullptr;
    auto parent = root ? *reinterpret_cast<uint8_t**>(root + VrGame::ObjectParent) : nullptr;

    if (!parent)
      return false;

    VrVector3 local, origin;
    std::memcpy(&local, root + VrGame::NodeLocalTranslate, sizeof(local));
    std::memcpy(&origin, reinterpret_cast<const void*>(VrGame::FirstPersonDrawOrigin), sizeof(origin));

    VrGameRotation rotate;
    std::memcpy(rotate.m, parent + VrGame::ObjectWorldRotation, sizeof(rotate.m));
    float scale = *reinterpret_cast<const float*>(parent + VrGame::ObjectWorldScale);

    shift = (rotate * (local - origin)) * scale;
    return true;
  }

}
