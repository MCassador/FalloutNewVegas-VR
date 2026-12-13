#include <chrono>   // 06/12 round 18
#include <intrin.h>   // 07/12 html0712: __rdtsc
#include <algorithm>
#include <cstdio>
#include <cstring>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_console_screen.h"
#include "vr_device_probe.h"   // 07/12 painel0712c: g_vrProbeInOffscreenUi
#include "vr_menu_capture.h"
#include "vr_pipboy_always_on.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_space.h"
#include "vr_module_path.h"

namespace dxvk {

  void vrOffscreenUiNote(double gameMs, double oursMs);   // vr_render_passes.cpp (06/12 round 18)

  bool vrEyeFinalFrustumNow(VrGameFrustum& out);   // vr_stereo_renderer.cpp (05/12 night, perf-0512)

  namespace {

    using HeapFn          = void* (__cdecl*)(size_t size);
    using MethodFn        = void  (__thiscall*)(void* object);
    using IdleFn          = bool  (__thiscall*)(void* object);
    using DrawFn          = void  (__thiscall*)(void* menu, void* texture, uint32_t clearFlags, void* target);
    using CompressXmlFn   = void* (__cdecl*)(const char* name, const char* text);
    using CacheSetAtFn    = void  (__thiscall*)(void* map, const char* name, void* storage);
    using CacheRemoveAtFn = bool  (__thiscall*)(void* map, const char* name);
    using ReadFileFn      = void* (__thiscall*)(void* parent, const char* name);
    using ChildByNameFn   = void* (__thiscall*)(void* tile, const char* name);
    using SetStringFn     = void  (__thiscall*)(void* tile, uint32_t trait, const char* text, bool propagate);
    using SetFloatFn      = void  (__thiscall*)(void* tile, uint32_t trait, float value, bool propagate);
    using GetFloatFn      = float (__thiscall*)(void* tile, uint32_t trait);
    using DestroyFn       = void  (__thiscall*)(void* object, uint32_t free);
    using AssignFn        = void* (__thiscall*)(void* pointer, void* object);
    using TextureManagerFn = void* (__cdecl*)();
    using BorrowFn        = void* (__thiscall*)(void* manager, void* renderer, uint32_t type,
      uint32_t a, uint32_t b, uint32_t c);
    using ReturnFn        = void  (__thiscall*)(void* manager, void* texture);
    using MainFn          = void  (__thiscall*)(void* main);
    using ScreenFn        = void  (__thiscall*)(void* main, void* screen, void* renderer);
    using OffscreenFn     = void  (__cdecl*)();

    // Name the tiles are stored and read under; the game looks its menus
    // up by the name after the last backslash
    constexpr char XmlName[]  = "fnvvr_console.xml";

    // 07/11 (user: the game crashes opening the console; the crash log: in Tile::ReadFile under ui_organizer.dll): User
    // Interface Organizer replaces the game's reading of menu XML with its own, from the file (for its includes); the
    // console's XML kept only in the game's XML cache is no file, and the read crashed. With UIO loaded it is written to
    // Data\Menus and read from there, as the game's own menus are
    constexpr char XmlPath[]  = "Data\\Menus\\fnvvr_console.xml";

    bool uioLoaded() {
      static const bool loaded = GetModuleHandleA("ui_organizer.dll") != nullptr;
      return loaded;
    }
    constexpr char RootName[] = "FNVVRConsole";

    // Layout of the game's terminal menu (computers_menu.xml), in its units
    constexpr uint32_t TextLeft      = 100;
    constexpr uint32_t HeaderTop     = 60;
    constexpr uint32_t LineHeight    = 25;
    constexpr uint32_t CharWidth     = 17;
    constexpr uint32_t CommandBottom = 30;
    constexpr uint32_t CursorSize    = 17;
    constexpr uint32_t CursorDrop    = 4;
    // A blank line between the header and the output
    constexpr uint32_t OutputTop     = HeaderTop + 3 * LineHeight;

    // Near and far planes of the eyes' camera on the terminal, in metres
    constexpr float NearPlane = 0.05f;
    constexpr float FarPlane  = 20.0f;

    VrConsoleScreen* g_screen = nullptr;

    template<typename T>
    T& field(void* object, uintptr_t offset) {
      return *reinterpret_cast<T*>(static_cast<uint8_t*>(object) + offset);
    }

    template<typename Fn>
    Fn method(void* object, uintptr_t slot) {
      return *reinterpret_cast<Fn*>(field<uint8_t*>(object, 0) + slot);
    }

    template<typename Fn>
    Fn game(uintptr_t address) {
      return reinterpret_cast<Fn>(address);
    }

    uint8_t* interfaceManager() {
      return *reinterpret_cast<uint8_t* const*>(VrGame::InterfaceManager);
    }

    std::string outputName(uint32_t line) {
      return str::format("fnvvr_console_output_", line);
    }

