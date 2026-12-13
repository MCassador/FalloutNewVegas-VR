// 02/12 (user: New Vegas Drivables' F10 menu only on the PC's window): another module's late 2D menu on a panel of ours, used with the
// lasers. See vr_foreign_menu.h and fnv-re\drivables-menu-vr.md. Nothing of the mod's code is used: only what it draws through our
// device and what it reads from the game's input object (interoperation).

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"
#include "../../util/com/com_pointer.h"

#include "vr_action_filter.h"
#include "vr_d3d9_bridge.h"
#include "vr_foreign_menu.h"
#include "vr_game_addresses.h"
#include "vr_math.h"

namespace dxvk {

  bool g_vrForeignWatch = false;

  namespace {

    using Clock = std::chrono::steady_clock;

    // 02/12 (abandoned feature, keys False): off until vrForeignMenuConfigure says otherwise (the entry points can run before it)
    bool  g_panelOn  = false;
    bool  g_inputOn  = false;
    float g_distance = 1.2f;
    float g_width    = 1.6f;

    // 07/12 (f10fg0712): the panel shown, and when it was hidden (steady clock ns), for the fill thread's frame gen (vrForeignMenuPanelUp)
    std::atomic<bool>    g_upForFg { false };
    std::atomic<int64_t> g_hiddenAtForFg { 0 };

    // The game's DirectInput state in OSInputGlobals (fnv-decomp playercharacter.cpp: +0x18F8 now, +0x19F8 before; the
    // mouse in vr_game_addresses.h); DIK codes
    constexpr uintptr_t InputKeys   = 0x18F8;
    constexpr uint8_t   KeyDown     = 0x80;
    constexpr uint32_t  DikEscape   = 0x01;
    constexpr uint32_t  DikReturn   = 0x1C;
    // New Vegas Drivables 1.0.1 (NewVegasDrivables.dll, its PE header's time stamp and size): ConfigMenu's statics, RVAs from
    // its PDB (s_open, s_choiceOpen; the cursor s_mouseX / s_mouseY, floats in the pixels of its screen). Read, never written
    constexpr uint32_t  DrvTimeStamp  = 0x6B10675D;
    constexpr uint32_t  DrvImageSize  = 0x00CA9000;
    constexpr uintptr_t DrvOpen       = 0x009BF2DC;
    constexpr uintptr_t DrvChoiceOpen = 0x009BF2D9;
    constexpr uintptr_t DrvMouseX     = 0x00649E38;
    constexpr uintptr_t DrvMouseY     = 0x00649DC4;
    // Its cursor moves 1.25 pixels per mouse count (UpdateInput, the constant 0x3FA00000)
    constexpr float     DrvMouseScale = 1.25f;
    // 04/12 (user: the cars' pictures missing on the panel): Showroom::s_view (4 floats, the GARAGE preview's box in the pixels of
    // its screen: left, top, right, bottom, written by Showroom::Draw and made the camera's port by Showroom::RenderCallback) and
    // Showroom::s_drawSerial (+1 each Showroom::Draw), RVAs from its PDB. Read for the log only
    constexpr uintptr_t DrvShowView   = 0x00AECD18;
    constexpr uintptr_t DrvShowSerial = 0x00AECCBC;
    // 04/12 (user: vehicles missing from the F10 GARAGE): what the GARAGE lists, read for the log only. Drivables::s_cfgGlobal
    // (Config; +0x1B4 bWorldVehicleSpawning, +0x1B5 bSpawnDebug, as GarageAccess::Debug and VehicleDelivery::DebugRefusal read
    // them), ConfigMenu::s_vehicleRows (std::vector<VehicleRow>, begin / end; BuildVehicleRows keeps only the rows the garage
    // lists) and ConfigMenu::s_garageScroll. A VehicleRow is 0x2C74 bytes: GarageAccess::View at +0x08 (listed, enabled, known,
    // action[24] at +0x0B, status or refusal[160] at +0x23), +0xC3 the settings row, the name[64] at +0x2BBC, the class[24] at +0x2C5C
    constexpr uintptr_t DrvCfgGlobal     = 0x008C6378;
    constexpr uintptr_t DrvCfgWorldSpawn = 0x1B4;
    constexpr uintptr_t DrvCfgSpawnDebug = 0x1B5;
    constexpr uintptr_t DrvVehicleRows   = 0x00A1BDB0;
    constexpr uintptr_t DrvGarageScroll  = 0x00A1A688;
    constexpr uintptr_t DrvRowSize       = 0x2C74;
    constexpr uintptr_t DrvRowListed     = 0x08;
    constexpr uintptr_t DrvRowEnabled    = 0x09;
    constexpr uintptr_t DrvRowAction     = 0x0B;
    constexpr uintptr_t DrvRowStatus     = 0x23;
    constexpr uintptr_t DrvRowSettings   = 0xC3;
    constexpr uintptr_t DrvRowName       = 0x2BBC;
    constexpr uintptr_t DrvRowClass      = 0x2C5C;
    // At most this many GARAGE lists in the log a session
    constexpr uint32_t  GarageLists      = 6;
    // 05/12 (the Y + right click chord, d3d9.vrDrivablesMenuChord): ConfigMenu::s_toggleKey (an int, the DirectInput code of its menu key
    // from [Interface] iKeyConfigMenu; UpdateInput, RVA 0x14e390, opens / closes the menu on that key's press read at OSInputGlobals
    // +0x18F8 + it, its s_toggleDown the previous state), and how many polls our press of it lasts
    constexpr uintptr_t DrvToggleKey     = 0x00649CE0;
    constexpr uint32_t  TogglePolls      = 3;
    // Another build: a menu is a rectangle this share of the screen each way with this many vertices
    constexpr float     GuessShare    = 0.30f;
    constexpr uint32_t  GuessVertices = 1200;
    // Frames without the menu before the panel goes (the mod skips none, but a load or a frame without eyes may)
    constexpr uint32_t  CloseFrames   = 3;

    struct Range {
      uintptr_t base = 0, end = 0;
      bool has(uintptr_t at) const { return at >= base && at < end; }
    };

    Range moduleRange(HMODULE module) {
      Range r;

      if (!module)
        return r;

      auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
      auto* nt  = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(module) + dos->e_lfanew);
      r.base = reinterpret_cast<uintptr_t>(module);
      r.end  = r.base + nt->OptionalHeader.SizeOfImage;
      return r;
    }

    std::string moduleName(HMODULE module) {
      char path[MAX_PATH] = { };

      if (!module || !GetModuleFileNameA(module, path, MAX_PATH))
        return "no module";

      const char* file = std::strrchr(path, '\\');
      return file ? file + 1 : path;
    }

    bool  g_rangesKnown = false;
    Range g_own, g_game;

    // The last foreign module that drew (its range, its name), and New Vegas Drivables 1.0.1 if it is that one
    Range       g_foreign;
    std::string g_foreignName;
    uintptr_t   g_drv = 0;
    bool        g_drvChecked = false;

