#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_own_tank.h"   // 06/12: the body hidden in our tanks (no never-drawn warning then)
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_menu_capture.h"
#include "vr_pipboy_glass.h"

namespace dxvk {

  namespace {

    using Clock            = std::chrono::steady_clock;
    using AssignFn         = void* (__thiscall*)(void* pointer, void* object);
    using GetPropertyFn    = uint8_t* (__thiscall*)(void* object, uint32_t type);
    using TextureManagerFn = void* (__cdecl*)();
    using BorrowFn         = void* (__thiscall*)(void* manager, void* renderer, uint32_t type,
      uint32_t a, uint32_t b, uint32_t c);
    using ReturnFn         = void  (__thiscall*)(void* manager, void* texture);

    // BSRenderedTexture: its NiRenderedTexture (BSRenderedTexture::GetTexture(0), @fnv 0x004bc320)
    constexpr uintptr_t RenderedTextureTexture = 0x30;
    // BSShaderNoLightingProperty: the base map, NiPointer<NiTexture>, and BSShaderProperty::iLastRenderPassState, which
    // the game's SetBaseMap (@fnv 0x00438230) clears with it so that the passes are chosen again for the new texture
    constexpr uintptr_t NoLightingBaseMap      = 0x60;
    constexpr uintptr_t ShaderLastPassState    = 0x38;

    // The screen is some 13 levels below the first-person root (Bip01 ... L ForeTwist, PipBoyArm, pipboyscreen)
    constexpr uint32_t  SearchDepth = 32;

    // The open Pip-Boy's image is kept only once it has been open this long: its menus fade in and its screen flashes
    // when it opens
    constexpr float     KeepAfter = 0.35f;

    // Eye passes with the image set and never bound before that is logged
    constexpr uint32_t  NeverDrawnPasses = 180;

    enum class Reason {
      None,
      Shown,
      Off,
      Failed,
      NoImage,
      LiveScreen,
      NotInGame,
      NoScreen,
      Original,
    };

    struct Glass {
      std::atomic<bool>  enabled { true };
      bool               checked   = false;
      bool               available = false;
      bool               copySet   = false;
      bool               validated = false;
      bool               failed    = false;
      bool               loggedNoTarget = false;
      bool               loggedCopyFailed = false;
      VrGameStateKind    state     = VrGameStateKind::Unknown;

      // The open Pip-Boy
      bool               open      = false;
      Clock::time_point  openedAt  = { };
      uint32_t           copies    = 0;

      // The kept image: a rendered texture of the interface's kind borrowed from the game (a reference held)
      void*              texture   = nullptr;
      bool               hasFrame  = false;

      // The first-person pass: the screen's shader property while it shows the image, its own base map meanwhile
      uint8_t*           property  = nullptr;
      void*              saved     = nullptr;

      // Diagnostics of a closed time
      Reason             reason    = Reason::None;
      uint32_t           passes    = 0;
      bool               warnedNeverDrawn = false;
    };

    Glass g;

    // 12/11: the screen's texture while a held Pip-Boy closes (the menu's swapped for the closed glass's)
    using SetScreenTextureFn = void (__fastcall*)(void* menu, void* unused, void* texture);
    bool     g_quiet         = false;
    bool     g_quietTried    = false;
    bool     g_quietHooked   = false;
    bool     g_quietSwapping = false;
    uint32_t g_quietDraws    = 0;
    uint32_t g_quietLogs     = 0;

    void* closedGlassImage();
    bool  steadyScreen();

    // 13/11: the open screen as the closed glass (opaque), and the held Pip-Boy kept as the game has it
    using SetBlendingFn = void (__fastcall*)(void* property, void* unused, uint32_t enable);
    constexpr uintptr_t OpenScreenBlendCallSite = 0x008765BF;   // Main_DrawWorld_RenderedMenu: q->SetAlphaBlending(1)
    constexpr uintptr_t AlphaSetBlending        = 0x0049ED90;   // NiAlphaProperty::SetAlphaBlending (thiscall, bool)

    struct ScreenGate {
      bool        opaqueOpen   = true;
      bool        matchGlass   = true;
      bool        newOnHeld    = false;
      bool        held         = false;
      bool        wornSet      = false;
      std::string model;
      bool        blendTried   = false;
      bool        blendHooked  = false;
      uint32_t    blendLogs    = 0;
      bool        lastOpaque   = false;
      bool        lastSet      = false;
    };

    ScreenGate g_gate;

    bool newScreen() {
      return !g_gate.held || g_gate.newOnHeld;
    }