    // The game's terminal menu without its lists: the 4:3 area of the
    // screen with the Pip-Boy's background, the header, the lines of output
    // and the command line in the terminal font, and the block cursor
    std::string buildXml() {
      std::string brightness = str::format("<brightness><copy src=\"", RootName, "\" trait=\"brightness\"/></brightness>");

      std::string xml = str::format(
        "<rect name=\"", RootName, "\">"
          "<locus>&true;</locus>"
          "<width><copy src=\"screen()\" trait=\"width\"/></width>"
          "<height><copy src=\"screen()\" trait=\"height\"/></height>"
          "<systemcolor>&terminal;</systemcolor>"
          "<brightness>"
            "<copy>255</copy><onlyif>&highdef;</onlyif>"
            "<add><copy>175</copy><onlyifnot>&highdef;</onlyifnot></add>"
          "</brightness>"
          "<rect name=\"fnvvr_console_area\">"
            "<depth>3</depth>"
            "<locus>&true;</locus>"
            "<height><copy src=\"screen()\" trait=\"height\"/><mult>0.75</mult></height>"
            "<width><copy src=\"me()\" trait=\"height\"/><mult>4</mult><div>3</div></width>"
            "<image name=\"fnvvr_console_background\">"
              "<filename>Interface\\Shared\\Background\\pipboy.dds</filename>"
              "<width><copy src=\"parent()\" trait=\"width\"/></width>"
              "<height><copy src=\"parent()\" trait=\"height\"/></height>"
              "<x>10</x>"
              "<zoom>&scale;</zoom>"
              "<depth>-3</depth>"
              "<alpha>255</alpha>"
              "<brightness>90</brightness>"
            "</image>");

      for (uint32_t i = 0; i < 2; i++) {
        xml += str::format(
            "<text name=\"fnvvr_console_header", i + 1, "\">"
              "<y>", HeaderTop + i * LineHeight, "</y>"
              "<font>5</font>", brightness,
            "</text>");
      }

      for (uint32_t i = 0; i < VrTerminalTextLayout::OutputLines; i++) {
        xml += str::format(
            "<text name=\"", outputName(i), "\">"
              "<x>", TextLeft, "</x>"
              "<y>", OutputTop + i * LineHeight, "</y>"
              "<font>5</font>", brightness,
            "</text>");
      }

      xml += str::format(
            "<text name=\"fnvvr_console_command\">"
              "<x>", TextLeft, "</x>"
              "<y><copy src=\"parent()\" trait=\"height\"/><sub>", LineHeight + CommandBottom, "</sub></y>"
              "<font>5</font>", brightness,
            "</text>"
            "<image name=\"fnvvr_console_cursor\">"
              "<filename>solid.dds</filename>"
              "<texatlas>Interface\\InterfaceShared.tai</texatlas>"
              "<x>", TextLeft, "</x>"
              "<y><copy src=\"sibling(fnvvr_console_command)\" trait=\"y\"/><add>", CursorDrop, "</add></y>"
              "<width>", CursorSize, "</width>"
              "<height>", CursorSize, "</height>"
              "<alpha>255</alpha>", brightness,
            "</image>"
          "</rect>"
        "</rect>");

      return xml;
    }

    void setFloat(void* tile, uint32_t trait, float value) {
      game<SetFloatFn>(VrGame::TileSetFloat)(tile, trait, value, true);
    }

    void setString(void* tile, const std::string& text) {
      game<SetStringFn>(VrGame::TileSetString)(tile, VrGame::TileTraitString, text.c_str(), true);
    }

    const char* settingText(uintptr_t setting) {
      return field<const char*>(reinterpret_cast<void*>(setting), VrGame::SettingValue);
    }

    bool supported() {
      struct Prologue {
        uintptr_t      address;
        const uint8_t* bytes;
        size_t         size;
      };

      const Prologue prologues[] = {
        { VrGame::TerminalConstruct,      VrGame::TerminalConstructPrologue,      sizeof(VrGame::TerminalConstructPrologue) },
        { VrGame::CompressAndStoreXml,    VrGame::CompressAndStoreXmlPrologue,    sizeof(VrGame::CompressAndStoreXmlPrologue) },
        { VrGame::XmlCacheSetAt,          VrGame::XmlCacheSetAtPrologue,          sizeof(VrGame::XmlCacheSetAtPrologue) },
        { VrGame::XmlCacheRemoveAt,       VrGame::XmlCacheRemoveAtPrologue,       sizeof(VrGame::XmlCacheRemoveAtPrologue) },
        { VrGame::TileReadFile,           VrGame::TileReadFilePrologue,           sizeof(VrGame::TileReadFilePrologue) },
        { VrGame::TileGetChildByName,     VrGame::TileGetChildByNamePrologue,     sizeof(VrGame::TileGetChildByNamePrologue) },
        { VrGame::TileSetString,          VrGame::TileSetStringPrologue,          sizeof(VrGame::TileSetStringPrologue) },
        { VrGame::TileSetFloat,           VrGame::TileSetFloatPrologue,           sizeof(VrGame::TileSetFloatPrologue) },
        { VrGame::TileGetFloat,           VrGame::TileGetFloatPrologue,           sizeof(VrGame::TileGetFloatPrologue) },
        { VrGame::HeapAllocate,           VrGame::HeapAllocatePrologue,           sizeof(VrGame::HeapAllocatePrologue) },
        { VrGame::GetTextureManager,      VrGame::GetTextureManagerBytes,         sizeof(VrGame::GetTextureManagerBytes) },
        { VrGame::BorrowRenderedTexture,  VrGame::BorrowRenderedTexturePrologue,  sizeof(VrGame::BorrowRenderedTexturePrologue) },
        { VrGame::ReturnRenderedTexture,  VrGame::ReturnRenderedTexturePrologue,  sizeof(VrGame::ReturnRenderedTexturePrologue) },
        { VrGame::NiPointerAssign,        VrGame::NiPointerAssignPrologue,        sizeof(VrGame::NiPointerAssignPrologue) },
        { VrGame::DrawRenderedMenuParent, VrGame::DrawRenderedMenuParentPrologue, sizeof(VrGame::DrawRenderedMenuParentPrologue) },
        { VrGame::RenderPipBoy,           VrGame::RenderPipBoyPrologue,           sizeof(VrGame::RenderPipBoyPrologue) },
        { VrGame::ComputersHeaderUseSite, VrGame::ComputersHeaderUse,             sizeof(VrGame::ComputersHeaderUse) },
      };

      for (const auto& prologue : prologues) {
        if (!VrGameMemory::matches(prologue.address, prologue.bytes, prologue.size))
          return false;
      }

      return VrGameMemory::readable(VrGame::InterfaceManager, sizeof(uintptr_t))
          && VrGameMemory::readable(VrGame::MainSingleton, sizeof(uintptr_t))
          && VrGameMemory::readable(VrGame::Renderer, sizeof(uintptr_t))
          && VrGameMemory::readable(VrGame::WorldSceneGraph, sizeof(uintptr_t))
          && VrGameMemory::readable(VrGame::InterfaceFxTexture, sizeof(uintptr_t))
          && VrGameMemory::readable(VrGame::ComputersHeader2, VrGame::SettingValue + sizeof(uintptr_t));
    }

  }