    void knowRanges() {
      if (g_rangesKnown)
        return;

      g_rangesKnown = true;
      HMODULE own = nullptr;
      GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCSTR>(&vrForeignMenuDrawUP), &own);
      g_own  = moduleRange(own);
      g_game = moduleRange(GetModuleHandleA(nullptr));
    }

    void checkDrivables() {
      if (g_drvChecked)
        return;

      g_drvChecked = true;
      HMODULE module = GetModuleHandleA("NewVegasDrivables.dll");

      if (!module) {
        Logger::info("VR: Foreign menu: NewVegasDrivables.dll not loaded: whether a menu is open is guessed from its size");
        return;
      }

      auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(module);
      auto* nt  = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(module) + dos->e_lfanew);

      if (nt->FileHeader.TimeDateStamp == DrvTimeStamp && nt->OptionalHeader.SizeOfImage == DrvImageSize) {
        g_drv = reinterpret_cast<uintptr_t>(module);
        Logger::info(str::format("VR: Foreign menu: New Vegas Drivables 1.0.1 recognised at 0x", std::hex, g_drv, std::dec,
          ": its menu's open flags and cursor are read (s_open, s_choiceOpen, s_mouseX/Y)"));
      } else {
        Logger::info(str::format("VR: Foreign menu: NewVegasDrivables.dll is not the 1.0.1 build known (time stamp 0x", std::hex,
          nt->FileHeader.TimeDateStamp, ", size 0x", nt->OptionalHeader.SizeOfImage, std::dec,
          "): whether its menu is open is guessed from its size, its cursor is homed to the corner"));
      }
    }

    // 0 closed, 1 the menu (s_open), 2 a choice (s_choiceOpen), -1 not known (another build)
    int drivablesOpen() {
      if (!g_drv)
        return -1;

      if (*reinterpret_cast<const volatile uint8_t*>(g_drv + DrvOpen))
        return 1;

      if (*reinterpret_cast<const volatile uint8_t*>(g_drv + DrvChoiceOpen))
        return 2;

      return 0;
    }

    bool drivablesCursor(float& x, float& y) {
      if (!g_drv)
        return false;

      x = *reinterpret_cast<const volatile float*>(g_drv + DrvMouseX);
      y = *reinterpret_cast<const volatile float*>(g_drv + DrvMouseY);
      return std::isfinite(x) && std::isfinite(y);
    }

    // ---- 04/12: the GARAGE's rows in the log (read only) ----

    uintptr_t g_garageBegin = 0, g_garageEnd = 0;
    uint32_t  g_garageLists = 0;
    int32_t   g_garageScrollWas = -1;

    // Every byte of [at, at + size) committed and readable
    bool readable(uintptr_t at, size_t size) {
      uintptr_t end = at + size;

      if (!at || end < at)
        return false;

      while (at < end) {
        MEMORY_BASIC_INFORMATION info = { };

        if (!VirtualQuery(reinterpret_cast<LPCVOID>(at), &info, sizeof(info)) || info.State != MEM_COMMIT
         || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD))
         || !(info.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
          return false;

        at = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
      }

      return true;
    }

    std::string fixedText(uintptr_t at, size_t size) {
      std::string s(reinterpret_cast<const char*>(at), size);
      s.resize(std::strlen(s.c_str()));

      for (char& ch : s) {
        if (uint8_t(ch) < 0x20 || uint8_t(ch) > 0x7E)
          ch = '?';
      }

      return s;
    }

    // The rows' vector moved or changed size (BuildVehicleRows ran): list it again, a few times a session
    void logGarage(const char* why, bool force) {
      if (!g_drv)
        return;

      uintptr_t begin = *reinterpret_cast<const volatile uintptr_t*>(g_drv + DrvVehicleRows);
      uintptr_t end   = *reinterpret_cast<const volatile uintptr_t*>(g_drv + DrvVehicleRows + 4);

      if (!force && begin == g_garageBegin && end == g_garageEnd)
        return;

      g_garageBegin = begin;
      g_garageEnd   = end;

      if (g_garageLists >= GarageLists)
        return;

      g_garageLists++;

      uint8_t worldSpawn = *reinterpret_cast<const volatile uint8_t*>(g_drv + DrvCfgGlobal + DrvCfgWorldSpawn);
      uint8_t spawnDebug = *reinterpret_cast<const volatile uint8_t*>(g_drv + DrvCfgGlobal + DrvCfgSpawnDebug);

      if (!begin || end < begin || (end - begin) % DrvRowSize || (end - begin) / DrvRowSize > 1024 || !readable(begin, end - begin)) {
        Logger::warn(str::format("VR: Foreign menu: GARAGE (", why, "): the rows could not be read (0x", std::hex, begin, " - 0x", end, std::dec,
          "); bSpawnDebug ", uint32_t(spawnDebug), ", bWorldVehicleSpawning ", uint32_t(worldSpawn)));
        return;
      }

      uint32_t count = uint32_t((end - begin) / DrvRowSize);
      uint32_t listed = 0, enabled = 0;

      for (uint32_t i = 0; i < count; i++) {
        uintptr_t row = begin + i * DrvRowSize;

        if (*reinterpret_cast<const uint8_t*>(row + DrvRowSettings))
          continue;

        listed++;
        enabled += *reinterpret_cast<const uint8_t*>(row + DrvRowEnabled) ? 1 : 0;
      }

      Logger::info(str::format("VR: Foreign menu: GARAGE (", why, ", list ", g_garageLists, " of ", GarageLists, "): ", listed,
        " rides listed, ", enabled, " with the action available; bSpawnDebug ", uint32_t(spawnDebug), ", bWorldVehicleSpawning ", uint32_t(worldSpawn),
        " (the mod's config as loaded); the garage scroll ", *reinterpret_cast<const volatile int32_t*>(g_drv + DrvGarageScroll)));

      for (uint32_t i = 0; i < count; i++) {
        uintptr_t row = begin + i * DrvRowSize;

        if (*reinterpret_cast<const uint8_t*>(row + DrvRowSettings))
          continue;

        Logger::info(str::format("VR: Foreign menu: GARAGE row ", i, ": ", fixedText(row + DrvRowName, 64), " [", fixedText(row + DrvRowClass, 24),
          "] ", fixedText(row + DrvRowAction, 24), *reinterpret_cast<const uint8_t*>(row + DrvRowEnabled) ? " (available)" : " (refused)",
          " - ", fixedText(row + DrvRowStatus, 160), *reinterpret_cast<const uint8_t*>(row + DrvRowListed) ? "" : " [not listed]"));
      }
    }

    // ---- What the late draws gave, per eye and for the frame ----

    struct Capture {
      uint32_t draws = 0, vertices = 0, pretransformed = 0, scissored = 0;
      bool     hasBox = false;
      float    l = 0.0f, t = 0.0f, r = 0.0f, b = 0.0f;   // the vertices' box within the scissor rects
      bool     hasScissor = false;
      RECT     scissor = { };                            // the union of the scissor rects
      uint32_t screenW = 0, screenH = 0;                 // the viewport of the first draw (the mod's screen)
      int32_t  screenX = 0, screenY = 0;
      uint32_t eye = 2;
      uintptr_t caller = 0;
      // 04/12: the 3D drawn in the window (DrawPrimitive / DrawIndexedPrimitive): copied (after a foreign UP draw, viewport
      // smaller than the target, not ours), ours, full-target, before any foreign UP draw; the copied box; where
      uint32_t  sceneDraws = 0, sceneOwn = 0, sceneFull = 0, sceneEarly = 0, sceneCopies = 0, sceneFailed = 0;
      bool      hasScene = false;
      RECT      scene = { };
      uintptr_t sceneCaller = 0;
      uint32_t  sceneTargetW = 0, sceneTargetH = 0;
      D3DFORMAT sceneFormat = D3DFMT_UNKNOWN;
    };

    uint32_t g_eye = 2;
    Capture  g_eyeCapture;
    Capture  g_frameCapture;
    bool     g_cleared = false;

    Com<IDirect3DTexture9> g_capture;
    uint32_t g_captureW = 0, g_captureH = 0;
    bool     g_captureFailed = false;

    // ---- 04/12 (user: the cars' pictures missing on the panel): the 3D drawn in the window ----

    IDirect3DDevice9*      g_device = nullptr;
    bool                   g_scenePending = false;   // 3D drawn since the last copy
    RECT                   g_sceneRect = { };        // its viewports' box since then
    Com<IDirect3DSurface9> g_sceneTarget;            // the target it was drawn on

    // The late draws listed one by one for one eye (the panel opening, the 3D coming or going), a few times a session
    bool     g_dumpArmed = false;
    const char* g_dumpWhy = "";
    bool     g_dumping = false;
    uint32_t g_dumpLines = 0, g_dumpIndex = 0, g_dumps = 0;
    constexpr uint32_t DumpLinesMax = 160;
    constexpr uint32_t DumpsMax     = 8;
    bool     g_sceneWas = false;
    Clock::time_point g_sceneSaidAt;

    // ---- The panel ----

    Com<IDirect3DTexture9> g_panel;
    uint32_t g_panelW = 0, g_panelH = 0;
    bool     g_shown = false;
    VrPose   g_pose;
    float    g_panelWidth = 0.0f;      // m
    RECT     g_rect = { };             // shown, in the capture's pixels (grows while open)
    uint32_t g_screenW = 0, g_screenH = 0;
    int32_t  g_screenX = 0, g_screenY = 0;
    uint32_t g_missed = 0;
    uint32_t g_shownFrames = 0;
    Clock::time_point g_shownAt;

    // Late draws without the menu open (overlays), counted for a line every 30 s
    uint32_t g_overlayFrames = 0;
    Capture  g_overlayLast;
    Clock::time_point g_overlaySaidAt = Clock::now();

    // ---- The input handed to the poll ----

    struct PollRequest {
      bool     active = false;
      bool     hasTarget = false;
      float    x = 0.0f, y = 0.0f;       // where the cursor goes, in the mod's screen
      bool     button = false;
      int32_t  wheel = 0;
      uint32_t key = 0;
      uint32_t keyPolls = 0;
      bool     home = false;
      float    estX = 0.0f, estY = 0.0f; // the mod's cursor as we moved it (another build)
      uint32_t w = 0, h = 0;
    };

    PollRequest g_poll;
    bool     g_pollSeen = false;
    bool     g_pollWarned = false;

    // ---- 05/12: the mod's menu key, pressed by the chord or by the vehicle menu ----

    bool     g_chordOn = true;
    bool     g_chordYWas = false, g_chordClickWas = false, g_chordTaking = false;
    // 05/12 b (user: "the shortcut does NOT work"; no line at all in 4 sessions): when each went down (s since the clock's start, < 0 never),
    // how many attempts were said (with both grips held the MARK, vr_stereo_renderer updateMarkChord, decides: vrForeignMenuChordGrips)
    float    g_chordYAt = -1.0f, g_chordClickAt = -1.0f;
    uint32_t g_chordAttempts = 0;
    // The second press within this of the first: Y first (Y alone does nothing before its release or its 0.6 s pause hold), the click first
    // (its own deed, bullet time / boost / horn, has already run on its press)
    constexpr float ChordYFirstWindow     = 0.55f;
    constexpr float ChordClickFirstWindow = 0.30f;
    constexpr uint32_t ChordAttemptLines  = 60;
    std::atomic<uint32_t> g_toggleKey { 0 };
    std::atomic<uint32_t> g_togglePolls { 0 };
    bool     g_toggleCheck = false;
    int      g_toggleWasOpen = -1;
    std::string g_toggleFrom;
    Clock::time_point g_toggleAt;

    // ---- The lasers ----

    bool     g_laser[VrHandCount] = { };
    bool     g_triggerWas[VrHandCount] = { true, true };
    bool     g_aWas = true, g_bWas = true;
    uint32_t g_hand = uint32_t(VrHand::Right);
    uint32_t g_eat = 0;
    float    g_wheelWait = 0.0f;
    bool     g_onPanelWas = false;
    bool     g_buttonWas = false;
    uint32_t g_clicks = 0, g_keys = 0;
    Clock::time_point g_laserSaidAt;
    Clock::time_point g_frameAt = Clock::now();
    Clock::time_point g_homeAt;

    uint32_t vertexCountOf(D3DPRIMITIVETYPE type, UINT count) {
      switch (type) {
        case D3DPT_POINTLIST:     return count;
        case D3DPT_LINELIST:      return count * 2;
        case D3DPT_LINESTRIP:     return count + 1;
        case D3DPT_TRIANGLELIST:  return count * 3;
        case D3DPT_TRIANGLESTRIP: return count + 2;
        case D3DPT_TRIANGLEFAN:   return count + 2;
        default:                  return 0;
      }
    }

    std::string rectText(float l, float t, float r, float b) {
      return str::format(int(l), ",", int(t), " - ", int(r), ",", int(b), " (", int(r - l), "x", int(b - t), ")");
    }

    std::string rectText(const RECT& rc) {
      return rectText(float(rc.left), float(rc.top), float(rc.right), float(rc.bottom));
    }

    bool ensureCapture(IDirect3DDevice9* device, uint32_t w, uint32_t h) {
      if (g_capture != nullptr && g_captureW == w && g_captureH == h)
        return true;

      if (g_captureFailed)
        return false;

      g_capture = nullptr;

      if (FAILED(device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_capture, nullptr))) {
        Logger::err(str::format("VR: Foreign menu: the ", w, "x", h, " texture the late draws are copied into could not be made: not shown"));
        g_capture = nullptr;
        g_captureFailed = true;
        return false;
      }

      g_captureW = w;
      g_captureH = h;
      Logger::info(str::format("VR: Foreign menu: a ", w, "x", h, " texture made for the late draws"));
      return true;
    }


    // 04/12: the capture emptied once per eye, by the first draw again or the first 3D copy, whichever comes first
    void clearCaptureOnce(IDirect3DDevice9* device) {
      if (g_cleared || g_capture == nullptr)
        return;

      Com<IDirect3DSurface9> ours;

      if (SUCCEEDED(g_capture->GetSurfaceLevel(0, &ours)))
        device->ColorFill(ours.ptr(), nullptr, D3DCOLOR_ARGB(0, 0, 0, 0));

      g_cleared = true;
    }


    // 04/12: "module+0xoffset" of a return address
    std::string callerText(uintptr_t at) {
      HMODULE module = nullptr;
      GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCSTR>(at), &module);

      if (!module)
        return str::format("0x", std::hex, at, std::dec);

      return str::format(moduleName(module), "+0x", std::hex, at - reinterpret_cast<uintptr_t>(module), std::dec);
    }


    // 04/12: the texture on a stage: pointer, size, format, whether it is a render target
    std::string textureText(IDirect3DDevice9* device, DWORD stage) {
      Com<IDirect3DBaseTexture9> base;

      if (FAILED(device->GetTexture(stage, &base)) || base == nullptr)
        return "none";

      if (base->GetType() != D3DRTYPE_TEXTURE)
        return str::format("0x", std::hex, uintptr_t(base.ptr()), std::dec, " (type ", uint32_t(base->GetType()), ")");

      D3DSURFACE_DESC desc = { };
      static_cast<IDirect3DTexture9*>(base.ptr())->GetLevelDesc(0, &desc);
      return str::format("0x", std::hex, uintptr_t(base.ptr()), std::dec, " ", desc.Width, "x", desc.Height, " format ", uint32_t(desc.Format),
        (desc.Usage & D3DUSAGE_RENDERTARGET) ? " RENDER TARGET" : "", " pool ", uint32_t(desc.Pool));
    }


    // 04/12: one late draw in the log (while a list is being made)
    void dumpDraw(IDirect3DDevice9* device, const char* kind, uintptr_t at, D3DPRIMITIVETYPE type, uint32_t vertices, UINT stride,
                  const char* fate) {
      if (!g_dumping)
        return;

      g_dumpIndex++;

      if (g_dumpLines >= DumpLinesMax)
        return;

      g_dumpLines++;
      DWORD fvf = 0, scissorOn = FALSE;
      device->GetFVF(&fvf);
      device->GetRenderState(D3DRS_SCISSORTESTENABLE, &scissorOn);
      RECT scissor = { };
      device->GetScissorRect(&scissor);
      D3DVIEWPORT9 viewport = { };
      device->GetViewport(&viewport);
      Com<IDirect3DVertexDeclaration9> decl;
      device->GetVertexDeclaration(&decl);
      Com<IDirect3DVertexShader9> vs;
      device->GetVertexShader(&vs);
      Com<IDirect3DPixelShader9> ps;
      device->GetPixelShader(&ps);
      Com<IDirect3DSurface9> target;
      device->GetRenderTarget(0, &target);
      D3DSURFACE_DESC targetDesc = { };

      if (target != nullptr)
        target->GetDesc(&targetDesc);

      Logger::info(str::format("VR: Foreign menu: draw #", g_dumpIndex, " eye ", g_eye, " ", kind, " by ", callerText(at), " (", fate, "): type ",
        uint32_t(type), ", ", vertices, " vertices, stride ", stride, ", fvf 0x", std::hex, fvf, ", decl 0x", uintptr_t(decl.ptr()),
        ", vs 0x", uintptr_t(vs.ptr()), ", ps 0x", uintptr_t(ps.ptr()), std::dec, ", texture0 ", textureText(device, 0), ", scissor ",
        scissorOn ? rectText(scissor) : std::string("off"), ", viewport ", viewport.X, ",", viewport.Y, " ", viewport.Width, "x", viewport.Height,
        ", target 0x", std::hex, uintptr_t(target.ptr()), std::dec, " ", targetDesc.Width, "x", targetDesc.Height, " format ", uint32_t(targetDesc.Format)));
    }


    // 04/12: the 3D drawn since the last copy, copied from its target into the capture at the same pixels (StretchRect: from the
    // X8R8G8B8 back buffer into our A8R8G8B8 texture DXVK blits through the source's view, whose alpha reads 1 = opaque)
    void flushScene(Capture& c) {
      if (!g_scenePending)
        return;

      g_scenePending = false;
      Com<IDirect3DSurface9> from = g_sceneTarget;
      g_sceneTarget = nullptr;
      IDirect3DDevice9* device = g_device;

      if (!device || from == nullptr)
        return;

      D3DSURFACE_DESC desc = { };
      from->GetDesc(&desc);
      RECT rc = g_sceneRect;
      rc.left   = std::max<LONG>(rc.left, 0);
      rc.top    = std::max<LONG>(rc.top, 0);
      rc.right  = std::min<LONG>(rc.right, LONG(desc.Width));
      rc.bottom = std::min<LONG>(rc.bottom, LONG(desc.Height));
      Com<IDirect3DSurface9> ours;

      if (rc.right <= rc.left || rc.bottom <= rc.top || !ensureCapture(device, desc.Width, desc.Height)
       || FAILED(g_capture->GetSurfaceLevel(0, &ours))) {
        c.sceneFailed++;
        return;
      }

      clearCaptureOnce(device);

      if (FAILED(device->StretchRect(from.ptr(), &rc, ours.ptr(), &rc, D3DTEXF_NONE))) {
        c.sceneFailed++;
        return;
      }

      c.sceneCopies++;

      // The panel's rectangle takes it in too
      if (!c.hasBox) {
        c.l = float(rc.left); c.t = float(rc.top); c.r = float(rc.right); c.b = float(rc.bottom);
        c.hasBox = true;
      } else {
        c.l = std::min(c.l, float(rc.left));
        c.t = std::min(c.t, float(rc.top));
        c.r = std::max(c.r, float(rc.right));
        c.b = std::max(c.b, float(rc.bottom));
      }
    }

    // The draw again, into our texture (cleared once per eye), every state put back as it was
    void drawAgain(IDirect3DDevice9* device, D3DPRIMITIVETYPE type, UINT minIndex, UINT numVertices, UINT primCount,
                   const void* indices, D3DFORMAT indexFormat, const void* vertices, UINT stride) {
      Com<IDirect3DSurface9> target;
      Com<IDirect3DSurface9> depth;
      Com<IDirect3DSurface9> ours;

      if (FAILED(device->GetRenderTarget(0, &target)) || target == nullptr)
        return;

      D3DSURFACE_DESC desc = { };
      target->GetDesc(&desc);

      if (!ensureCapture(device, desc.Width, desc.Height) || FAILED(g_capture->GetSurfaceLevel(0, &ours)))
        return;

      device->GetDepthStencilSurface(&depth);
      D3DVIEWPORT9 viewport = { };
      device->GetViewport(&viewport);
      RECT scissor = { };
      device->GetScissorRect(&scissor);
      DWORD separate = 0, srcAlpha = 0, dstAlpha = 0;
      device->GetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, &separate);
      device->GetRenderState(D3DRS_SRCBLENDALPHA, &srcAlpha);
      device->GetRenderState(D3DRS_DESTBLENDALPHA, &dstAlpha);

      // SetRenderTarget puts the viewport and the scissor rect to the whole target: cleared so, then set as the draw had them
      device->SetRenderTarget(0, ours.ptr());
      device->SetDepthStencilSurface(nullptr);

      if (!g_cleared) {
        device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(0, 0, 0, 0), 1.0f, 0);
        g_cleared = true;
      }

      device->SetViewport(&viewport);
      device->SetScissorRect(&scissor);
      // Its alpha as coverage (the colours premultiplied by it, the panel handed over so)
      device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, TRUE);
      device->SetRenderState(D3DRS_SRCBLENDALPHA, D3DBLEND_ONE);
      device->SetRenderState(D3DRS_DESTBLENDALPHA, D3DBLEND_INVSRCALPHA);

      g_vrForeignWatch = false;

      if (indices)
        device->DrawIndexedPrimitiveUP(type, minIndex, numVertices, primCount, indices, indexFormat, vertices, stride);
      else
        device->DrawPrimitiveUP(type, primCount, vertices, stride);

      g_vrForeignWatch = true;

      device->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE, separate);
      device->SetRenderState(D3DRS_SRCBLENDALPHA, srcAlpha);
      device->SetRenderState(D3DRS_DESTBLENDALPHA, dstAlpha);
      device->SetRenderTarget(0, target.ptr());
      device->SetDepthStencilSurface(depth.ptr());
      device->SetViewport(&viewport);
      device->SetScissorRect(&scissor);
    }

    void hideLasers(IVRBackend& backend) {
      for (uint32_t i = 0; i < VrHandCount; i++) {
        if (g_laser[i])
          backend.hidePointer(VrHand(i));

        g_laser[i] = false;
      }
    }

    void closePanel(IVRBackend& backend, const char* why) {
      if (!g_shown)
        return;

      g_shown = false;
      g_hiddenAtForFg.store(int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count()));
      g_upForFg.store(false);   // 07/12 (f10fg0712)
      g_sceneWas = false;
      VrD3D9Bridge::hidePanel(backend, VrPanelId::ForeignMenu);
      float seconds = std::chrono::duration<float>(Clock::now() - g_shownAt).count();
      Logger::info(str::format("VR: Foreign menu: closed (", why, ") after ", int(seconds * 10.0f) / 10.0f, " s, ", g_shownFrames,
        " frames shown, ", g_clicks, " clicks and ", g_keys, " keys sent; last rectangle ", rectText(g_rect)));
      g_poll.active = false;
      g_poll.button = false;
      g_poll.hasTarget = false;
    }

    bool hitPanel(const VrPose& aim, float& px, float& py, float& t) {
      float width  = g_panelWidth;
      float height = width * float(g_rect.bottom - g_rect.top) / float(std::max<LONG>(1, g_rect.right - g_rect.left));
      VrVector3 right  = vrRotate(g_pose.orientation, VrVector3 { 1.0f, 0.0f, 0.0f });
      VrVector3 up     = vrRotate(g_pose.orientation, VrVector3 { 0.0f, 1.0f, 0.0f });
      VrVector3 normal = vrRotate(g_pose.orientation, VrVector3 { 0.0f, 0.0f, 1.0f });
      VrVector3 way    = vrRotate(aim.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
      float facing = vrDot(way, normal);

      if (std::fabs(facing) <= 1e-4f)
        return false;

      t = vrDot(g_pose.position - aim.position, normal) / facing;

      if (t <= 0.0f || t >= 5.0f)
        return false;

      VrVector3 at = aim.position + way * t;
      float x = vrDot(at - g_pose.position, right), y = vrDot(at - g_pose.position, up);

      if (std::fabs(x) > 0.5f * width || std::fabs(y) > 0.5f * height)
        return false;

      px = x / width + 0.5f;
      py = 0.5f - y / height;
      return true;
    }

  }


  void vrForeignMenuConfigure(bool panel, bool input, float distance, float width) {
    g_panelOn  = panel;
    g_inputOn  = input;
    g_distance = std::clamp(distance, 0.5f, 3.0f);
    g_width    = std::clamp(width, 0.5f, 4.0f);
    Logger::info(str::format("VR: Foreign menu: another module's late menu (New Vegas Drivables' F10) on a panel ", panel ? "on" : "OFF",
      " (d3d9.vrForeignMenuPanel), lasers / A Enter / B Esc ", input ? "on" : "OFF", " (d3d9.vrForeignMenuInput), ", g_distance,
      " m ahead (d3d9.vrForeignMenuDistance), the whole screen ", g_width, " m wide (d3d9.vrForeignMenuWidth)"));
  }


  void vrForeignMenuEyeWindow(uint32_t eye) {
    if (!g_panelOn || eye > 1)
      return;

    g_eye = eye;
    g_eyeCapture = Capture();
    g_eyeCapture.eye = eye;
    g_cleared = false;
    // 04/12: nothing of the last eye's 3D left to copy
    g_scenePending = false;
    g_sceneTarget = nullptr;

    // 04/12: the list of this eye's late draws, when asked for
    g_dumping = false;

    if (g_dumpArmed && g_dumps < DumpsMax) {
      g_dumpArmed = false;
      g_dumping = true;
      g_dumpLines = g_dumpIndex = 0;
      g_dumps++;
      Logger::info(str::format("VR: Foreign menu: the late draws of eye ", eye, " listed (", g_dumpWhy, "), list ", g_dumps, " of ", DumpsMax, " this session"));
    }

    g_vrForeignWatch = true;
  }


  void vrForeignMenuEyeEnd() {
    if (!g_vrForeignWatch)
      return;

    g_vrForeignWatch = false;

    // 04/12: the 3D drawn after the eye's last UP draw (the preview the last thing in the mod's draw list)
    flushScene(g_eyeCapture);

    if (g_dumping) {
      g_dumping = false;
      const Capture& e = g_eyeCapture;
      Logger::info(str::format("VR: Foreign menu: list of eye ", e.eye, " over: ", g_dumpIndex, " draws (", g_dumpIndex - g_dumpLines,
        " not listed), ", e.draws, " foreign UP draws, 3D: ", e.sceneDraws, " copied (", e.sceneCopies, " copies, ", e.sceneFailed, " failed), ",
        e.sceneOwn, " ours, ", e.sceneFull, " full-target, ", e.sceneEarly, " before the first foreign UP draw"));
    }

    // The last eye with late draws is the frame's image (each eye's are drawn the same)
    if (g_eyeCapture.draws) {
      uint32_t draws = g_frameCapture.draws + g_eyeCapture.draws;
      g_frameCapture = g_eyeCapture;
      g_frameCapture.draws = draws;
    }
  }


  void vrForeignMenuDrawUP(IDirect3DDevice9* device, void* caller, D3DPRIMITIVETYPE type, UINT minIndex, UINT numVertices,
                           UINT primCount, const void* indices, D3DFORMAT indexFormat, const void* vertices, UINT stride) {
    knowRanges();
    uintptr_t at = reinterpret_cast<uintptr_t>(caller);

    // Ours and the game's are never counted
    if (g_own.has(at) || g_game.has(at) || !vertices || !stride || !primCount) {
      // 04/12: listed all the same (what else draws in the window)
      if (g_dumping && !g_own.has(at))
        dumpDraw(device, indices ? "UP indexed" : "UP", at, type, indices ? numVertices : vertexCountOf(type, primCount), stride,
          "the game's or empty, not counted");

      return;
    }

    // 04/12: the device for the copies made at the eye's end; the 3D drawn before this draw copied under it first
    g_device = device;
    flushScene(g_eyeCapture);

    if (!g_foreign.has(at)) {
      HMODULE module = nullptr;
      GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        reinterpret_cast<LPCSTR>(caller), &module);
      g_foreign = module ? moduleRange(module) : Range { at, at + 1 };
      g_foreignName = moduleName(module);
      static uintptr_t said[8] = { };
      static uint32_t saidCount = 0;

      if (std::find(said, said + saidCount, g_foreign.base) == said + saidCount) {
        if (saidCount < 8)
          said[saidCount++] = g_foreign.base;

        Logger::info(str::format("VR: Foreign menu: first late draw by ", g_foreignName, " (called from 0x", std::hex, at,
          ", the module at 0x", g_foreign.base, std::dec, ") in eye ", g_eye, ", after our interface pass and before the eye's Present"));
      }

      checkDrivables();
    }

    Capture& c = g_eyeCapture;
    D3DVIEWPORT9 viewport = { };
    device->GetViewport(&viewport);

    if (!c.draws) {
      c.screenW = viewport.Width;
      c.screenH = viewport.Height;
      c.screenX = int32_t(viewport.X);
      c.screenY = int32_t(viewport.Y);
      c.caller  = at;
    }

    c.draws++;

    // Its scissor rect (ImGui's clip rect), when the test is on
    DWORD scissorOn = FALSE;
    device->GetRenderState(D3DRS_SCISSORTESTENABLE, &scissorOn);
    RECT clip = { LONG(viewport.X), LONG(viewport.Y), LONG(viewport.X + viewport.Width), LONG(viewport.Y + viewport.Height) };

    if (scissorOn) {
      RECT scissor = { };
      device->GetScissorRect(&scissor);
      c.scissored++;

      if (!c.hasScissor) {
        c.scissor = scissor;
        c.hasScissor = true;
      } else {
        c.scissor.left   = std::min(c.scissor.left, scissor.left);
        c.scissor.top    = std::min(c.scissor.top, scissor.top);
        c.scissor.right  = std::max(c.scissor.right, scissor.right);
        c.scissor.bottom = std::max(c.scissor.bottom, scissor.bottom);
      }

      clip.left   = std::max(clip.left, scissor.left);
      clip.top    = std::max(clip.top, scissor.top);
      clip.right  = std::min(clip.right, scissor.right);
      clip.bottom = std::min(clip.bottom, scissor.bottom);
    }

    // Pretransformed vertices (XYZRHW, pixels): their box, the screen's exact corners left out (a full-screen backdrop)
    DWORD fvf = 0;
    device->GetFVF(&fvf);
    uint32_t first = indices ? minIndex : 0;
    uint32_t count = indices ? numVertices : vertexCountOf(type, primCount);

    if ((fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW && count && clip.right > clip.left && clip.bottom > clip.top) {
      c.pretransformed++;
      c.vertices += count;
      const uint8_t* base = reinterpret_cast<const uint8_t*>(vertices) + size_t(first) * stride;
      float left = float(viewport.X) + 1.5f, right = float(viewport.X + viewport.Width) - 1.5f;
      float top = float(viewport.Y) + 1.5f, bottom = float(viewport.Y + viewport.Height) - 1.5f;
      float l = 1e9f, t = 1e9f, r = -1e9f, b = -1e9f;

      for (uint32_t i = 0; i < count; i++) {
        float p[2];
        std::memcpy(p, base + size_t(i) * stride, sizeof(p));

        if (!std::isfinite(p[0]) || !std::isfinite(p[1]))
          continue;

        bool cornerX = p[0] <= left || p[0] >= right;
        bool cornerY = p[1] <= top || p[1] >= bottom;

        if (cornerX && cornerY)
          continue;

        l = std::min(l, p[0]);
        t = std::min(t, p[1]);
        r = std::max(r, p[0]);
        b = std::max(b, p[1]);
      }

      l = std::max(l, float(clip.left));
      t = std::max(t, float(clip.top));
      r = std::min(r, float(clip.right));
      b = std::min(b, float(clip.bottom));

      if (r > l && b > t) {
        if (!c.hasBox) {
          c.l = l; c.t = t; c.r = r; c.b = b;
          c.hasBox = true;
        } else {
          c.l = std::min(c.l, l);
          c.t = std::min(c.t, t);
          c.r = std::max(c.r, r);
          c.b = std::max(c.b, b);
        }
      }
    }

    dumpDraw(device, indices ? "UP indexed" : "UP", at, type, count, stride, "foreign, drawn again into the panel");
    drawAgain(device, type, minIndex, numVertices, primCount, indices, indexFormat, vertices, stride);
  }


  void vrForeignMenuDraw3D(IDirect3DDevice9* device, void* caller, D3DPRIMITIVETYPE type, UINT primCount) {
    knowRanges();
    uintptr_t at = reinterpret_cast<uintptr_t>(caller);
    Capture& c = g_eyeCapture;
    uint32_t vertices = vertexCountOf(type, primCount);

    if (!primCount)
      return;

    // Ours (the panel's own passes, if any ran here) never
    if (g_own.has(at)) {
      c.sceneOwn++;
      dumpDraw(device, "3D", at, type, vertices, 0, "ours, not copied");
      return;
    }

    Com<IDirect3DSurface9> target;

    if (FAILED(device->GetRenderTarget(0, &target)) || target == nullptr)
      return;

    D3DSURFACE_DESC desc = { };
    target->GetDesc(&desc);
    D3DVIEWPORT9 viewport = { };
    device->GetViewport(&viewport);

    // A full-target pass is not a preview in a menu (it would cover the whole panel)
    if (viewport.X == 0 && viewport.Y == 0 && viewport.Width >= desc.Width && viewport.Height >= desc.Height) {
      c.sceneFull++;
      dumpDraw(device, "3D", at, type, vertices, 0, "full target, not copied");
      return;
    }

    // Only inside the foreign module's drawing (after its first UP draw of the eye): what the game draws on its own here is not a menu's
    if (!c.draws) {
      c.sceneEarly++;
      dumpDraw(device, "3D", at, type, vertices, 0, "before any foreign UP draw, not copied");
      return;
    }

    RECT rc = { LONG(viewport.X), LONG(viewport.Y), LONG(viewport.X + viewport.Width), LONG(viewport.Y + viewport.Height) };

    // Drawn on another target since the last copy: that one copied first
    if (g_scenePending && g_sceneTarget.ptr() != target.ptr())
      flushScene(c);

    if (!g_scenePending) {
      g_scenePending = true;
      g_sceneRect = rc;
      g_sceneTarget = target;
    } else {
      g_sceneRect.left   = std::min(g_sceneRect.left, rc.left);
      g_sceneRect.top    = std::min(g_sceneRect.top, rc.top);
      g_sceneRect.right  = std::max(g_sceneRect.right, rc.right);
      g_sceneRect.bottom = std::max(g_sceneRect.bottom, rc.bottom);
    }

    g_device = device;
    c.sceneDraws++;

    if (!c.hasScene) {
      c.hasScene = true;
      c.scene = rc;
      c.sceneCaller = at;
      c.sceneTargetW = desc.Width;
      c.sceneTargetH = desc.Height;
      c.sceneFormat = desc.Format;
    } else {
      c.scene.left   = std::min(c.scene.left, rc.left);
      c.scene.top    = std::min(c.scene.top, rc.top);
      c.scene.right  = std::max(c.scene.right, rc.right);
      c.scene.bottom = std::max(c.scene.bottom, rc.bottom);
    }

    dumpDraw(device, "3D", at, type, vertices, 0, "copied into the panel");
  }


  void vrForeignMenuPanels(IDirect3DDevice9* device, IVRBackend& backend, const VrInputState& input) {
    // 02/12 (abandoned feature, keys False): nothing to do, nothing touched
    if (!g_panelOn)
      return;

    Capture c = g_frameCapture;
    g_frameCapture = Capture();

    // Open: the mod says so (1.0.1), or another build's rectangle is a menu's
    bool open = false;
    const char* why = "";

    if (c.draws) {
      int drv = drivablesOpen();

      if (drv >= 0) {
        open = drv > 0;
        why  = drv == 1 ? "New Vegas Drivables' s_open" : "New Vegas Drivables' s_choiceOpen";
      } else {
        open = c.hasBox && (c.r - c.l) >= GuessShare * float(c.screenW) && (c.b - c.t) >= GuessShare * float(c.screenH)
            && c.vertices >= GuessVertices;
        why  = "the rectangle's size (a build not known)";
      }

      if (!open) {
        g_overlayFrames++;
        g_overlayLast = c;
      }
    }

    auto now = Clock::now();

    if (g_overlayFrames && now - g_overlaySaidAt > std::chrono::seconds(30)) {
      g_overlaySaidAt = now;
      const Capture& o = g_overlayLast;
      Logger::info(str::format("VR: Foreign menu: late draws without the menu open (overlays, not shown): ", g_overlayFrames,
        " frames in 30 s; the last: ", o.draws, " draws, ", o.vertices, " vertices, box ", o.hasBox ? rectText(o.l, o.t, o.r, o.b) : std::string("none"),
        " of ", o.screenW, "x", o.screenH));
      g_overlayFrames = 0;
    }

    if (!open) {
      if (g_shown && ++g_missed >= CloseFrames)
        closePanel(backend, c.draws ? "the mod's menu closed" : "no late draws");

      if (g_shown && g_panel != nullptr)
        VrD3D9Bridge::submitPanel(device, backend, VrPanelId::ForeignMenu, g_panel.ptr(), g_pose, g_panelWidth, VrPanelAnchor::Room, true);

      return;
    }

    g_missed = 0;

    // The rectangle: the vertices' box (else the scissor rects', else the screen), in whole pixels, a few pixels of margin
    RECT rc;

    if (c.hasBox)
      rc = { LONG(std::floor(c.l)) - 4, LONG(std::floor(c.t)) - 4, LONG(std::ceil(c.r)) + 4, LONG(std::ceil(c.b)) + 4 };
    else if (c.hasScissor)
      rc = c.scissor;
    else
      rc = { c.screenX, c.screenY, LONG(c.screenX + int32_t(c.screenW)), LONG(c.screenY + int32_t(c.screenH)) };

    rc.left   = std::max<LONG>(rc.left, 0);
    rc.top    = std::max<LONG>(rc.top, 0);
    rc.right  = std::min<LONG>(rc.right, LONG(g_captureW));
    rc.bottom = std::min<LONG>(rc.bottom, LONG(g_captureH));

    if (rc.right - rc.left < 8 || rc.bottom - rc.top < 8 || g_capture == nullptr)
      return;

    bool first = !g_shown;

    if (first) {
      g_shown = true;
      g_upForFg.store(true);   // 07/12 (f10fg0712)
      g_rect = rc;
      g_shownFrames = 0;
      g_clicks = g_keys = 0;
      g_shownAt = now;
      g_screenW = c.screenW;
      g_screenH = c.screenH;
      g_screenX = c.screenX;
      g_screenY = c.screenY;

      VrPose head;
      head.position.y = 1.2f;

      if (input.isHeadTracked)
        head = input.headPose;

      g_pose = vrComputePanelPose(head, g_distance);
      g_pose.position.y -= 0.10f;

      g_poll.home = true;
      g_homeAt = now;
      g_triggerWas[0] = g_triggerWas[1] = true;
      g_aWas = g_bWas = true;
      g_buttonWas = false;
      g_onPanelWas = false;

      Logger::info(str::format("VR: Foreign menu: panel SHOWN (", why, "): drawn by ", g_foreignName, ", rectangle ", rectText(rc), " of the mod's ",
        c.screenW, "x", c.screenH, " screen at ", c.screenX, ",", c.screenY, " (target ", g_captureW, "x", g_captureH, "); ", c.draws,
        " late draws this frame (", c.pretransformed, " pretransformed, ", c.scissored, " scissored, ", c.vertices, " vertices, last eye ", c.eye,
        "), the scissor rects' union ", c.hasScissor ? rectText(c.scissor) : std::string("none"), "; ", g_distance, " m ahead, head tracked ",
        input.isHeadTracked ? 1 : 0));

      g_garageScrollWas = -1;
      logGarage("the panel opened", true);
    } else if (rc.left < g_rect.left || rc.top < g_rect.top || rc.right > g_rect.right || rc.bottom > g_rect.bottom) {
      g_rect.left   = std::min(g_rect.left, rc.left);
      g_rect.top    = std::min(g_rect.top, rc.top);
      g_rect.right  = std::max(g_rect.right, rc.right);
      g_rect.bottom = std::max(g_rect.bottom, rc.bottom);

      static Clock::time_point saidAt;

      if (now - saidAt > std::chrono::seconds(1)) {
        saidAt = now;
        Logger::info(str::format("VR: Foreign menu: the rectangle grew to ", rectText(g_rect), " (", c.draws, " late draws, ", c.vertices, " vertices)"));
      }
    }

    // 04/12 (user: vehicles missing from the GARAGE): its rows listed again when the mod rebuilds them, its scroll said when it moves
    if (!first && g_drv) {
      logGarage("the rows rebuilt", false);

      int32_t scroll = *reinterpret_cast<const volatile int32_t*>(g_drv + DrvGarageScroll);

      if (scroll != g_garageScrollWas) {
        g_garageScrollWas = scroll;
        Logger::info(str::format("VR: Foreign menu: the garage scroll now ", scroll));
      }
    }

    // 04/12 (user: the cars' pictures missing on the panel): the 3D copied into it (New Vegas Drivables' GARAGE preview), said when it
    // comes or goes and every 5 s meanwhile; the draws listed when the panel opens and when the 3D comes or goes
    bool scene = c.sceneCopies > 0;

    if (first) {
      g_dumpArmed = true;
      g_dumpWhy = "the panel opened";
    }

    if (first || scene != g_sceneWas || (scene && now - g_sceneSaidAt > std::chrono::seconds(5))) {
      if (scene != g_sceneWas && !first) {
        g_dumpArmed = true;
        g_dumpWhy = scene ? "3D came into the window" : "3D went from the window";
      }

      g_sceneWas = scene;
      g_sceneSaidAt = now;
      std::string drv = "";

      if (g_drv) {
        const volatile float* view = reinterpret_cast<const volatile float*>(g_drv + DrvShowView);
        drv = str::format("; New Vegas Drivables' preview box (Showroom::s_view) ", rectText(view[0], view[1], view[2], view[3]),
          ", draw serial ", *reinterpret_cast<const volatile uint32_t*>(g_drv + DrvShowSerial));
      }

      if (scene) {
        Logger::info(str::format("VR: Foreign menu: 3D in the window (eye ", c.eye, "): ", c.sceneDraws, " draws, the first by ", callerText(c.sceneCaller),
          ", their viewports' box ", rectText(c.scene), " of the ", c.sceneTargetW, "x", c.sceneTargetH, " target (format ", uint32_t(c.sceneFormat),
          "), copied into the panel ", c.sceneCopies, " times (", c.sceneFailed, " failed); not copied: ", c.sceneOwn, " ours, ", c.sceneFull,
          " full-target, ", c.sceneEarly, " before the first foreign UP draw", drv));
      } else {
        Logger::info(str::format("VR: Foreign menu: no 3D copied into the panel (eye ", c.eye, "): ", c.sceneDraws, " draws, ", c.sceneFailed,
          " copies failed; not copied: ", c.sceneOwn, " ours, ", c.sceneFull, " full-target, ", c.sceneEarly, " before the first foreign UP draw", drv));
      }
    }

    g_shownFrames++;

    uint32_t w = uint32_t(g_rect.right - g_rect.left), h = uint32_t(g_rect.bottom - g_rect.top);

    if (g_panel == nullptr || g_panelW != w || g_panelH != h) {
      g_panel = nullptr;

      if (FAILED(device->CreateTexture(w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_panel, nullptr))) {
        Logger::err(str::format("VR: Foreign menu: the ", w, "x", h, " panel texture could not be made: not shown"));
        g_panel = nullptr;
        closePanel(backend, "no panel texture");
        return;
      }

      g_panelW = w;
      g_panelH = h;
    }

    Com<IDirect3DSurface9> from, to;

    if (FAILED(g_capture->GetSurfaceLevel(0, &from)) || FAILED(g_panel->GetSurfaceLevel(0, &to))
     || FAILED(device->StretchRect(from.ptr(), &g_rect, to.ptr(), nullptr, D3DTEXF_NONE))) {
      static bool said = false;

      if (!said) {
        said = true;
        Logger::err("VR: Foreign menu: the copy of the late draws into the panel failed");
      }

      return;
    }

    g_panelWidth = g_width * float(w) / float(std::max<uint32_t>(1, c.screenW ? c.screenW : g_screenW));

    if (!VrD3D9Bridge::submitPanel(device, backend, VrPanelId::ForeignMenu, g_panel.ptr(), g_pose, g_panelWidth, VrPanelAnchor::Room, true)) {
      static bool said = false;

      if (!said) {
        said = true;
        Logger::err("VR: Foreign menu: the backend rejected the panel");
      }
    } else if (first) {
      Logger::info(str::format("VR: Foreign menu: panel handed over, ", int(g_panelWidth * 100.0f), " cm wide, ", w, "x", h, " pixels"));
    }
  }


  bool vrForeignMenuTakesPointers() {
    return g_shown && g_inputOn;
  }


  bool vrForeignMenuPanelUp() {
    if (g_upForFg.load())
      return true;

    int64_t hidden = g_hiddenAtForFg.load();

    if (!hidden)
      return false;

    int64_t now = int64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
    return now - hidden < 150'000'000;   // 0.15 s: the frames already queued with the panel
  }


  void vrForeignMenuFrame(IVRBackend& backend, VrInputState& input, VrGameStateKind state) {
    // 02/12 (abandoned feature, keys False): no lasers, no clock, no eaten controls
    if (!g_panelOn && !g_inputOn)
      return;

    auto now = Clock::now();
    float dt = std::clamp(std::chrono::duration<float>(now - g_frameAt).count(), 0.0f, 0.1f);
    g_frameAt = now;

    if (!g_shown || !g_inputOn) {
      hideLasers(backend);
      g_poll.active = false;

      // Once it closes, what was held stays away from the game until let go
      if (g_eat) {
        g_eat &= input.actions.pressed;
        input.actions.pressed &= ~g_eat;
      }

      return;
    }

    if (!g_pollSeen && !g_pollWarned && now - g_shownAt > std::chrono::seconds(2)) {
      g_pollWarned = true;
      Logger::warn("VR: Foreign menu: poll injection unavailable (the game's poll hook of ours never ran): the lasers cannot move the mod's cursor");
    }

    const VrPose* aims[VrHandCount] = { };
    bool triggers[VrHandCount] = { };
    bool a = false, b = false;
    float stick = 0.0f;

    if (input.hasActions) {
      const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];
      const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
      aims[uint32_t(VrHand::Left)]      = left.isActive ? &left.aimPose : nullptr;
      aims[uint32_t(VrHand::Right)]     = right.isActive ? &right.aimPose : nullptr;
      triggers[uint32_t(VrHand::Left)]  = input.actions.isPressed(VrAction::Magazine) || input.actions.isPressed(VrAction::MenuLeftTrigger);
      triggers[uint32_t(VrHand::Right)] = input.actions.isPressed(VrAction::Attack) || input.actions.isPressed(VrAction::MenuRightTrigger);
      a = input.actions.isPressed(VrAction::Activate) || input.actions.isPressed(VrAction::MenuSelect);
      b = input.actions.isPressed(VrAction::Jump) || input.actions.isPressed(VrAction::MenuBack);
      stick = input.actions.turn.y;
    }

    float hitX[VrHandCount] = { }, hitY[VrHandCount] = { }, length[VrHandCount] = { 2.0f, 2.0f };
    bool onPanel[VrHandCount] = { };
    bool pressed[VrHandCount] = { };

    for (uint32_t i = 0; i < VrHandCount; i++) {
      pressed[i] = triggers[i] && !g_triggerWas[i];
      g_triggerWas[i] = triggers[i];

      if (aims[i])
        onPanel[i] = hitPanel(*aims[i], hitX[i], hitY[i], length[i]);
    }

    for (uint32_t i = 0; i < VrHandCount; i++) {
      if (pressed[i] && onPanel[i])
        g_hand = i;
    }

    if (!onPanel[g_hand] && onPanel[1 - g_hand] && !triggers[g_hand])
      g_hand = 1 - g_hand;

    for (uint32_t i = 0; i < VrHandCount; i++) {
      if (aims[i] && (onPanel[i] || i == g_hand)) {
        VrPointerSubmission laser;
        laser.origin = *aims[i];
        laser.length = length[i];
        laser.active = i == g_hand && onPanel[i];
        backend.showPointer(VrHand(i), laser);
        g_laser[i] = true;
      } else if (g_laser[i]) {
        backend.hidePointer(VrHand(i));
        g_laser[i] = false;
      }
    }

    // The point in the mod's screen (the shown rectangle is in the target's pixels, the viewport's origin taken away)
    bool on = onPanel[g_hand];
    float x = float(g_rect.left - g_screenX) + hitX[g_hand] * float(g_rect.right - g_rect.left);
    float y = float(g_rect.top - g_screenY) + hitY[g_hand] * float(g_rect.bottom - g_rect.top);
    bool button = on && triggers[g_hand];

    g_poll.active = true;
    g_poll.w = g_screenW;
    g_poll.h = g_screenH;

    if (on) {
      g_poll.hasTarget = true;
      g_poll.x = std::clamp(x, 0.0f, float(std::max<uint32_t>(1, g_screenW) - 1));
      g_poll.y = std::clamp(y, 0.0f, float(std::max<uint32_t>(1, g_screenH) - 1));
    }

    // Held while the laser leaves the panel: let go (a drag ends there)
    if (!on && g_buttonWas)
      button = false;

    g_poll.button = button;

    if (button != g_buttonWas) {
      if (button)
        g_clicks++;

      Logger::info(str::format("VR: Foreign menu: click ", button ? "DOWN" : "up", " (", g_hand == uint32_t(VrHand::Left) ? "left" : "right",
        " trigger) at ", int(g_poll.x), ",", int(g_poll.y), " of ", g_screenW, "x", g_screenH));
      g_buttonWas = button;
    }

    // Another build: the cursor homed to the corner every 2 s while nothing is held (our count of it may drift)
    if (!g_drv && !button && now - g_homeAt > std::chrono::seconds(2)) {
      g_homeAt = now;
      g_poll.home = true;
    }

    if (on != g_onPanelWas) {
      g_onPanelWas = on;
      Logger::info(str::format("VR: Foreign menu: the ", g_hand == uint32_t(VrHand::Left) ? "left" : "right", " laser ",
        on ? "on the panel" : "off the panel"));
    }

    if (on && now - g_laserSaidAt > std::chrono::seconds(1)) {
      g_laserSaidAt = now;
      float mx = 0.0f, my = 0.0f;
      bool read = drivablesCursor(mx, my);
      Logger::info(str::format("VR: Foreign menu: laser (", g_hand == uint32_t(VrHand::Left) ? "left" : "right", ") at ",
        int(g_poll.x), ",", int(g_poll.y), " of the mod's ", g_screenW, "x", g_screenH, " screen (panel ", int(hitX[g_hand] * 100.0f), "% ",
        int(hitY[g_hand] * 100.0f), "%); the mod's cursor ", read ? str::format(int(mx), ",", int(my), " (read)")
          : str::format(int(g_poll.estX), ",", int(g_poll.estY), " (our count)")));
    }

    // A Enter, B Esc (the mod's own keys: held for a few polls, a new press each)
    if (a && !g_aWas) {
      g_poll.key = DikReturn;
      g_poll.keyPolls = 3;
      g_keys++;
      Logger::info("VR: Foreign menu: key Enter sent (A)");
    }

    if (b && !g_bWas) {
      g_poll.key = DikEscape;
      g_poll.keyPolls = 3;
      g_keys++;
      Logger::info("VR: Foreign menu: key Esc sent (B)");
    }

    g_aWas = a;
    g_bWas = b;

    // The right stick up / down: the wheel, a step every 0.15 s held
    g_wheelWait -= dt;

    if (std::fabs(stick) > 0.6f) {
      if (g_wheelWait <= 0.0f) {
        g_wheelWait = 0.15f;
        g_poll.wheel = stick > 0.0f ? 120 : -120;

        // 04/12: said at most once a second (the mod's own scroll is logged when it moves)
        static Clock::time_point wheelSaidAt;

        if (now - wheelSaidAt > std::chrono::seconds(1)) {
          wheelSaidAt = now;
          Logger::info(str::format("VR: Foreign menu: wheel ", stick > 0.0f ? "up" : "down", " sent (right stick ", stick, ")"));
        }
      }
    } else {
      g_wheelWait = 0.0f;
    }

    (void) state;

    // Every control is the panel's while it is shown
    g_eat = input.actions.pressed;
    input.actions = VrActionState();
  }


  void vrForeignMenuPoll(void* input) {
    // 02/12 (abandoned feature, keys False): the game's input object is left alone
    if (!g_inputOn)
      return;

    g_pollSeen = true;

    // 05/12: the mod's menu key pressed for a few polls (the chord, the vehicle menu), open or closed, as F10 itself
    if (input && g_togglePolls.load()) {
      uint32_t key = g_toggleKey.load();

      if (key > 0 && key < 256)
        reinterpret_cast<uint8_t*>(input)[InputKeys + key] = KeyDown;

      g_togglePolls--;
    }

    if (!g_poll.active || !input)
      return;

    // The mod's menu closed since (by our Esc, Enter or click): nothing more of ours reaches the game (its Esc would pause it, its
    // button fire); the mod empties these only while its menu is open
    if (drivablesOpen() == 0) {
      g_poll.keyPolls = 0;
      g_poll.wheel = 0;
      return;
    }

    auto field = [input] (uintptr_t offset) {
      return reinterpret_cast<uint8_t*>(input) + offset;
    };

    int32_t& dx = *reinterpret_cast<int32_t*>(field(VrGame::InputMouseX));
    int32_t& dy = *reinterpret_cast<int32_t*>(field(VrGame::InputMouseY));
    int32_t& dz = *reinterpret_cast<int32_t*>(field(VrGame::InputMouseWheel));
    uint8_t* buttons = field(VrGame::InputMouseButtons);
    uint8_t* keys = field(InputKeys);

    if (g_poll.keyPolls) {
      keys[g_poll.key] = KeyDown;
      g_poll.keyPolls--;
    }

    dz = g_poll.wheel;
    g_poll.wheel = 0;

    float maxX = float(std::max<uint32_t>(1, g_poll.w) - 1), maxY = float(std::max<uint32_t>(1, g_poll.h) - 1);
    float curX = 0.0f, curY = 0.0f;
    bool read = drivablesCursor(curX, curY);

    if (!read && g_poll.home) {
      // Far up and left: the mod's cursor stops at its corner
      g_poll.home = false;
      dx = -32768;
      dy = -32768;
      g_poll.estX = 0.0f;
      g_poll.estY = 0.0f;
      buttons[0] = 0;
      return;
    }

    g_poll.home = false;

    if (!read) {
      curX = g_poll.estX;
      curY = g_poll.estY;
    }

    int32_t mx = 0, my = 0;

    if (g_poll.hasTarget) {
      mx = std::clamp(int32_t(std::lround((g_poll.x - curX) / DrvMouseScale)), -4000, 4000);
      my = std::clamp(int32_t(std::lround((g_poll.y - curY) / DrvMouseScale)), -4000, 4000);
    }

    // The real mouse's counts replaced (the laser places the cursor)
    dx = mx;
    dy = my;
    g_poll.estX = std::clamp(curX + float(mx) * DrvMouseScale, 0.0f, maxX);
    g_poll.estY = std::clamp(curY + float(my) * DrvMouseScale, 0.0f, maxY);
    buttons[0] = g_poll.button ? KeyDown : 0;
  }


  // ---- 05/12: the mod's menu from the controller ----

  namespace {

    bool drivablesLoaded() {
      return GetModuleHandleA("NewVegasDrivables.dll") != nullptr;
    }

    // The mod's menu key: its own (1.0.1), its INI's, F10
    uint32_t toggleKeyCode(std::string& source) {
      if (g_drv) {
        int32_t key = *reinterpret_cast<const volatile int32_t*>(g_drv + DrvToggleKey);

        if (key > 0 && key < 256) {
          source = "the mod's ConfigMenu::s_toggleKey";
          return uint32_t(key);
        }
      }

      char path[MAX_PATH] = { };
      DWORD n = GetModuleFileNameA(nullptr, path, MAX_PATH);

      if (n && n < MAX_PATH) {
        char* slash = std::strrchr(path, '\\');

        if (slash) {
          *(slash + 1) = 0;
          std::string ini = std::string(path) + "Data\\config\\NewVegasDrivables.ini";
          UINT key = GetPrivateProfileIntA("Interface", "iKeyConfigMenu", 0, ini.c_str());

          if (key > 0 && key < 256) {
            source = "[Interface] iKeyConfigMenu of its INI";
            return key;
          }
        }
      }

      source = "F10, nothing else known";
      return 0x44;
    }

    const char* openText(int open) {
      return open > 0 ? "yes" : open == 0 ? "no" : "not known (another build)";
    }

  }


  void vrForeignMenuConfigureChord(bool on) {
    g_chordOn = on;
    Logger::info(str::format("VR: Foreign menu: Y held + the right stick's click opens / closes New Vegas Drivables' F10 menu: ", on ? "on" : "off",
      " (d3d9.vrDrivablesMenuChord); the vehicle menu's row too, with the mod loaded"));
  }


  bool vrForeignMenuDrivablesLoaded() {
    return drivablesLoaded();
  }


  bool vrForeignMenuDrivablesOpen() {
    checkDrivables();
    return drivablesOpen() > 0;
  }


  bool vrForeignMenuToggleDrivables(const char* from) {
    if (!drivablesLoaded()) {
      Logger::info(str::format("VR: Foreign menu: the F10 menu asked by ", from, " but NewVegasDrivables.dll is not loaded: nothing sent"));
      return false;
    }

    checkDrivables();

    if (!g_inputOn) {
      Logger::warn(str::format("VR: Foreign menu: the F10 menu asked by ", from, " but d3d9.vrForeignMenuInput is False (our poll hook writes nothing): the key cannot be sent"));
      return false;
    }

    std::string source;
    uint32_t key = toggleKeyCode(source);
    int open = drivablesOpen();
    g_toggleKey = key;
    g_togglePolls = TogglePolls;
    g_toggleCheck = true;
    g_toggleAt = Clock::now();
    g_toggleFrom = from;
    g_toggleWasOpen = open;

    Logger::info(str::format("VR: Foreign menu: the F10 menu asked by ", from, ": key ", key, " (", source, ") sent for ", TogglePolls,
      " polls; the mod's menu open before: ", openText(open), ", our panel shown: ", g_shown ? "yes" : "no",
      g_pollSeen ? "" : "; our poll hook has not run yet (the key goes at its first run)"));
    return true;
  }


  void vrForeignMenuChord(VrInputState& input, VrGameStateKind state) {
    auto now = Clock::now();
    static const Clock::time_point clockStart = now;
    float t = std::chrono::duration<float>(now - clockStart).count();

    // The key's result, a second later
    if (g_toggleCheck && now - g_toggleAt > std::chrono::seconds(1)) {
      g_toggleCheck = false;
      int open = drivablesOpen();
      uint32_t left = g_togglePolls.load();
      Logger::info(str::format("VR: Foreign menu: 1 s after the F10 key (", g_toggleFrom, "): the mod's menu open: ", openText(open),
        " (before: ", openText(g_toggleWasOpen), "), our panel shown: ", g_shown ? "yes" : "no",
        left ? str::format("; ", left, " polls of the key never written (the game's poll has not run)") : std::string()));
    }

    if (!g_chordOn || !input.hasActions) {
      g_chordYWas = g_chordClickWas = g_chordTaking = false;
      g_chordYAt = g_chordClickAt = -1.0f;
      return;
    }

    const VrActionState& a = input.actions;
    bool y      = a.isPressed(VrAction::PauseHold) || a.isPressed(VrAction::MenuOption);
    bool click  = a.isPressed(VrAction::Vats);
    bool x      = a.isPressed(VrAction::Reload) || a.isPressed(VrAction::MenuAlternate);
    bool gripL  = a.isPressed(VrAction::TwoHandGrip) || a.isPressed(VrAction::MenuPrevious);
    bool gripR  = a.isPressed(VrAction::Grab) || a.isPressed(VrAction::MenuNext);
    bool yPressed     = y && !g_chordYWas;
    bool clickPressed = click && !g_chordClickWas;
    g_chordYWas = y;
    g_chordClickWas = click;

    if (yPressed)
      g_chordYAt = t;

    if (clickPressed)
      g_chordClickAt = t;

    // 05/12 b: a Y pressed with both grips held never comes here (the MARK, vr_stereo_renderer updateMarkChord, before this, takes it and
    // waits 0.3 s for the click: vrForeignMenuChordGrips below); a Y seen here with both grips went down before them
    // The second of the two presses, the first still held: an attempt (either order, or both in the same frame)
    if (!g_chordTaking && ((yPressed && click) || (clickPressed && y))) {
      const char* order;
      float apart;
      float window;

      if (yPressed && clickPressed) {
        order = "together (the same frame)";
        apart = 0.0f;
        window = ChordClickFirstWindow;
      } else if (clickPressed) {
        order = "Y first";
        apart = g_chordYAt >= 0.0f ? t - g_chordYAt : 0.0f;
        window = ChordYFirstWindow;
      } else {
        order = "the click first (its own deed already ran)";
        apart = g_chordClickAt >= 0.0f ? t - g_chordClickAt : 0.0f;
        window = ChordClickFirstWindow;
      }

      bool inGame = state == VrGameStateKind::InGame;
      bool loaded = drivablesLoaded();
      const char* why = apart > window ? "too far apart"
        : x ? "X held (the rides' X chords)"
        : !inGame ? "not in game (a menu, the Pip-Boy, a load)"
        : !loaded ? "NewVegasDrivables.dll not loaded"
        : nullptr;

      if (g_chordAttempts < ChordAttemptLines) {
        g_chordAttempts++;
        Logger::info(str::format("VR: Foreign menu: F10 chord attempt ", g_chordAttempts, ": Y down + the right stick's click seen, ", order, ", ",
          int(apart * 1000.0f + 0.5f), " ms apart (window ", int(window * 1000.0f + 0.5f), " ms); ", why ? "NOT fired: " : "fired",
          why ? why : "", "; grips L ", gripL ? 1 : 0, " R ", gripR ? 1 : 0, ", X ", x ? 1 : 0));
      }

      if (!why) {
        g_chordTaking = true;
        vrActionFilterForgetY();
        vrForeignMenuToggleDrivables(clickPressed && !yPressed ? "Y + the right stick's click (Y first)"
          : yPressed && !clickPressed ? "Y + the right stick's click (the click first)" : "Y + the right stick's click (together)");
      }
    }

    // Both kept from everything else until both are let go (no bullet time, no boost, no wait tap, no pause)
    if (g_chordTaking) {
      if (!y && !click) {
        g_chordTaking = false;
      } else {
        input.actions.setPressed(VrAction::PauseHold, false);
        input.actions.setPressed(VrAction::MenuOption, false);
        input.actions.setPressed(VrAction::Vats, false);
      }
    }
  }


  bool vrForeignMenuChordArmed() {
    return g_chordOn && drivablesLoaded();
  }


  bool vrForeignMenuChordGrips(bool clickCame, const char* order, float apart, const char* note) {
    bool loaded = drivablesLoaded();

    if (g_chordAttempts < ChordAttemptLines) {
      g_chordAttempts++;
      Logger::info(str::format("VR: Foreign menu: F10 chord attempt ", g_chordAttempts, ": Y with BOTH grips held (the MARK waited up to 300 ms), ",
        clickCame ? str::format("the right stick's click seen, ", order, ", ", int(apart * 1000.0f + 0.5f), " ms apart; ") : std::string("no right click within 300 ms; "),
        clickCame ? (loaded ? "fired: the chord won, " : "NOT fired: NewVegasDrivables.dll not loaded, ") : "NOT fired: ", note));
    }

    if (!clickCame || !loaded)
      return false;

    // the click kept from bullet time / boost until let go (Y is the MARK's, kept by it until let go)
    g_chordTaking = true;
    return vrForeignMenuToggleDrivables(str::format("Y + the right stick's click (both grips held, ", order, ")").c_str());
  }

}