    void __fastcall openScreenBlendHook(void* property, void* unused, uint32_t enable) {
      // Only the Pip-Boy's own screen (the console's terminal and the character creation's mirror draw through here too)
      void* current = reinterpret_cast<void* (__cdecl*)()>(VrGame::GetCurrentRenderedMenu)();
      void* pipBoy  = reinterpret_cast<void* (__cdecl*)()>(VrGame::GetPipBoy)();
      bool  isPip   = current && current == pipBoy;
      bool  opaque  = (enable & 0xFF) && g_gate.opaqueOpen && newScreen() && isPip;

      if (isPip && (!g_gate.lastSet || opaque != g_gate.lastOpaque) && g_gate.blendLogs < 40) {
        g_gate.blendLogs++;
        Logger::info(opaque
          ? str::format("VR: Pip-Boy screen: the open menu drawn OPAQUE on the glass, as the closed glass is (the game adds it, SRCALPHA+ONE, onto screen.dds: washed out, teal); model '", g_gate.model, "'")
          : str::format("VR: Pip-Boy screen: the open menu drawn as the game has it (added onto the glass) - ",
              !g_gate.opaqueOpen ? "d3d9.vrPipBoyOpenScreenOpaque = False" : !newScreen() ? "a held Pip-Boy: the original screen" : "the game asked no blending",
              "; model '", g_gate.model, "'"));
      }

      if (isPip) {
        g_gate.lastSet    = true;
        g_gate.lastOpaque = opaque;
      }

      reinterpret_cast<SetBlendingFn>(AlphaSetBlending)(property, nullptr, opaque ? 0u : enable);
    }

    void installOpenScreenBlend() {
      if (g_gate.blendTried)
        return;

      g_gate.blendTried  = true;
      g_gate.blendHooked = VrGameMemory::callsTo(OpenScreenBlendCallSite, AlphaSetBlending)
        && VrGameMemory::redirectCall(OpenScreenBlendCallSite, AlphaSetBlending, reinterpret_cast<const void*>(&openScreenBlendHook));

      Logger::info(g_gate.blendHooked
        ? str::format("VR: Pip-Boy screen: the open screen's blending call (0x008765BF) hooked: ", g_gate.opaqueOpen
            ? "the open menu drawn opaque like the closed glass (d3d9.vrPipBoyOpenScreenOpaque = True)" : "left as the game has it (d3d9.vrPipBoyOpenScreenOpaque = False)")
        : std::string("VR: Pip-Boy screen: the open screen's blending call (0x008765BF) not found as expected (another plugin's?): the open menu is added onto the glass as the game has it"));
    }

    // 13/11: screen texture calls for a menu other than the Pip-Boy (our VR console's terminal draws through the same
    // Main_DrawWorld_RenderedMenu), logged once per run of them
    bool     g_otherMenuRun  = false;
    uint32_t g_otherMenuLogs = 0;

    void __fastcall screenTextureHook(void* menu, void* unused, void* texture) {
      // 13/11 (user, print 142: "why is the Pip-Boy menu showing on the console?"; the log: "The console is shown on the
      // game's terminal" then "Pip-Boy: opening or closing: its screen shows the last image kept", 4792 draws swapped):
      // the console's drawEye calls Main_DrawWorld_RenderedMenu with its terminal as the current rendered menu and its own
      // texture as InterfaceFxTexture, the Pip-Boy closed (state 0) = "opening or closing" for steadyScreen: the
      // console's screen was given the Pip-Boy glass's image. Only the Pip-Boy's own screen is ever swapped
      void* pipBoy = reinterpret_cast<void* (__cdecl*)()>(VrGame::GetPipBoy)();

      if (!menu || menu != pipBoy) {
        if (!g_otherMenuRun && g_otherMenuLogs < 30) {
          g_otherMenuLogs++;
          Logger::info(str::format("VR: Pip-Boy: the screen texture call (0x00876606) is for another rendered menu (0x", std::hex,
            reinterpret_cast<uintptr_t>(menu), ", the Pip-Boy is 0x", reinterpret_cast<uintptr_t>(pipBoy), std::dec,
            ": the VR console's terminal or a world terminal): its own texture (0x", std::hex, reinterpret_cast<uintptr_t>(texture),
            std::dec, ") kept, never the Pip-Boy glass's image (0x", std::hex, reinterpret_cast<uintptr_t>(closedGlassImage()),
            std::dec, ", shown only on the Pip-Boy's 'pipboyscreen')"));
        }

        g_otherMenuRun = true;
        reinterpret_cast<SetScreenTextureFn>(VrGame::RenderedMenuSetScreenTexture)(menu, nullptr, texture);
        return;
      }

      g_otherMenuRun = false;

      // 12/11 (user: "the Pip-Boy screen keeps turning off and on; it should stay lit"): worn on the wrist too, while the
      // real menu fades in (its first KeepAfter s) and while it fades out (closing), the screen keeps the last image
      bool steady = !g_quiet && texture && steadyScreen();

      if ((g_quiet || steady) && texture) {
        void* image = closedGlassImage();

        if (!g_quietSwapping && g_quietLogs < 30) {
          g_quietLogs++;
          Logger::info(str::format(steady ? "VR: Pip-Boy: opening or closing: its screen shows " : "VR: Pip-Boy (held): closing: its screen shows ",
            image ? "the last image kept (the glass)" : "the game's closed screen", steady ? ", not the menu fading in or out (no blink)" : " at once, not the menu fading out"));
        }

        g_quietSwapping = true;
        g_quietDraws++;
        texture = image;
      } else if (g_quietSwapping && texture) {
        g_quietSwapping = false;
        if (g_quietLogs < 60) {
          g_quietLogs++;
          Logger::info(str::format("VR: Pip-Boy: the menu's screen swapped for the kept image in ", g_quietDraws, " draw(s) while it opened or closed"));
        }
        g_quietDraws = 0;
      }

      reinterpret_cast<SetScreenTextureFn>(VrGame::RenderedMenuSetScreenTexture)(menu, nullptr, texture);
    }