  std::unique_ptr<VrConsoleScreen> VrConsoleScreen::install(IDirect3DDevice9* device) {
    if (g_screen)
      return nullptr;

    if (!supported() || !VrGameMemory::redirectCall(VrGame::OffscreenInterfaceCallSite,
        VrGame::UpdateOffscreenInterface, reinterpret_cast<const void*>(&offscreenHook))) {
      Logger::warn("VR: The game's terminal was not found, the console is shown without it");
      return nullptr;
    }

    std::unique_ptr<VrConsoleScreen> screen(new VrConsoleScreen(device));
    screen->m_keyboard = VrTerminalKeyboardModel::create();
    g_screen = screen.get();
    return screen;
  }


  VrConsoleScreen::~VrConsoleScreen() {
    // The patched call stays in place and falls through to the game's
    // function. The game's objects are left to the game, which may be
    // shutting down.
    g_screen = nullptr;
  }


  bool VrConsoleScreen::show(const VrPose& anchor, float width) {
    m_anchor = anchor;

    if (m_shown && !m_closing)
      return true;

    // Opened again while folding: the keyboard unfolds again
    if (m_shown) {
      m_closing = false;

      if (m_keyboard)
        m_keyboard->attach(field<void*>(m_menu, VrGame::TerminalModel));

      return true;
    }

    uint8_t* manager = interfaceManager();

    // A terminal of the world uses the same model
    if (m_failed || !manager || field<void*>(manager, VrGame::InterfaceRenderedMenu))
      return false;

    if (!createTiles() || !openMenu(width)) {
      Logger::err("VR: Failed to show the console on the game's terminal");
      destroyTiles();
      m_failed = true;
      return false;
    }

    m_textSet = false;
    setHeader();
    m_shown = true;

    m_debugTextCulled = false;
    hideDebugText();

    if (m_keyboard && m_keyboard->attach(field<void*>(m_menu, VrGame::TerminalModel)))
      Logger::info("VR: The console is shown on the game's terminal, with the keyboard of the world's terminals");
    else
      Logger::info("VR: The console is shown on the game's terminal");

    return true;
  }


  void VrConsoleScreen::close() {
    if (!hasKeyboard()) {
      hide();
      return;
    }

    m_keyboard->close();
    m_closing = true;
  }


  void VrConsoleScreen::update(float dt) {
    if (!m_shown || !m_keyboard)
      return;

    auto previous = m_keyboard->state();
    m_keyboard->update(dt);

    VrPanelPlacement plate;

    if (previous == VrTerminalKeyboardModel::State::Opening && keyboardPlacement(plate)) {
      Logger::info(str::format("VR: The console's keyboard is unfolded, its keys ", plate.width, " m by ",
        plate.height, " m at (", plate.pose.position.x, ", ", plate.pose.position.y, ", ", plate.pose.position.z, ")"));
    }

    if (m_closing && !hasKeyboard())
      hide();
  }


  bool VrConsoleScreen::keyboardPlacement(VrPanelPlacement& placement) const {
    if (!m_shown || m_closing || !m_keyboard
     || m_keyboard->state() != VrTerminalKeyboardModel::State::Open)
      return false;

    placement = VrTerminalKeyboardPlate::placement(m_keyboard->keyboardTransform(),
      m_anchor, m_target, m_unitsPerMetre);
    return true;
  }


  void VrConsoleScreen::hide() {
    if (!m_shown)
      return;

    if (m_keyboard)
      m_keyboard->detach();

    m_closing = false;

    method<MethodFn>(m_menu, VrGame::TerminalOnMenuClose)(m_menu);

    field<void*>(m_menu, VrGame::TerminalMenuTile) = nullptr;
    game<AssignFn>(VrGame::NiPointerAssign)(m_menu + VrGame::TerminalMenuRoot, nullptr);

    destroyTiles();
    releaseTexture();
    restoreDebugText();
    m_shown = false;
  }


  void VrConsoleScreen::setText(const VrTerminalScreenText& text) {
    if (!m_shown)
      return;

    // Every tile is set the first time, then only the ones that changed
    for (uint32_t i = 0; i < m_output.size(); i++) {
      const std::string& line  = i < text.output.size()   ? text.output[i]   : std::string();
      const std::string& drawn = i < m_text.output.size() ? m_text.output[i] : std::string();

      if (!m_textSet || line != drawn)
        setString(m_output[i], line);
    }

    if (!m_textSet || text.command != m_text.command)
      setString(m_command, text.command);

    if (!m_textSet || text.cursorColumn != m_text.cursorColumn)
      setFloat(m_cursor, VrGame::TileTraitX, float(TextLeft + text.cursorColumn * CharWidth));

    if (!m_textSet || text.cursorShown != m_text.cursorShown)
      setFloat(m_cursor, VrGame::TileTraitVisible, text.cursorShown ? 1.0f : 0.0f);

    m_text    = text;
    m_textSet = true;
  }