    template<typename T>
    T& field(void* object, uintptr_t offset) {
      return *reinterpret_cast<T*>(static_cast<uint8_t*>(object) + offset);
    }

    template<typename Fn>
    Fn game(uintptr_t address) {
      return reinterpret_cast<Fn>(address);
    }

    uint8_t* interfaceManager() {
      return *reinterpret_cast<uint8_t* const*>(VrGame::InterfaceManager);
    }

    uint32_t pipBoyState(uint8_t* manager) {
      return manager ? field<uint32_t>(manager, VrGame::InterfacePipBoyState) : 0;
    }

    bool readablePointer(const void* object, uintptr_t offset) {
      return object && VrGameMemory::readable(reinterpret_cast<uintptr_t>(object) + offset, sizeof(uintptr_t));
    }

    /// The NiTexture of a BSRenderedTexture
    void* niTextureOf(void* rendered) {
      return readablePointer(rendered, RenderedTextureTexture) ? field<void*>(rendered, RenderedTextureTexture) : nullptr;
    }

    /// Its Direct3D texture: NiTexture's renderer data, NiDX9TextureData's texture (as the terminal keyboard reads it)
    IDirect3DTexture9* d3dOf(void* rendered) {
      void* texture = niTextureOf(rendered);
      void* data    = readablePointer(texture, VrGame::TextureRendererData) ? field<void*>(texture, VrGame::TextureRendererData) : nullptr;

      return readablePointer(data, VrGame::TextureDataD3DTexture) ? field<IDirect3DTexture9*>(data, VrGame::TextureDataD3DTexture) : nullptr;
    }

    // 12/11 (user approved: "the Pip-Boy's 1280x959 texture created once"): BSTextureManager::BorrowRenderedTexture
    // (@fnv 0x00b6e110) pools only the types 43, 17, 9, 22 and 19 and its Return (@fnv 0x00b6da10) keeps no other: every
    // borrow of another type makes a NEW render target. FORenderedMenu::Render (@fnv 0x007fba00), with no target
    // supplied (FORenderedTerminal::Draw passes none: the real Pip-Boy each frame it is open, our always-on draw each
    // time), borrows one of type 49 for each draw; TESMain_UpdateOffscreenInterface (@fnv 0x00871a50) borrows the
    // Pip-Boy's interface texture (type 45) whenever it has none. Those two calls are given ONE texture each, made once
    // (at the first loading screen, else the first use) and kept for the session: they are used and done with inside
    // the call that borrows them, one draw at a time
    constexpr uintptr_t RenderedMenuRender   = 0x007FBA00;
    constexpr uintptr_t UpdateOffscreenIface = 0x00871A50;
    constexpr uint32_t  MenuSwapTextureType  = 49;
    using BorrowHookFn = void* (__fastcall*)(void* manager, void* unused, void* renderer, uint32_t type, uint32_t a, uint32_t b, uint32_t c);

    struct OnceTexture {
      void*    texture = nullptr;
      uint32_t served  = 0;
      bool     logged  = false;
    };

    OnceTexture g_once49, g_once45;
    bool        g_onceTried    = false;
    uint32_t    g_onceSites    = 0;
    bool        g_onceAtLoad   = false;

    void logOnce(OnceTexture& once, uint32_t type, const char* when) {
      if (once.logged || !once.texture)
        return;

      once.logged = true;
      D3DSURFACE_DESC desc = { };
      IDirect3DTexture9* d3d = d3dOf(once.texture);

      if (!d3d || FAILED(d3d->GetLevelDesc(0, &desc)))
        desc = { };

      Logger::info(str::format("VR: Pip-Boy texture created once (", desc.Width, "x", desc.Height, ") at ", when, " (type ", type,
        type == MenuSwapTextureType ? ": the menu's draw target, borrowed by each draw of the Pip-Boy's menu" : ": the Pip-Boy's interface texture",
        "), kept and lent again"));
    }