  void VrConsoleScreen::drawEye(const VrEyeView& eye) {
    if (!m_shown || !m_texture)
      return;

    // The game shows the console's own lines in white over the view
    hideDebugText();

    uint8_t* manager = interfaceManager();
    void*    main      = *reinterpret_cast<void* const*>(VrGame::MainSingleton);
    void*    renderer  = *reinterpret_cast<void* const*>(VrGame::Renderer);
    uint8_t* graph     = *reinterpret_cast<uint8_t* const*>(VrGame::WorldSceneGraph);

    if (!manager || !main || !renderer || !graph)
      return;

    // 05/12 night (perf-0512): under FSR temporal / the external upscaler the eye is drawn widened and cropped: the screen with the
    // eye's own final frustum, as the scene (with the plain one it landed stretched 1.45x and shifted, out of the kept columns in one eye)
    VrGameFrustum frustum = vrComputeGameFrustum(eye.fov);
    const bool asScene = vrEyeFinalFrustumNow(frustum);
    static bool said = false;

    if (!said) {
      said = true;
      Logger::info(str::format("VR: Console screen: drawn into the eye with ", asScene ? "the eye's own widened frustum (FSR temporal's crop)" : "the eye's plain frustum",
        " (d3d9.vrScreenPassEyeFrustum)"));
    }

    m_camera.apply(vrComputeMenuSceneCameraPose(m_anchor, eye.pose, m_target, m_unitsPerMetre), frustum);

    // The game draws the current rendered menu: the console's terminal is
    // that menu for these two calls. The world's culling process keeps the
    // camera they set, which is put back after.
    void*  culler = field<void*>(graph, VrGame::SceneGraphCuller);
    void*  camera = culler ? field<void*>(culler, VrGame::CullerCamera) : nullptr;
    void*& current = field<void*>(manager, VrGame::InterfaceRenderedMenu);
    void*  previous = current;
    current = m_menu;

    // The screen is drawn with the texture the game's interface texture
    // points to; the pointer is swapped without touching either count
    void*& texture = *reinterpret_cast<void**>(VrGame::InterfaceFxTexture);
    void*  gameTexture = texture;
    texture = m_texture;

    // The keyboard is drawn with the console's copy of the terminal texture
    if (m_keyboard)
      m_keyboard->beginDraw(m_keyboardTexture);

    // The terminal is nearer than the world, which never hides it. The
    // game's renderer is between its world and interface passes here, so
    // the device clears the depth buffer the eye is drawn with.
    m_device->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
    game<MainFn>(VrGame::DrawRenderedMenuParent)(main);
    game<ScreenFn>(VrGame::RenderPipBoy)(main, field<void*>(m_menu, VrGame::TerminalScreen), renderer);

    if (m_keyboard)
      m_keyboard->endDraw();

    texture = gameTexture;
    current = previous;

    if (culler)
      field<void*>(culler, VrGame::CullerCamera) = camera;
  }


  // 07/12 (perf0712b; logs 07/12: every opening of the real Pip-Boy = one Main::UpdateOffscreenInterface call of 52-98 ms, ours around it
  // at most 2.3 ms): the game's call split into its pieces, timing only, nothing changed (d3d9.vrOffscreenUiSplit). Main::UpdateOffscreenInterface
  // 0x00871A50 calls Interface::LastMinuteUpdate (0x007058E0 at 0x00871AEF / 0x00871C77) and then the rendered menu's Draw (a virtual call,
  // 0x00871C43: the rest). InterfaceManager::LastMinuteUpdate 0x00713C70: the AI threads' wait (AILinearTaskThreadManager::WaitForEvent
  // 0x008C7A70 at 0x00713CA4, only with the setting at 0x011C3EA8 over 1), Tile::UpdateAll 0x00A04200 (0x00713D01) or the loading menu's
  // UpdateChildren 0x00A04620 (0x00713CF8), InterfaceManager::UpdateTileModels 0x00713E20 (0x00713D35). The call sites are patched lazily from
  // our own hook, on the game's thread, before the game's call runs them.
  // vr_growth_diag.cpp (07/12 html0712): DXVK's CS-thread and GPU sync counts / microseconds so far: [0] CS syncs, [1] CS us, [2] GPU syncs, [3] GPU us
  void vrDxvkSyncCounters(IDirect3DDevice9* device, uint64_t out[4]);

  namespace {
    constexpr uintptr_t OuiLmuSite1      = 0x00871AEF;
    constexpr uintptr_t OuiLmuSite2      = 0x00871C77;
    constexpr uintptr_t OuiLmu           = 0x007058E0;
    constexpr uintptr_t OuiWaitSite      = 0x00713CA4;
    constexpr uintptr_t OuiWait          = 0x008C7A70;
    constexpr uintptr_t OuiUpdateAllSite = 0x00713D01;
    constexpr uintptr_t OuiUpdateAll     = 0x00A04200;
    constexpr uintptr_t OuiChildrenSite  = 0x00713CF8;
    constexpr uintptr_t OuiChildren      = 0x00A04620;
    constexpr uintptr_t OuiModelsSite    = 0x00713D35;
    constexpr uintptr_t OuiModels        = 0x00713E20;
    constexpr uintptr_t OuiAiThreads     = 0x011C3EA8;   // the value LastMinuteUpdate compares with 1 (g_011c3ea4's int)