    void* makeOnce(OnceTexture& once, void* manager, void* renderer, uint32_t type) {
      if (!once.texture && manager && renderer) {
        void* made = game<BorrowFn>(VrGame::BorrowRenderedTexture)(manager, renderer, type, 0, 0, 0);

        if (made)
          game<AssignFn>(VrGame::NiPointerAssign)(&once.texture, made);
      }

      return once.texture;
    }

    void* __fastcall onceBorrowHook(void* manager, void* unused, void* renderer, uint32_t type, uint32_t a, uint32_t b, uint32_t c) {
      OnceTexture* once = b ? nullptr : type == MenuSwapTextureType ? &g_once49 : type == VrGame::InterfaceFxTextureType ? &g_once45 : nullptr;

      if (!once)
        return game<BorrowFn>(VrGame::BorrowRenderedTexture)(manager, renderer, type, a, b, c);

      if (!once->texture) {
        void* made = game<BorrowFn>(VrGame::BorrowRenderedTexture)(manager, renderer, type, a, b, c);

        if (!made)
          return nullptr;

        game<AssignFn>(VrGame::NiPointerAssign)(&once->texture, made);
        logOnce(*once, type, "its first use");
      }

      once->served++;
      return once->texture;
    }

    void installOnceTextures() {
      if (g_onceTried)
        return;

      g_onceTried = true;

      struct Range { uintptr_t from; uint32_t length; const char* name; };
      const Range ranges[] = {
        { RenderedMenuRender,   0x300, "FORenderedMenu::Render (type 49 each draw)" },
        { UpdateOffscreenIface, 0x180, "UpdateOffscreenInterface (type 45)" },
      };

      for (const Range& r : ranges) {
        uintptr_t site = 0;

        for (uint32_t i = 0; i < r.length && !site; i++) {
          if (VrGameMemory::readable(r.from + i, 5) && *reinterpret_cast<const uint8_t*>(r.from + i) == 0xE8
           && VrGameMemory::callsTo(r.from + i, VrGame::BorrowRenderedTexture))
            site = r.from + i;
        }

        bool hooked = site && VrGameMemory::redirectCall(site, VrGame::BorrowRenderedTexture, reinterpret_cast<const void*>(&onceBorrowHook));
        g_onceSites += hooked ? 1 : 0;
        Logger::info(hooked ? str::format("VR: Pip-Boy texture: the borrow in ", r.name, " at 0x", std::hex, site, " lent one texture made once")
                            : str::format("VR: Pip-Boy texture: no borrow call found in ", r.name, " (another plugin's?): it makes a new texture each time, as the game has it"));
      }
    }