    bool     g_ouiWanted = true, g_ouiTried = false, g_ouiIn = false;
    uint32_t g_ouiSites = 0;
    double   g_ouiLmu = 0.0, g_ouiWait = 0.0, g_ouiTiles = 0.0, g_ouiModels = 0.0;
    uint32_t g_ouiSlowLogs = 0;
    // 07/12 (html0712; log 1946 L6721: Tile::UpdateAll 53.85 ms at the Pip-Boy's opening, the game's thread busy 81 % then, but 19-33 % at the
    // later openings of the 1310 log (no file reads): working or waiting was not told apart): inside Tile::UpdateAll this thread's own CPU
    // cycles against the clock's (busy %) and DXVK's waits there (the CS thread's sync, the GPU's), in the 'Offscreen UI slow' line
    uint64_t g_ouiTileCycles = 0, g_ouiTileTsc = 0, g_ouiTileCsUs = 0, g_ouiTileGpuUs = 0, g_ouiTileCsSyncs = 0, g_ouiTileGpuSyncs = 0;
    IDirect3DDevice9* g_ouiDevice = nullptr;
    // the window's worst call and its pieces (read by vr_stats.cpp each 5 s)
    double   g_ouiWorst = 0.0, g_ouiWorstLmu = 0.0, g_ouiWorstWait = 0.0, g_ouiWorstTiles = 0.0, g_ouiWorstModels = 0.0, g_ouiWorstDraw = 0.0;

    using OuiLmuFn      = void (__cdecl*)();
    using OuiWaitFn     = void (__thiscall*)(void* self, uint32_t a, uint32_t b);
    using OuiAllFn      = void (__cdecl*)(uint32_t flag);
    using OuiChildrenFn = void (__thiscall*)(void* self, uint32_t flag);
    using OuiModelsFn   = void (__thiscall*)(void* self);

    double ouiMsSince(std::chrono::steady_clock::time_point at) {
      return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - at).count();
    }

    void __cdecl ouiLmuHook() {
      const auto at = std::chrono::steady_clock::now();
      reinterpret_cast<OuiLmuFn>(OuiLmu)();
      if (g_ouiIn) g_ouiLmu += ouiMsSince(at);
    }

    void __fastcall ouiWaitHook(void* self, void*, uint32_t a, uint32_t b) {
      const auto at = std::chrono::steady_clock::now();
      reinterpret_cast<OuiWaitFn>(OuiWait)(self, a, b);
      if (g_ouiIn) g_ouiWait += ouiMsSince(at);
    }

    void __cdecl ouiUpdateAllHook(uint32_t flag) {
      const auto at = std::chrono::steady_clock::now();
      ULONG64 cycles0 = 0, cycles1 = 0;
      uint64_t sync0[4] = { }, sync1[4] = { };
      const bool deep = g_ouiIn && g_ouiSlowLogs < 60;

      if (deep) {
        vrDxvkSyncCounters(g_ouiDevice, sync0);
        QueryThreadCycleTime(GetCurrentThread(), &cycles0);
      }

      const uint64_t tsc0 = deep ? __rdtsc() : 0;
      reinterpret_cast<OuiAllFn>(OuiUpdateAll)(flag);

      if (deep) {
        const uint64_t tsc1 = __rdtsc();
        QueryThreadCycleTime(GetCurrentThread(), &cycles1);
        vrDxvkSyncCounters(g_ouiDevice, sync1);
        g_ouiTileCycles += cycles1 - cycles0;
        g_ouiTileTsc    += tsc1 - tsc0;
        g_ouiTileCsSyncs += sync1[0] - sync0[0];
        g_ouiTileCsUs    += sync1[1] - sync0[1];
        g_ouiTileGpuSyncs += sync1[2] - sync0[2];
        g_ouiTileGpuUs    += sync1[3] - sync0[3];
      }

      if (g_ouiIn) g_ouiTiles += ouiMsSince(at);
    }

    void __fastcall ouiChildrenHook(void* self, void*, uint32_t flag) {
      const auto at = std::chrono::steady_clock::now();
      reinterpret_cast<OuiChildrenFn>(OuiChildren)(self, flag);
      if (g_ouiIn) g_ouiTiles += ouiMsSince(at);
    }

    void __fastcall ouiModelsHook(void* self, void*) {
      const auto at = std::chrono::steady_clock::now();
      reinterpret_cast<OuiModelsFn>(OuiModels)(self);
      if (g_ouiIn) g_ouiModels += ouiMsSince(at);
    }

    void ouiInstall() {
      g_ouiTried = true;
      struct Site { uintptr_t site, target; const void* hook; const char* name; };
      const Site sites[] = {
        { OuiLmuSite1,      OuiLmu,       reinterpret_cast<const void*>(&ouiLmuHook),       "LastMinuteUpdate (1)" },
        { OuiLmuSite2,      OuiLmu,       reinterpret_cast<const void*>(&ouiLmuHook),       "LastMinuteUpdate (2)" },
        { OuiWaitSite,      OuiWait,      reinterpret_cast<const void*>(&ouiWaitHook),      "the AI threads' wait" },
        { OuiUpdateAllSite, OuiUpdateAll, reinterpret_cast<const void*>(&ouiUpdateAllHook), "Tile::UpdateAll" },
        { OuiChildrenSite,  OuiChildren,  reinterpret_cast<const void*>(&ouiChildrenHook),  "the loading menu's UpdateChildren" },
        { OuiModelsSite,    OuiModels,    reinterpret_cast<const void*>(&ouiModelsHook),    "UpdateTileModels" },
      };
      std::string missed;

      for (const Site& s : sites) {
        if (VrGameMemory::redirectCall(s.site, s.target, s.hook))
          g_ouiSites++;
        else
          missed += str::format(missed.empty() ? "" : ", ", s.name);
      }

      Logger::info(str::format("VR: Offscreen UI split: ", g_ouiSites, " of 6 call sites inside Main::UpdateOffscreenInterface / LastMinuteUpdate timed",
        missed.empty() ? std::string() : str::format(" (not where expected, another plugin's?: ", missed, ")"),
        " (d3d9.vrOffscreenUiSplit; 'VR: Stats draw' offscreen_split_*; 'VR: Offscreen UI slow:' over 20 ms, 60 lines; timing only)"));
    }

    void ouiNote(double total, uint64_t readsBefore, uint64_t bytesBefore) {
      const double lmu = g_ouiLmu, wait = g_ouiWait, tiles = g_ouiTiles, models = g_ouiModels;
      const double draw = std::max(0.0, total - lmu);

      if (total > g_ouiWorst) {
        g_ouiWorst = total;
        g_ouiWorstLmu = lmu;
        g_ouiWorstWait = wait;
        g_ouiWorstTiles = tiles;
        g_ouiWorstModels = models;
        g_ouiWorstDraw = draw;
      }

      if (total <= 20.0 || g_ouiSlowLogs >= 60)
        return;

      g_ouiSlowLogs++;
      IO_COUNTERS io = { };
      std::string reads = "?";

      if (readsBefore != ~0ull && GetProcessIoCounters(GetCurrentProcess(), &io))
        reads = str::format(io.ReadOperationCount - readsBefore, " (", (io.ReadTransferCount - bytesBefore) / 1024, " KB)");

      int32_t aiThreads = -1;

      if (VrGameMemory::readable(OuiAiThreads, sizeof(int32_t)))
        aiThreads = *reinterpret_cast<const int32_t*>(OuiAiThreads);

      auto r2 = [] (double v) { return int(v * 100.0 + 0.5) / 100.0; };
      // 07/12 html0712: Tile::UpdateAll working or waiting (this thread's cycles over the clock's) and DXVK's waits inside it
      std::string tileBusy = g_ouiTileTsc ? str::format("; in Tile::UpdateAll this thread busy ", int(double(g_ouiTileCycles) * 100.0 / double(g_ouiTileTsc) + 0.5),
        " % (the rest waited: a lock, an event, the disk), DXVK waits in it: the CS thread ", g_ouiTileCsSyncs, "x ", r2(double(g_ouiTileCsUs) / 1000.0),
        " ms, the GPU ", g_ouiTileGpuSyncs, "x ", r2(double(g_ouiTileGpuUs) / 1000.0), " ms") : std::string("; Tile::UpdateAll's busy % not measured");
      Logger::info(str::format("VR: Offscreen UI slow: Main::UpdateOffscreenInterface ", r2(total), " ms: LastMinuteUpdate ", r2(lmu), " ms (the AI threads' wait ",
        r2(wait), ", Tile::UpdateAll / children ", r2(tiles), ", tile models ", r2(models), ", its rest ", r2(std::max(0.0, lmu - wait - tiles - models)),
        "), the rendered menu's draw and the rest ", r2(draw), " ms; the process' file reads in it ", reads, "; the AI threads setting ", aiThreads,
        " (over 1 = LastMinuteUpdate waits for them)", tileBusy, "; ", g_ouiSlowLogs, " of 60 (d3d9.vrOffscreenUiSplit)"));
    }
  }


  void vrOffscreenUiSplitConfigure(bool on) {
    g_ouiWanted = on;
    Logger::info(on ? "VR: Offscreen UI split: d3d9.vrOffscreenUiSplit on (the game's UpdateOffscreenInterface timed in pieces from its first call; timing only)"
                    : "VR: Offscreen UI split: d3d9.vrOffscreenUiSplit off");
  }


  // vr_stats.cpp, once a window: the worst call of the window and its pieces (ms); zeroed
  void vrOffscreenUiSplitTake(double& worst, double& lmu, double& wait, double& tiles, double& models, double& draw, uint32_t& sites) {
    worst = g_ouiWorst; lmu = g_ouiWorstLmu; wait = g_ouiWorstWait; tiles = g_ouiWorstTiles; models = g_ouiWorstModels; draw = g_ouiWorstDraw;
    sites = g_ouiSites;
    g_ouiWorst = g_ouiWorstLmu = g_ouiWorstWait = g_ouiWorstTiles = g_ouiWorstModels = g_ouiWorstDraw = 0.0;
  }


  void __cdecl VrConsoleScreen::offscreenHook() {
    // 06/12 round 18 (perf-0512): the game's call and our work around it timed apart ('VR: Stats draw' offscreen_ui_ms / offscreen_ours_ms)
    const auto t0 = std::chrono::steady_clock::now();

    if (g_ouiWanted && !g_ouiTried)
      ouiInstall();
    // 25/10: the rendered menu's image (the Pip-Boy's) is handed over as it is drawn, for BT's console
    IDirect3DDevice9* device = g_screen ? g_screen->m_device : nullptr;
    // 13/11: the open Pip-Boy's image effect as the closed glass's (d3d9.vrPipBoyOpenScreenMatchGlass)
    vrPipBoyAlwaysOnBeforeMenuDraw();
    VrMenuCapture::begin(device);
    // 07/12 (perf0712b): the pieces of this call (d3d9.vrOffscreenUiSplit)
    g_ouiLmu = g_ouiWait = g_ouiTiles = g_ouiModels = 0.0;
    g_ouiTileCycles = g_ouiTileTsc = g_ouiTileCsUs = g_ouiTileGpuUs = g_ouiTileCsSyncs = g_ouiTileGpuSyncs = 0;
    g_ouiDevice = device;
    g_ouiIn = g_ouiSites > 0;
    uint64_t ouiReads = ~0ull, ouiBytes = 0;
    IO_COUNTERS ouiIo = { };

    if (g_ouiIn && g_ouiSlowLogs < 60 && GetProcessIoCounters(GetCurrentProcess(), &ouiIo)) {
      ouiReads = ouiIo.ReadOperationCount;
      ouiBytes = ouiIo.ReadTransferCount;
    }

    const auto t1 = std::chrono::steady_clock::now();
    // 07/12 (painel0712c): the textures the game makes in this call logged with their files (d3d9_device.cpp CreateTexture)
    g_vrProbeInOffscreenUi = true;
    game<OffscreenFn>(VrGame::UpdateOffscreenInterface)();
    g_vrProbeInOffscreenUi = false;
    const auto t2 = std::chrono::steady_clock::now();

    if (g_ouiIn) {
      g_ouiIn = false;
      ouiNote(std::chrono::duration<double, std::milli>(t2 - t1).count(), ouiReads, ouiBytes);
    }

    VrMenuCapture::end(device);

    if (g_screen)
      g_screen->renderScreen();

    // 12/11 (test): the closed Pip-Boy's glass drawn from the game's hidden menu (off by default)
    vrPipBoyAlwaysOnOffscreen(g_screen && g_screen->m_shown);
    const auto t3 = std::chrono::steady_clock::now();
    vrOffscreenUiNote(std::chrono::duration<double, std::milli>(t2 - t1).count(),
      std::chrono::duration<double, std::milli>((t1 - t0) + (t3 - t2)).count());
  }


  bool VrConsoleScreen::storeXml() {
    // Tile::ReadFile frees the text it reads, so it is stored again for
    // each read and taken out of the game's cache right after
    std::string xml = buildXml();

    if (uioLoaded()) {
      std::wstring path = vrModuleDirectory() + L"\\Data\\Menus\\fnvvr_console.xml";
      CreateDirectoryW((vrModuleDirectory() + L"\\Data\\Menus").c_str(), nullptr);
      FILE* file = _wfopen(path.c_str(), L"wb");

      if (!file) {
        Logger::warn("VR: Console: its menu file could not be written for User Interface Organizer; the console is not shown");
        return false;
      }

      bool written = std::fwrite(xml.data(), 1, xml.size(), file) == xml.size();
      std::fclose(file);

      static bool logged = false;

      if (!logged) {
        logged = true;
        Logger::info("VR: Console: User Interface Organizer is loaded, its menu is read from Data\\Menus\\fnvvr_console.xml");
      }

      return written;
    }

    void* storage = game<CompressXmlFn>(VrGame::CompressAndStoreXml)(XmlName, xml.c_str());

    if (!storage)
      return false;

    game<CacheSetAtFn>(VrGame::XmlCacheSetAt)(reinterpret_cast<void*>(VrGame::XmlCache), XmlName, storage);
    return true;
  }


  bool VrConsoleScreen::createTiles() {
    void* parent = field<void*>(interfaceManager(), VrGame::InterfaceMenusRoot);

    if (!parent || !storeXml())
      return false;

    m_root = game<ReadFileFn>(VrGame::TileReadFile)(parent, uioLoaded() ? XmlPath : XmlName);

    if (!uioLoaded())
      game<CacheRemoveAtFn>(VrGame::XmlCacheRemoveAt)(reinterpret_cast<void*>(VrGame::XmlCache), XmlName);

    if (!m_root)
      return false;

    // Hidden from the interface: only the terminal's own render shows it
    setFloat(m_root, VrGame::TileTraitVisible, 0.0f);

    auto child = [this] (const std::string& name) {
      return game<ChildByNameFn>(VrGame::TileGetChildByName)(m_root, name.c_str());
    };

    m_header[0] = child("fnvvr_console_header1");
    m_header[1] = child("fnvvr_console_header2");
    m_command   = child("fnvvr_console_command");
    m_cursor    = child("fnvvr_console_cursor");

    bool found = m_header[0] && m_header[1] && m_command && m_cursor
      && field<void*>(m_root, VrGame::TileNode);

    for (uint32_t i = 0; i < m_output.size(); i++) {
      m_output[i] = child(outputName(i));
      found = found && m_output[i];
    }

    return found;
  }


  void VrConsoleScreen::destroyTiles() {
    if (m_root)
      method<DestroyFn>(m_root, 0)(m_root, 1);

    m_root      = nullptr;
    m_header[0] = nullptr;
    m_header[1] = nullptr;
    m_command   = nullptr;
    m_cursor    = nullptr;
    m_output.fill(nullptr);
  }


  bool VrConsoleScreen::openMenu(float width) {
    if (!m_menu) {
      void* memory = game<HeapFn>(VrGame::HeapAllocate)(VrGame::TerminalSize);

      if (!memory)
        return false;

      game<MethodFn>(VrGame::TerminalConstruct)(memory);
      m_menu = static_cast<uint8_t*>(memory);
    }

    game<AssignFn>(VrGame::NiPointerAssign)(m_menu + VrGame::TerminalMenuRoot,
      field<void*>(m_root, VrGame::TileNode));

    if (!field<bool>(m_menu, VrGame::TerminalInitialized))
      method<MethodFn>(m_menu, VrGame::TerminalInitialize)(m_menu);

    void* camera = field<void*>(m_menu, VrGame::TerminalCamera);
    void* model  = field<void*>(m_menu, VrGame::TerminalModel);

    if (!field<bool>(m_menu, VrGame::TerminalInitialized) || !camera || !model
     || !field<void*>(m_menu, VrGame::TerminalScreen)) {
      game<AssignFn>(VrGame::NiPointerAssign)(m_menu + VrGame::TerminalMenuRoot, nullptr);
      return false;
    }

    // The menu tile's Menu is read while opening, and this tile tree has
    // none: the tile is only given for the screen's effects
    method<MethodFn>(m_menu, VrGame::TerminalOnMenuOpen)(m_menu);
    field<void*>(m_menu, VrGame::TerminalMenuTile) = m_root;

    m_camera.attach(camera);

    if (m_unitsPerMetre <= 0.0f) {
      // The game's view of the model: its camera at the origin looking
      // along +X, the model in front of it, the frustum's right edge a
      // tangent. The width of that view at the model is `width` metres.
      std::memcpy(&m_target, static_cast<uint8_t*>(model) + VrGame::ObjectWorldTranslation, sizeof(m_target));
      float right = field<float>(camera, VrGame::CameraFrustum + sizeof(float));
      float view  = 2.0f * m_target.x * right;

      if (view <= 0.0f || width <= 0.0f) {
        method<MethodFn>(m_menu, VrGame::TerminalOnMenuClose)(m_menu);
        field<void*>(m_menu, VrGame::TerminalMenuTile) = nullptr;
        game<AssignFn>(VrGame::NiPointerAssign)(m_menu + VrGame::TerminalMenuRoot, nullptr);
        return false;
      }

      m_unitsPerMetre = view / width;

      Logger::info(str::format("VR: Console terminal: model at (", m_target.x, ", ", m_target.y, ", ",
        m_target.z, "), view ", view, " units wide, ", m_unitsPerMetre, " units per metre"));
    }

    m_camera.setDepthRange(NearPlane * m_unitsPerMetre, FarPlane * m_unitsPerMetre);
    return true;
  }


  void VrConsoleScreen::setHeader() {
    void* area = game<ChildByNameFn>(VrGame::TileGetChildByName)(m_root, "fnvvr_console_area");
    float areaWidth = area ? game<GetFloatFn>(VrGame::TileGetFloat)(area, VrGame::TileTraitWidth) : 0.0f;

    const uintptr_t settings[2] = { VrGame::ComputersHeader1, VrGame::ComputersHeader2 };

    for (uint32_t i = 0; i < 2; i++) {
      const char* text = settingText(settings[i]);
      std::string line = text ? text : "";

      setString(m_header[i], line);

      // Centred as the game centres it, on its characters' fixed width
      setFloat(m_header[i], VrGame::TileTraitX,
        std::max(0.5f * (areaWidth - float(CharWidth * line.size())), 0.0f));
    }
  }


  void VrConsoleScreen::renderScreen() {
    if (!m_shown)
      return;

    uint8_t* manager = interfaceManager();
    void*    renderer  = *reinterpret_cast<void* const*>(VrGame::Renderer);

    if (!manager || !renderer)
      return;

    // The screen's light, pulse and rolling scan line only move while the
    // game believes a rendered menu is open
    uint8_t& inRenderedMenu = field<uint8_t>(manager, VrGame::InterfaceInRenderedMenu);
    uint8_t  previous = inRenderedMenu;
    inRenderedMenu = 1;
    method<IdleFn>(m_menu, VrGame::TerminalOnIdle)(m_menu);
    inRenderedMenu = previous;

    // Borrowed as the game borrows its interface texture for its own
    // terminals, but kept until the console is hidden: the game gives its
    // own back after each eye, and the right eye does not render it again
    if (!m_texture) {
      void* textures = game<TextureManagerFn>(VrGame::GetTextureManager)();
      void* borrowed = textures ? game<BorrowFn>(VrGame::BorrowRenderedTexture)(textures, renderer,
        VrGame::InterfaceFxTextureType, 0, 0, 0) : nullptr;

      if (borrowed)
        game<AssignFn>(VrGame::NiPointerAssign)(&m_texture, borrowed);
    }

    if (m_texture)
      method<DrawFn>(m_menu, VrGame::TerminalDraw)(m_menu, m_texture, 1, nullptr);
  }


  void VrConsoleScreen::hideDebugText() {
    uint8_t* manager = interfaceManager();
    uint8_t* root = manager ? field<uint8_t*>(manager, VrGame::InterfaceDebugTextRoot) : nullptr;

    if (!root)
      return;

    // FORenderedMenu::Render shows the node again after its pass when the
    // game's debug text is on, so it is hidden again in each eye
    auto& flags = field<uint32_t>(root, VrGame::ObjectFlags);

    if (!m_debugTextCulled) {
      m_debugTextWasCulled = (flags & VrGame::ObjectFlagAppCulled) != 0;
      m_debugTextCulled = true;
    }

    flags |= VrGame::ObjectFlagAppCulled;
  }


  void VrConsoleScreen::restoreDebugText() {
    uint8_t* manager = interfaceManager();
    uint8_t* root = manager ? field<uint8_t*>(manager, VrGame::InterfaceDebugTextRoot) : nullptr;

    if (root && m_debugTextCulled && !m_debugTextWasCulled)
      field<uint32_t>(root, VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;

    m_debugTextCulled = false;
  }


  void VrConsoleScreen::releaseTexture() {
    if (!m_texture)
      return;

    void* textures = game<TextureManagerFn>(VrGame::GetTextureManager)();

    if (textures)
      game<ReturnFn>(VrGame::ReturnRenderedTexture)(textures, m_texture);

    game<AssignFn>(VrGame::NiPointerAssign)(&m_texture, nullptr);
  }

}