    bool supported() {
      struct Prologue {
        uintptr_t      address;
        const uint8_t* bytes;
        size_t         size;
      };

      const Prologue prologues[] = {
        { VrGame::GetTextureManager,     VrGame::GetTextureManagerBytes,        sizeof(VrGame::GetTextureManagerBytes) },
        { VrGame::BorrowRenderedTexture, VrGame::BorrowRenderedTexturePrologue, sizeof(VrGame::BorrowRenderedTexturePrologue) },
        { VrGame::ReturnRenderedTexture, VrGame::ReturnRenderedTexturePrologue, sizeof(VrGame::ReturnRenderedTexturePrologue) },
        { VrGame::NiPointerAssign,       VrGame::NiPointerAssignPrologue,       sizeof(VrGame::NiPointerAssignPrologue) },
        { VrGame::ObjectGetProperty,     VrGame::ObjectGetPropertyPrologue,     sizeof(VrGame::ObjectGetPropertyPrologue) },
      };

      for (const auto& prologue : prologues) {
        if (!VrGameMemory::matches(prologue.address, prologue.bytes, prologue.size))
          return false;
      }

      return VrGameMemory::readable(VrGame::InterfaceManager, sizeof(uintptr_t))
          && VrGameMemory::readable(VrGame::InterfaceFxTexture, sizeof(uintptr_t))
          && VrGameMemory::readable(VrGame::Renderer, sizeof(uintptr_t))
          && VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t));
    }

    float secondsSince(Clock::time_point at) {
      return std::chrono::duration<float>(Clock::now() - at).count();
    }

    bool borrow() {
      void* renderer = *reinterpret_cast<void* const*>(VrGame::Renderer);
      void* textures = game<TextureManagerFn>(VrGame::GetTextureManager)();
      void* borrowed = textures && renderer ? game<BorrowFn>(VrGame::BorrowRenderedTexture)(textures, renderer,
        VrGame::InterfaceFxTextureType, 0, 0, 0) : nullptr;

      if (!borrowed) {
        if (!g.loggedNoTarget)
          Logger::warn("VR: Pip-Boy glass: no texture could be borrowed from the game to keep the image in");

        g.loggedNoTarget = true;
        return false;
      }

      game<AssignFn>(VrGame::NiPointerAssign)(&g.texture, borrowed);
      return true;
    }

    void giveBack() {
      if (!g.texture)
        return;

      void* textures = game<TextureManagerFn>(VrGame::GetTextureManager)();

      if (textures)
        game<ReturnFn>(VrGame::ReturnRenderedTexture)(textures, g.texture);

      game<AssignFn>(VrGame::NiPointerAssign)(&g.texture, nullptr);
      g.hasFrame = false;
    }

    /**
     * \brief The menu's image, as the game has just drawn it (UpdateOffscreenInterface)
     */
    void keep(IDirect3DSurface9* menu, const RECT&) {
      if (!g.enabled || g.failed || !menu || !g.open)
        return;

      // 13/11: a held Pip-Boy (the 2500) keeps the game's own screen (no image kept from it for the glass)
      if (!newScreen())
        return;

      // Its last frames before it closes are kept: the menus fade only once the close is asked (state 4)
      if (pipBoyState(interfaceManager()) != 3 || secondsSince(g.openedAt) < KeepAfter)
        return;

      // The texture the menu was drawn into (only compared)
      IDirect3DTexture9* container = nullptr;

      if (FAILED(menu->GetContainer(__uuidof(IDirect3DTexture9), reinterpret_cast<void**>(&container))))
        container = nullptr;

      IDirect3DTexture9* drawn = container;

      if (container)
        container->Release();

      // Checked once: the target the menu is drawn into is the interface texture the open screen is drawn with (so the
      // reading of a rendered texture's Direct3D texture is right, and the image is the screen's, whole)
      if (!g.validated) {
        void* interfaceTexture = *reinterpret_cast<void* const*>(VrGame::InterfaceFxTexture);
        IDirect3DTexture9* expected = d3dOf(interfaceTexture);

        if (!expected || expected != drawn) {
          g.failed = true;
          Logger::warn(str::format("VR: Pip-Boy glass: the menu was drawn into ", drawn ? "a texture" : "no texture",
            " other than the screen's interface texture (", interfaceTexture ? (expected ? "found" : "unread") : "none",
            "): the closed glass keeps the game's look"));
          return;
        }

        g.validated = true;
        Logger::info("VR: Pip-Boy glass: the menu's target is the open screen's interface texture (checked)");
      }

      if (!g.texture && !borrow())
        return;

      IDirect3DTexture9* target = d3dOf(g.texture);

      // Ours is never the one the game draws its menu into (a texture of the pool lent twice)
      if (target && target == drawn) {
        g.failed = true;
        Logger::warn("VR: Pip-Boy glass: the borrowed texture is the one the menu is drawn into, given back; the closed glass keeps the game's look");
        giveBack();
        return;
      }

      IDirect3DSurface9* surface = nullptr;
      IDirect3DDevice9*  device  = nullptr;
      D3DSURFACE_DESC from = { };
      D3DSURFACE_DESC to   = { };
      bool copied = false;

      if (target && SUCCEEDED(target->GetSurfaceLevel(0, &surface)) && surface
       && SUCCEEDED(menu->GetDesc(&from)) && SUCCEEDED(surface->GetDesc(&to))
       && SUCCEEDED(menu->GetDevice(&device)) && device) {
        // The same kind of texture: the same size and format, copied pixel for pixel; scaled whole otherwise
        bool same = from.Width == to.Width && from.Height == to.Height && from.Format == to.Format;
        copied = SUCCEEDED(device->StretchRect(menu, nullptr, surface, nullptr, same ? D3DTEXF_NONE : D3DTEXF_LINEAR));
      }

      if (device)
        device->Release();

      if (surface)
        surface->Release();

      if (!copied) {
        if (!g.loggedCopyFailed)
          Logger::warn(str::format("VR: Pip-Boy glass: the open Pip-Boy's image could not be kept (",
            target ? "the copy failed" : "the kept texture has no Direct3D texture", ")"));

        g.loggedCopyFailed = true;
        return;
      }

      g.hasFrame = true;

      if (g.copies++ == 0) {
        Logger::info(str::format("VR: Pip-Boy glass: the open Pip-Boy's image (", from.Width, "x", from.Height,
          ", format ", uint32_t(from.Format), ") is kept for the closed glass (into ", to.Width, "x", to.Height,
          ", format ", uint32_t(to.Format), "), from ", secondsSince(g.openedAt), " s after it opened"));
      }
    }

    /// The open screen's geometry in the first-person model, and its shader property
    uint8_t* screenProperty() {
      uint8_t* player = *reinterpret_cast<uint8_t* const*>(VrGame::Player);
      uint8_t* root   = player ? field<uint8_t*>(player, VrGame::PlayerFirstPersonRoot) : nullptr;

      if (!root)
        return nullptr;

      // As FOPipboyManager::OnMenuOpen (@fnv 0x007f8ba0): the first child of "pipboyscreen", else "pipboyscreen:0"
      uintptr_t screen   = vrFindGameObject(reinterpret_cast<uintptr_t>(root), VrGame::PipBoyScreenNodeName, SearchDepth);
      uintptr_t node     = screen ? vrGameAsNode(screen) : 0;
      uintptr_t geometry = 0;

      if (node) {
        auto children = *reinterpret_cast<const uintptr_t* const*>(node + VrGame::NodeChildren);
        auto count    = *reinterpret_cast<const uint16_t*>(node + VrGame::NodeChildCount);
        geometry = children && count ? children[0] : 0;
      }

      if (!geometry)
        geometry = vrFindGameObject(reinterpret_cast<uintptr_t>(root), VrGame::PipBoyScreenNodeAltName, SearchDepth);

      // A geometry, not a node
      if (!geometry || vrGameAsNode(geometry))
        return nullptr;

      uint8_t* property = game<GetPropertyFn>(VrGame::ObjectGetProperty)(reinterpret_cast<void*>(geometry), VrGame::ShadePropertyType);
      return readablePointer(property, NoLightingBaseMap) ? property : nullptr;
    }

    /// A closed time ends: how often the image was drawn
    void logPeriod() {
      if (!g.passes)
        return;

      Logger::info(str::format("VR: Pip-Boy glass: the last image was on the closed glass for ", g.passes,
        " eye passes, its texture drawn ", g_vrGlassBinds, " times"));

      g.passes = 0;
      g_vrGlassBinds = 0;
      g.warnedNeverDrawn = false;
    }

    void note(Reason reason) {
      if (reason == g.reason)
        return;

      if (g.reason == Reason::Shown)
        logPeriod();

      g.reason = reason;

      switch (reason) {
        case Reason::Shown:
          Logger::info("VR: Pip-Boy glass: the closed glass shows the last image of the open Pip-Boy");
          break;
        case Reason::Off:
          Logger::info("VR: Pip-Boy glass: off in the VR menu, the closed glass is the game's");
          break;
        case Reason::Failed:
          Logger::info("VR: Pip-Boy glass: the image cannot be kept, the closed glass is the game's");
          break;
        case Reason::NoImage:
          Logger::info("VR: Pip-Boy glass: no image yet (the Pip-Boy not open since the game was loaded), the closed glass is the game's");
          break;
        case Reason::LiveScreen:
          Logger::info("VR: Pip-Boy glass: the Pip-Boy's menu is drawn, its live screen shows");
          break;
        case Reason::NotInGame:
          Logger::info("VR: Pip-Boy glass: not in the game (loading or main menu), the closed glass is the game's");
          break;
        case Reason::NoScreen:
          Logger::info("VR: Pip-Boy glass: the screen 'pipboyscreen' was not found in the first-person model, the closed glass is the game's");
          break;
        case Reason::Original:
          Logger::info(str::format("VR: Pip-Boy glass: the Pip-Boy worn ('", g_gate.model, "') is held: its screen is the game's, as before the glass (d3d9.vrPipBoyNewScreenOnHeld = True gives it the glass)"));
          break;
        case Reason::None:
          break;
      }
    }

  }


  namespace {
    // The closed glass's image (null: the game's default screen)
    void* closedGlassImage() {
      return g.enabled && !g.failed && g.hasFrame && g.texture && newScreen() ? niTextureOf(g.texture) : nullptr;
    }

    // 12/11 (user: "the screen keeps turning off and on"): the real menu not fully shown (opening, its first KeepAfter s
    // open while its menus fade in, closing): the screen keeps the last image, if there is one
    bool steadyScreen() {
      if (!closedGlassImage())
        return false;

      uint32_t state = pipBoyState(interfaceManager());
      return state != 3 || !g.open || secondsSince(g.openedAt) < KeepAfter;
    }
  }


  bool vrPipBoyGlassHasImage() {
    return closedGlassImage() != nullptr;
  }


  void vrPipBoyGlassConfigure(bool opaqueOpen, bool matchGlass, bool newScreenOnHeld) {
    g_gate.opaqueOpen = opaqueOpen;
    g_gate.matchGlass = matchGlass;
    g_gate.newOnHeld  = newScreenOnHeld;
    Logger::info(str::format("VR: Pip-Boy screen: the open menu ", opaqueOpen ? "opaque like the closed glass" : "added onto the glass (the game's)",
      " (d3d9.vrPipBoyOpenScreenOpaque = ", opaqueOpen ? "True" : "False", "); its image effect ", matchGlass
      ? "set to the always-on renderer's (d3d9.vrPipBoyOpenScreenMatchGlass = True)" : "the game's Pip-Boy one (d3d9.vrPipBoyOpenScreenMatchGlass = False)",
      "; a held Pip-Boy ", newScreenOnHeld ? "gets the new screen too" : "keeps the game's screen", " (d3d9.vrPipBoyNewScreenOnHeld = ",
      newScreenOnHeld ? "True" : "False", ")"));
  }


  void vrPipBoyGlassSetWorn(bool held, const char* model) {
    std::string name = model ? model : "";

    if (g_gate.wornSet && held == g_gate.held && name == g_gate.model)
      return;

    g_gate.wornSet = true;
    g_gate.held    = held;
    g_gate.model   = name;
    g_gate.lastSet = false;

    bool fresh = newScreen();
    Logger::info(str::format("VR: Pip-Boy screen: model '", name.empty() ? "(none yet)" : name, "' ", held ? "HELD" : "on the wrist",
      " -> ", fresh ? "the new screen (glass with the last image, always on, the open menu " : "the ORIGINAL screen (the game's: no glass image, no always-on, the open menu added as the game has it)",
      fresh ? (g_gate.opaqueOpen ? "opaque" : "added as the game has it") : "", fresh ? (g_gate.matchGlass ? ", its effect matched to the glass)" : ")") : ""));
  }


  bool vrPipBoyGlassNewScreen() {
    return newScreen();
  }


  bool vrPipBoyGlassMatchEffect() {
    return g_gate.matchGlass && newScreen();
  }


  void vrSetPipBoyGlassEnabled(bool enabled) {
    g.enabled = enabled;
  }


  void* vrPipBoyGlassLiveTarget(const char** why) {
    const char* reason = nullptr;

    if (!g.checked || !g.available)
      reason = "the glass's game functions were not found";
    else if (!g.enabled || !g.copySet)
      reason = "the closed glass is off (Tela fechada = Apagada)";
    else if (g.failed)
      reason = "the glass failed this session";
    else if (!newScreen())
      reason = "the Pip-Boy worn is held (its screen the game's: d3d9.vrPipBoyNewScreenOnHeld = False)";
    else if (!g.texture && !borrow())
      reason = "no texture could be borrowed for the glass";

    if (why)
      *why = reason;

    return reason ? nullptr : g.texture;
  }


  void vrPipBoyGlassLiveDrawn() {
    if (g.texture)
      g.hasFrame = true;
  }


  void* vrPipBoyGlassD3DOf(void* rendered) {
    return d3dOf(rendered);
  }


  void* vrPipBoyGlassShownD3D() {
    return closedGlassImage() ? d3dOf(g.texture) : nullptr;
  }


  void vrPipBoyGlassSetClosingQuiet(bool quiet) {
    if (!g_quietTried) {
      g_quietTried  = true;
      g_quietHooked = VrGameMemory::callsTo(VrGame::PipBoyScreenTextureCallSite, VrGame::RenderedMenuSetScreenTexture)
        && VrGameMemory::redirectCall(VrGame::PipBoyScreenTextureCallSite, VrGame::RenderedMenuSetScreenTexture,
             reinterpret_cast<const void*>(&screenTextureHook));
      Logger::info(g_quietHooked
        ? "VR: Pip-Boy: the screen's texture call (0x00876606) hooked: a held Pip-Boy closing shows the closed screen at once"
        : "VR: Pip-Boy: the screen's texture call (0x00876606) not found as expected (another plugin's?): a held Pip-Boy closing shows its menu fading as the game has it");
    }

    if (quiet != g_quiet && g_quietHooked && g_quietLogs < 30) {
      Logger::info(quiet ? "VR: Pip-Boy (held): asked to close: its screen quiet until it has closed"
                         : "VR: Pip-Boy (held): closed (or open again): its screen the game's again");
      g_quietLogs++;
    }

    g_quiet = quiet && g_quietHooked;
  }


  void vrPipBoyGlassFrame(VrGameStateKind state) {
    if (!g.checked) {
      g.checked   = true;
      g.available = supported();

      if (!g.available)
        Logger::warn("VR: Pip-Boy glass: the game's functions were not found, the closed glass is the game's");
    }

    if (!g.available)
      return;

    // 12/11: the menu's draw target and the Pip-Boy's interface texture made once, at the first loading screen (behind
    // it), the glass's own too; lent again to every draw instead of a new one each time
    installOnceTextures();
    installOpenScreenBlend();

    if (!g_onceAtLoad && (state == VrGameStateKind::Loading || state == VrGameStateKind::InGame)) {
      void* renderer = *reinterpret_cast<void* const*>(VrGame::Renderer);
      void* textures = renderer ? game<TextureManagerFn>(VrGame::GetTextureManager)() : nullptr;
      // Tried again next frame without the game's renderer or texture manager yet
      g_onceAtLoad = textures != nullptr;
      const char* when = state == VrGameStateKind::Loading ? "load (behind the loading screen)" : "the first frame in the game";

      if (textures && g_onceSites) {
        makeOnce(g_once49, textures, renderer, MenuSwapTextureType);
        makeOnce(g_once45, textures, renderer, VrGame::InterfaceFxTextureType);
        logOnce(g_once49, MenuSwapTextureType, when);
        logOnce(g_once45, VrGame::InterfaceFxTextureType, when);
      }

      bool hadGlass = g.texture != nullptr;

      if (g.enabled && !g.failed && !g.texture && textures)
        borrow();

      if (!hadGlass && g.texture)
        Logger::info(str::format("VR: Pip-Boy glass: its texture made once at ", when, " (not at the first open)"));
    }

    bool enabled = g.enabled;

    if (enabled != g.copySet) {
      VrMenuCapture::setGlassCopy(enabled ? VrMenuCapture::CopyFn(&keep) : VrMenuCapture::CopyFn());
      g.copySet = enabled;

      if (!enabled && g.texture) {
        giveBack();
        Logger::info("VR: Pip-Boy glass: off, the kept image given back to the game");
      }
    }

    g.state = state;

    if ((state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu) && g.hasFrame) {
      g.hasFrame = false;
      Logger::info(str::format("VR: Pip-Boy glass: the kept image dropped (", state == VrGameStateKind::Loading
        ? "a loading screen" : "the main menu", ")"));
    }

    bool open = pipBoyState(interfaceManager()) == 3;

    if (open && !g.open) {
      g.open     = true;
      g.openedAt = Clock::now();
      g.copies   = 0;
    } else if (!open && g.open) {
      g.open = false;

      if (enabled && !g.failed && !g.copies) {
        Logger::info(str::format("VR: Pip-Boy glass: no image kept from this opening (open ", secondsSince(g.openedAt),
          " s, kept after ", KeepAfter, " s; ", g.hasFrame ? "the last one stays" : "none yet", ")"));
      }
    }
  }


  void vrPipBoyGlassBeginFirstPerson() {
    if (!g.available || g.property)
      return;

    uint8_t* manager = interfaceManager();
    uint32_t pipBoy  = pipBoyState(manager);
    bool     menu    = manager && field<uint8_t>(manager, VrGame::InterfaceInRenderedMenu);
    (void)menu;
    bool     inGame  = g.state != VrGameStateKind::Unknown && g.state != VrGameStateKind::Loading
                    && g.state != VrGameStateKind::MainMenu;

    Reason   reason   = Reason::Shown;
    uint8_t* property = nullptr;
    void*    image    = nullptr;

    if (!g.enabled)
      reason = Reason::Off;
    else if (!newScreen())
      reason = Reason::Original;
    else if (g.failed)
      reason = Reason::Failed;
    else if (!g.hasFrame || !g.texture)
      reason = Reason::NoImage;
    // Closed, or opening before its menu is drawn; the game's screen while the menu is drawn (open, closing)
    // 12/11 (user: "the screen keeps turning off and on"): the live screen only once the real menu is fully shown (open
    // past KeepAfter); opening, fading in and closing, the last image stays on the glass (no dark screen between)
    else if (pipBoy == 3 && !steadyScreen())
      reason = Reason::LiveScreen;
    else if (!inGame)
      reason = Reason::NotInGame;
    else if (!(image = niTextureOf(g.texture)))
      reason = Reason::Failed;
    else if (!(property = screenProperty()))
      reason = Reason::NoScreen;

    note(reason);

    if (reason != Reason::Shown)
      return;

    // As FORenderedMenu::SetScreenTexture sets the open screen's texture; the game's own put back after the pass
    void*& baseMap = field<void*>(property, NoLightingBaseMap);
    game<AssignFn>(VrGame::NiPointerAssign)(&g.saved, baseMap);
    game<AssignFn>(VrGame::NiPointerAssign)(&baseMap, image);
    field<int32_t>(property, ShaderLastPassState) = 0;

    g.property     = property;
    g_vrGlassWatch = d3dOf(g.texture);
    g.passes++;
  }


  void vrPipBoyGlassEndFirstPerson() {
    uint8_t* property = g.property;

    if (!property)
      return;

    g.property     = nullptr;
    g_vrGlassWatch = nullptr;

    game<AssignFn>(VrGame::NiPointerAssign)(&field<void*>(property, NoLightingBaseMap), g.saved);
    field<int32_t>(property, ShaderLastPassState) = 0;
    game<AssignFn>(VrGame::NiPointerAssign)(&g.saved, nullptr);

    if (!g.warnedNeverDrawn && g.passes >= NeverDrawnPasses && !g_vrGlassBinds && !vrOwnTankBodyHiddenNow()) {   // 06/12: hidden in a tank on purpose
      g.warnedNeverDrawn = true;
      Logger::warn(str::format("VR: Pip-Boy glass: the image was set on the screen for ", g.passes,
        " eye passes and never drawn (the closed screen is not drawn in the first-person pass, or hidden)"));
    }
  }

}
