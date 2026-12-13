// SPDX-License-Identifier: GPL-3.0-only
// 10/12 (settingsdump1012): one dump of the game's settings in use, the renderer's state and the loaded modules, written as log lines.
// Header-only and SHARED by two builds (the master copy is C:\src\fnv-re\settings-dump\settings_dump_core.h):
//   - FNVVR's d3d9.dll (C:\src\fnvvr-080\src\d3d9\vr\vr_settings_dump_core.h, wrapper vr_settings_dump.cpp, C++17, DXVK's Logger)
//   - the xNVSE plugin that runs beside the MODWVR host (C:\src\fnvvr-modwvr-addon\src\SettingsDumpCore.h, wrapper SettingsDump.cpp, C++20)
// Only reads memory (every address checked readable) and calls three game / D3D9 getters. The lines are the same in both logs so
// C:\src\fnv-re\comparar-settings.py can compare them. Line kinds (after the logger's own prefix):
//   SETTINGS-DUMP BEGIN id=N reason=R who=W game_seconds=S         SETTINGS-DUMP END id=N lines=L
//   SETTING <collection> <name:section>=<value>     (sorted by name; collections INI, INIPref, Renderer, Reg, GMST, FadeTable)
//   COLLECTION <collection> path=<file> count=<n>
//   RENDER <key>=<value>     EFFECT <name>=<on|off|absent>     PROC <key>=<value>
//   MODULE <name> size=<bytes on disk> image=<bytes mapped> ver=<a.b.c.d> plugin=<0|1> path=<full path>
//   GAMEFILE <name> size=<bytes>        INIFILE <path> size=<bytes>        INILINE <file> <n>: <text>
#pragma once

#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <d3d9.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace sdump {

  struct Env {
    std::function<void(const std::vector<std::string>&)> log;           // the lines, in order (one call per dump)
    std::function<bool(uintptr_t, size_t)>               readable;      // committed and readable
    std::function<void(std::vector<std::string>&)>       extra;         // lines the wrapper adds to the dump (may be empty)
    IDirect3DDevice9* device = nullptr;                                 // the wrapper's device, else found from the game's renderer
    std::string       who;                                              // "FNVVR" / "MODWVR-ADDON"
    std::string       hostModule;                                       // add-on: the host's DLL (its folder's ini files copied when pluginInis)
    bool              pluginInis = false;                               // copy the ini files of the host plugin's folder into the log
  };

  namespace detail {

    // Tests only: the game's data addresses moved (a test program cannot own them); 0 in the mods
#ifndef SDUMP_SHIFT
#define SDUMP_SHIFT 0
#endif

    // FalloutNV.exe 1.4.0.525 (decomp at C:\src\fnv-decomp: units.json symbols, SettingCollectionList::Get 0x005E0860, the map's Get 0x00853130)
    constexpr uintptr_t IniCollection      = 0x011F96A0 + SDUMP_SHIFT;   // g_pINISettingCollection (Fallout.ini)
    constexpr uintptr_t IniPrefCollection  = 0x011F35A0 + SDUMP_SHIFT;   // g_pINIPrefSettingCollection (FalloutPrefs.ini)
    constexpr uintptr_t RendererCollection = 0x011F35A4 + SDUMP_SHIFT;   // the RendererSettingCollection (0x0045D180)
    constexpr uintptr_t RegCollection      = 0x01204368 + SDUMP_SHIFT;   // the RegSettingCollection (0x00877950)
    constexpr uintptr_t GameCollection     = 0x011C8048 + SDUMP_SHIFT;   // GameSettingCollection::Instance (0x00404A70), a map
    constexpr uintptr_t ListAt             = 0x10C;        // a SettingCollectionList's BSSimpleList of Setting* (data +0, next +4); the map's start in the GMST collection
    constexpr uintptr_t FadeTable          = 0x011AD7B8 + SDUMP_SHIFT;   // float[11], BSFadeNode::OnVisible's
    constexpr uintptr_t ImageSpaceManager  = 0x011F91AC + SDUMP_SHIFT;   // pointer
    constexpr uintptr_t IsEffectActive     = 0x00B8B390;   // ImageSpaceManager::IsEffectActive, __thiscall(int)
    constexpr uintptr_t RefObjectCount     = 0x011F4400 + SDUMP_SHIFT;   // NiRefObject::ms_lObjectCount
    constexpr uintptr_t RendererPointers[] = { 0x011F9508, 0x011F4748 };   // the NiDX9Renderer's pointer
    constexpr uintptr_t DeviceOffsets[]    = { 0x288, 0x280, 0x28C };

    inline std::string fmt(const char* f, ...) {
      va_list args;
      va_start(args, f);
      va_list again;
      va_copy(again, args);
      int n = std::vsnprintf(nullptr, 0, f, args);
      va_end(args);
      std::string s(size_t(n > 0 ? n : 0), '\0');

      if (n > 0)
        std::vsnprintf(&s[0], size_t(n) + 1, f, again);

      va_end(again);
      return s;
    }

    inline std::string clean(std::string s) {
      for (char& c : s)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F)
          c = '?';
      return s;
    }

    inline std::string lower(std::string s) {
      for (char& c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
      return s;
    }

    struct Reader {
      const Env& env;

      bool ok(uintptr_t a, size_t n) const { return a >= 0x10000 && env.readable(a, n); }

      template<typename T> bool get(uintptr_t a, T& out) const {
        if (!ok(a, sizeof(T)))
          return false;
        std::memcpy(&out, reinterpret_cast<const void*>(a), sizeof(T));
        return true;
      }

      uint32_t u32(uintptr_t a, uint32_t otherwise = 0) const { uint32_t v; return get(a, v) ? v : otherwise; }

      // A C string of at most `max` characters (empty when unreadable)
      std::string text(uintptr_t a, size_t max = 200) const {
        std::string s;

        for (size_t i = 0; i < max; i++) {
          uintptr_t p = a + i;

          if (i == 0 || (p & 0xFFF) == 0) {
            if (!ok(p, 1))
              return s;
          }

          char c = *reinterpret_cast<const char*>(p);

          if (!c)
            return s;

          s.push_back(c);
        }

        return s;
      }
    };

    // --- the settings ----------------------------------------------------------------------------------------------------

    struct Entry { std::string name, value; };

    inline std::string valueOf(const Reader& r, uintptr_t setting, const std::string& name) {
      uint32_t raw = 0;

      if (!r.get(setting + 4, raw))
        return "?";

      char kind = name.empty() ? '?' : name[0];
      float f;

      switch (kind) {
        case 'b': return fmt("%u", raw & 0xFFu);
        case 'i': return fmt("%d", int32_t(raw));
        case 'u': return fmt("%u", raw);
        case 'f': std::memcpy(&f, &raw, 4); return std::isfinite(f) ? fmt("%.7g", double(f)) : std::string("nan");
        case 's':
        case 'S': return raw ? "\"" + clean(r.text(raw)) + "\"" : std::string("\"\"");
        default:  return fmt("0x%08X", raw);   // r, a (colours), unknown
      }
    }

    inline bool addSetting(const Reader& r, uintptr_t setting, std::vector<Entry>& out) {
      uint32_t namePtr;

      if (!r.get(setting + 8, namePtr) || !namePtr)
        return false;

      std::string name = r.text(namePtr, 120);

      if (name.size() < 2)
        return false;

      for (char c : name)
        if (static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) > 0x7E || c == '=')
          return false;

      out.push_back({ name, valueOf(r, setting, name) });
      return true;
    }

    // SettingCollectionList<Setting>: the BSSimpleList at +0x10C
    inline uint32_t walkList(const Reader& r, uintptr_t collection, std::vector<Entry>& out) {
      uintptr_t node = collection + ListAt;
      uint32_t count = 0;

      for (uint32_t n = 0; n < 20000 && node && r.ok(node, 8); n++) {
        uintptr_t setting = r.u32(node);
        uintptr_t next    = r.u32(node + 4);

        if (setting && r.ok(setting, 12) && addSetting(r, setting, out))
          count++;

        node = next;
      }

      return count;
    }

    // GameSettingCollection: a hash map at +0x10C (hash size +4, buckets +8, count +0xC; entries { next, key, data }); only render and
    // performance names (the rest are gameplay numbers)
    inline bool gameWanted(const std::string& name) {
      static const char* const words[] = {
        "grass", "lod", "shadow", "block", "grid", "specular", "tree", "split", "morph", "decal", "water", "fog", "light", "blur",
        "depth", "bloom", "hdr", "sunbeam", "imagespace", "cull", "fade", "texture", "mip", "aniso", "particle", "distant",
        "terrain", "occlu", "clip", "draw", "render", "shader", "postprocess", "effect", "fov", "ssao", "refract", "wind", "snow", "rain",
      };
      std::string l = lower(name);

      for (const char* w : words)
        if (l.find(w) != std::string::npos)
          return true;

      return false;
    }

    inline uint32_t walkMap(const Reader& r, uintptr_t collection, std::vector<Entry>& out, uint32_t& total) {
      uintptr_t map = collection + ListAt;
      uint32_t size = r.u32(map + 4), buckets = r.u32(map + 8), count = 0;
      total = r.u32(map + 0xC);

      if (!size || size > (1u << 20) || !buckets || !r.ok(buckets, size * 4ull))
        return 0;

      for (uint32_t i = 0; i < size; i++) {
        uintptr_t entry = r.u32(buckets + 4ull * i);

        for (uint32_t n = 0; entry && n < 200 && r.ok(entry, 12); n++) {
          uintptr_t setting = r.u32(entry + 8);
          std::vector<Entry> one;

          if (setting && r.ok(setting, 12) && addSetting(r, setting, one) && gameWanted(one[0].name)) {
            out.push_back(one[0]);
            count++;
          }

          entry = r.u32(entry);
        }
      }

      return count;
    }

    inline void settingLines(const Reader& r, std::vector<std::string>& L) {
      struct Source { const char* label; uintptr_t global; bool map; };
      static const Source sources[] = {
        { "INI", IniCollection, false }, { "INIPref", IniPrefCollection, false }, { "Renderer", RendererCollection, false },
        { "Reg", RegCollection, false }, { "GMST", GameCollection, true },
      };

      for (const Source& s : sources) {
        uintptr_t collection = r.u32(s.global);

        if (!collection || !r.ok(collection, ListAt + 16)) {
          L.push_back(fmt("COLLECTION %s path=- count=0 (not made yet)", s.label));
          continue;
        }

        std::vector<Entry> entries;
        uint32_t total = 0;
        uint32_t n = s.map ? walkMap(r, collection, entries, total) : walkList(r, collection, entries);
        std::string path = clean(r.text(collection + 4, 260));

        std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.name < b.name; });
        L.push_back(fmt("COLLECTION %s path=%s count=%u", s.label, path.empty() ? "-" : path.c_str(), n)
          + (s.map ? fmt(" of_game_settings=%u (render and performance names only)", total) : std::string()));

        for (const Entry& e : entries)
          L.push_back("SETTING " + std::string(s.label) + " " + e.name + "=" + e.value);
      }

      // The BSFadeNode fade table (what the vehicle mode and the MODWVR profile write at run time)
      if (r.ok(FadeTable, 44)) {
        for (uint32_t i = 0; i < 11; i++) {
          float f = 0.0f;
          r.get(FadeTable + 4ull * i, f);
          L.push_back(fmt("SETTING FadeTable fade[%u]=%s", i, std::isfinite(f) ? fmt("%.7g", double(f)).c_str() : "nan"));
        }
      }
    }

    // --- the renderer ----------------------------------------------------------------------------------------------------

    inline const char* formatName(uint32_t f) {
      switch (f) {
        case 21: return "A8R8G8B8";   case 22: return "X8R8G8B8";   case 23: return "R5G6B5";     case 25: return "A1R5G5B5";
        case 26: return "A4R4G4B4";   case 28: return "A8";         case 31: return "A2B10G10R10"; case 35: return "A16B16G16R16";
        case 36: return "A2R10G10B10"; case 71: return "D32";       case 73: return "D15S1";       case 75: return "D24S8";
        case 77: return "D24X8";      case 79: return "D24X4S4";    case 80: return "D16";         case 82: return "D32F_LOCKABLE";
        case 113: return "A16B16G16R16F"; case 111: return "R16F";  case 112: return "G16R16F";    case 114: return "R32F";
        case 116: return "A32B32G32R32F"; case 0x31545844: return "DXT1"; case 0x33545844: return "DXT3"; case 0x35545844: return "DXT5";
        case 0x34324644: return "DF24"; case 0x36314644: return "DF16"; case 0x5A544E49: return "INTZ"; case 0: return "UNKNOWN";
        default: return "other";
      }
    }

    inline std::string surfaceText(IDirect3DSurface9* s) {
      D3DSURFACE_DESC d = { };

      if (!s || FAILED(s->GetDesc(&d)))
        return "?";

      return fmt("%ux%u %s(%u) ms=%u q=%u pool=%u usage=0x%X", d.Width, d.Height, formatName(uint32_t(d.Format)), uint32_t(d.Format),
        uint32_t(d.MultiSampleType), uint32_t(d.MultiSampleQuality), uint32_t(d.Pool), uint32_t(d.Usage));
    }

    inline bool executable(uintptr_t a) {
      MEMORY_BASIC_INFORMATION m = { };
      return VirtualQuery(reinterpret_cast<const void*>(a), &m, sizeof(m)) && m.State == MEM_COMMIT
        && (m.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) && !(m.Protect & PAGE_GUARD);
    }

    // A COM device found from the game's renderer pointer, checked: the vtable's calls are code, GetCreationParameters answers with a window
    inline IDirect3DDevice9* validDevice(const Reader& r, uintptr_t candidate) {
      if (!candidate)
        return nullptr;

      uintptr_t vtable = r.u32(candidate);

      if (!vtable || !r.ok(vtable, 4 * 120))
        return nullptr;

      for (uint32_t slot : { 0u, 3u, 7u, 9u, 38u })
        if (!executable(r.u32(vtable + 4ull * slot)))
          return nullptr;

      auto* device = reinterpret_cast<IDirect3DDevice9*>(candidate);
      D3DDEVICE_CREATION_PARAMETERS cp = { };

      if (FAILED(device->GetCreationParameters(&cp)) || !cp.hFocusWindow || !IsWindow(cp.hFocusWindow))
        return nullptr;

      return device;
    }

    inline IDirect3DDevice9* gameDevice(const Reader& r, std::string& how) {
      for (uintptr_t global : RendererPointers) {
        uintptr_t renderer = r.u32(global);

        if (!renderer)
          continue;

        for (uintptr_t offset : DeviceOffsets) {
          if (!r.ok(renderer + offset, 4))
            continue;

          if (IDirect3DDevice9* d = validDevice(r, r.u32(renderer + offset))) {
            how = fmt("game renderer 0x%08X +0x%X", uint32_t(global), uint32_t(offset));
            return d;
          }
        }
      }

      how = "not found";
      return nullptr;
    }

    inline void rendererLines(const Reader& r, const Env& env, std::vector<std::string>& L) {
      std::string how;
      IDirect3DDevice9* gameDev = gameDevice(r, how);
      IDirect3DDevice9* dev = env.device ? env.device : gameDev;

      L.push_back(fmt("RENDER device=0x%08X via=%s game_renderer_device=0x%08X (%s)", uint32_t(uintptr_t(dev)), env.device ? "the wrapper" : "the game's renderer",
        uint32_t(uintptr_t(gameDev)), how.c_str()));

      if (dev) {
        D3DDEVICE_CREATION_PARAMETERS cp = { };
        D3DCAPS9 caps = { };
        D3DDISPLAYMODE mode = { };

        if (SUCCEEDED(dev->GetCreationParameters(&cp)))
          L.push_back(fmt("RENDER creation adapter=%u devtype=%u behavior=0x%X", uint32_t(cp.AdapterOrdinal), uint32_t(cp.DeviceType), uint32_t(cp.BehaviorFlags)));

        if (SUCCEEDED(dev->GetDeviceCaps(&caps)))
          L.push_back(fmt("RENDER caps max_anisotropy=%u max_texture=%ux%u pixel_shader=0x%08X vertex_shader=0x%08X max_simultaneous_rts=%u", uint32_t(caps.MaxAnisotropy),
            uint32_t(caps.MaxTextureWidth), uint32_t(caps.MaxTextureHeight), uint32_t(caps.PixelShaderVersion), uint32_t(caps.VertexShaderVersion), uint32_t(caps.NumSimultaneousRTs)));

        if (SUCCEEDED(dev->GetDisplayMode(0, &mode)))
          L.push_back(fmt("RENDER display_mode=%ux%u@%u format=%s", uint32_t(mode.Width), uint32_t(mode.Height), uint32_t(mode.RefreshRate), formatName(uint32_t(mode.Format))));

        L.push_back(fmt("RENDER available_texture_mem_mb=%u", uint32_t(dev->GetAvailableTextureMem() / (1024u * 1024u))));

        IDirect3DSwapChain9* chain = nullptr;
        D3DPRESENT_PARAMETERS pp = { };

        if (SUCCEEDED(dev->GetSwapChain(0, &chain)) && chain) {
          if (SUCCEEDED(chain->GetPresentParameters(&pp)))
            L.push_back(fmt("RENDER backbuffer=%ux%u format=%s count=%u ms=%u q=%u swap_effect=%u windowed=%d vsync_interval=0x%X auto_depth=%d depth_format=%s flags=0x%X",
              uint32_t(pp.BackBufferWidth), uint32_t(pp.BackBufferHeight), formatName(uint32_t(pp.BackBufferFormat)), uint32_t(pp.BackBufferCount), uint32_t(pp.MultiSampleType),
              uint32_t(pp.MultiSampleQuality), uint32_t(pp.SwapEffect), int(pp.Windowed), uint32_t(pp.PresentationInterval), int(pp.EnableAutoDepthStencil),
              formatName(uint32_t(pp.AutoDepthStencilFormat)), uint32_t(pp.Flags)));
          chain->Release();
        }

        for (uint32_t i = 0; i < 4; i++) {
          IDirect3DSurface9* s = nullptr;

          if (SUCCEEDED(dev->GetRenderTarget(i, &s)) && s) {
            L.push_back(fmt("RENDER render_target%u=%s", i, surfaceText(s).c_str()));
            s->Release();
          }
        }

        IDirect3DSurface9* ds = nullptr;

        if (SUCCEEDED(dev->GetDepthStencilSurface(&ds)) && ds) {
          L.push_back(fmt("RENDER depth_stencil=%s", surfaceText(ds).c_str()));
          ds->Release();
        }

        D3DVIEWPORT9 vp = { };

        if (SUCCEEDED(dev->GetViewport(&vp)))
          L.push_back(fmt("RENDER viewport=%ux%u at %u,%u", uint32_t(vp.Width), uint32_t(vp.Height), uint32_t(vp.X), uint32_t(vp.Y)));

        // The sampler states as the last draw left them (the game sets them per draw: the filter and anisotropy in use, not a setting)
        for (DWORD stage = 0; stage < 8; stage++) {
          DWORD mn = 0, mg = 0, mp = 0, an = 0, bias = 0;

          if (SUCCEEDED(dev->GetSamplerState(stage, D3DSAMP_MINFILTER, &mn)) && SUCCEEDED(dev->GetSamplerState(stage, D3DSAMP_MAGFILTER, &mg))
           && SUCCEEDED(dev->GetSamplerState(stage, D3DSAMP_MIPFILTER, &mp)) && SUCCEEDED(dev->GetSamplerState(stage, D3DSAMP_MAXANISOTROPY, &an))
           && SUCCEEDED(dev->GetSamplerState(stage, D3DSAMP_MIPMAPLODBIAS, &bias))) {
            float b;
            std::memcpy(&b, &bias, 4);
            L.push_back(fmt("RENDER sampler%u min=%u mag=%u mip=%u anisotropy=%u lod_bias=%.3f (last draw)", uint32_t(stage), uint32_t(mn), uint32_t(mg), uint32_t(mp), uint32_t(an), double(b)));
          } else {
            L.push_back(fmt("RENDER sampler%u unavailable", uint32_t(stage)));
            break;
          }
        }

        struct State { const char* name; D3DRENDERSTATETYPE type; };
        static const State states[] = { { "zenable", D3DRS_ZENABLE }, { "multisample_aa", D3DRS_MULTISAMPLEANTIALIAS }, { "srgb_write", D3DRS_SRGBWRITEENABLE },
          { "fog_enable", D3DRS_FOGENABLE }, { "alpha_test", D3DRS_ALPHATESTENABLE }, { "cull_mode", D3DRS_CULLMODE } };
        std::string line = "RENDER render_states(last draw)";

        for (const State& s : states) {
          DWORD v = 0;

          if (SUCCEEDED(dev->GetRenderState(s.type, &v)))
            line += fmt(" %s=%u", s.name, uint32_t(v));
        }

        L.push_back(line);
      }

      // The image space manager: what is on (HDR, bloom, blurs, depth of field ...)
      uintptr_t ism = r.u32(ImageSpaceManager);

      if (ism && r.ok(ism, 0x200)) {
        L.push_back(fmt("RENDER image_space_manager ready=%u active_end_of_frame_effects=%d last_effect=%d", r.u32(ism + 0x1E4) & 0xFFu, int32_t(r.u32(ism + 0x1E8)), int32_t(r.u32(ism + 0x1EC))));

        static const char* const names[34] = { "refraction", "bloom", "hdr", "cinematic", "depth_of_field", "depth_radial_blur", "radial_blur", "fullscreen_blur", "get_hit",
          "sunbeams", "interface", "vats_scan", "motion_blur", "volumetric_fog", "map", "menu_background", "blur3", "blur5", "blur7", "blur9", "blur11", "blur13", "blur15",
          "brightpass_blur3", "brightpass_blur5", "brightpass_blur7", "brightpass_blur9", "brightpass_blur11", "brightpass_blur13", "brightpass_blur15", "tv", "water_fft",
          "water_displacement", "noise" };
        static const uint8_t prologue[] = { 0x8B, 0x41, 0x08, 0x8B, 0x4C, 0x24, 0x04 };
        bool callable = r.ok(IsEffectActive, sizeof(prologue)) && std::memcmp(reinterpret_cast<const void*>(IsEffectActive), prologue, sizeof(prologue)) == 0;
        uintptr_t base = r.u32(ism + 8);

        for (int i = 0; i < 34; i++) {
          uintptr_t effect = base && r.ok(base + 4ull * i, 4) ? r.u32(base + 4ull * i) : 0;

          if (!effect) {
            L.push_back(fmt("EFFECT %s=absent", names[i]));
            continue;
          }

          if (!callable) {
            L.push_back(fmt("EFFECT %s=present", names[i]));
            continue;
          }

          using IsActiveFn = bool (__thiscall*)(void*, int);
          bool on = reinterpret_cast<IsActiveFn>(IsEffectActive)(reinterpret_cast<void*>(ism), i);
          L.push_back(fmt("EFFECT %s=%s", names[i], on ? "on" : "off"));
        }
      } else {
        L.push_back("RENDER image_space_manager=not made yet");
      }
    }

    // --- the process ---------------------------------------------------------------------------------------------------------

    inline void processLines(const Reader& r, std::vector<std::string>& L) {
      MEMORYSTATUSEX ms = { };
      ms.dwLength = sizeof(ms);

      if (GlobalMemoryStatusEx(&ms))
        L.push_back(fmt("PROC address_space_free_mb=%u of=%u physical_free_mb=%u", uint32_t(ms.ullAvailVirtual >> 20), uint32_t(ms.ullTotalVirtual >> 20), uint32_t(ms.ullAvailPhys >> 20)));

      PROCESS_MEMORY_COUNTERS_EX pmc = { };
      pmc.cb = sizeof(pmc);

      if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        L.push_back(fmt("PROC working_set_mb=%u private_mb=%u peak_working_set_mb=%u", uint32_t(pmc.WorkingSetSize >> 20), uint32_t(pmc.PrivateUsage >> 20), uint32_t(pmc.PeakWorkingSetSize >> 20)));

      SYSTEM_INFO si;
      GetSystemInfo(&si);
      L.push_back(fmt("PROC ni_ref_objects=%d logical_cpus=%u", int32_t(r.u32(RefObjectCount)), uint32_t(si.dwNumberOfProcessors)));
    }

    // --- modules and files -----------------------------------------------------------------------------------------------

    inline std::string fileVersion(const std::string& path) {
      static std::map<std::string, std::string> cache;
      auto it = cache.find(path);

      if (it != cache.end())
        return it->second;

      std::string result = "-";
      HMODULE h = LoadLibraryExA(path.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);

      if (h) {
        if (HRSRC res = FindResourceA(h, MAKEINTRESOURCEA(1), RT_VERSION)) {
          DWORD size = SizeofResource(h, res);

          if (HGLOBAL g = LoadResource(h, res)) {
            const uint8_t* p = static_cast<const uint8_t*>(LockResource(g));

            for (DWORD i = 0; p && i + 20 < std::min<DWORD>(size, 256); i += 4) {
              uint32_t sig;
              std::memcpy(&sig, p + i, 4);

              if (sig == 0xFEEF04BDu) {
                uint32_t ms, ls;
                std::memcpy(&ms, p + i + 8, 4);
                std::memcpy(&ls, p + i + 12, 4);
                result = fmt("%u.%u.%u.%u", ms >> 16, ms & 0xFFFF, ls >> 16, ls & 0xFFFF);
                break;
              }
            }
          }
        }

        FreeLibrary(h);
      }

      cache[path] = result;
      return result;
    }

    inline uint64_t fileSize(const std::string& path) {
      WIN32_FILE_ATTRIBUTE_DATA d = { };
      return GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &d) ? (uint64_t(d.nFileSizeHigh) << 32) | d.nFileSizeLow : 0;
    }

    inline std::string folderOf(const std::string& path) {
      size_t slash = path.find_last_of("\\/");
      return slash == std::string::npos ? std::string() : path.substr(0, slash);
    }

    inline void moduleLines(const Env& env, std::vector<std::string>& L, std::string& hostPath) {
      HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, GetCurrentProcessId());

      if (snap == INVALID_HANDLE_VALUE) {
        L.push_back("MODULE snapshot failed");
        return;
      }

      std::vector<std::string> lines;
      MODULEENTRY32 me = { };
      me.dwSize = sizeof(me);

      for (BOOL ok = Module32First(snap, &me); ok; ok = Module32Next(snap, &me)) {
        std::string path = me.szExePath, name = lower(me.szModule), lp = lower(path);
        bool plugin = lp.find("\\nvse\\plugins\\") != std::string::npos;

        if (!env.hostModule.empty() && name == lower(env.hostModule))
          hostPath = path;

        lines.push_back("MODULE " + name + fmt(" size=%llu image=%u ver=%s plugin=%d path=", (unsigned long long)fileSize(path), uint32_t(me.modBaseSize), fileVersion(path).c_str(), plugin ? 1 : 0) + clean(path));
      }

      CloseHandle(snap);
      std::sort(lines.begin(), lines.end());
      L.insert(L.end(), lines.begin(), lines.end());
    }

    inline void gameFileLines(std::vector<std::string>& L, std::string& exeFolder) {
      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      exeFolder = folderOf(exe);
      L.push_back(fmt("GAMEFILE exe=%s", clean(exe).c_str()));

      std::vector<std::string> names;

      for (const char* pattern : { "\\*.dll", "\\*.ini", "\\*.conf", "\\*.asi", "\\*.fx" }) {
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA((exeFolder + pattern).c_str(), &fd);

        if (h == INVALID_HANDLE_VALUE)
          continue;

        do {
          names.push_back(lower(fd.cFileName) + fmt(" size=%llu", (unsigned long long)((uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow)));
        } while (FindNextFileA(h, &fd));

        FindClose(h);
      }

      std::sort(names.begin(), names.end());
      names.erase(std::unique(names.begin(), names.end()), names.end());

      for (const std::string& n : names)
        L.push_back("GAMEFILE " + n);
    }

    inline void copyIni(const std::string& path, std::vector<std::string>& L) {
      L.push_back("INIFILE " + clean(path) + fmt(" size=%llu", (unsigned long long)fileSize(path)));
      FILE* f = std::fopen(path.c_str(), "rb");

      if (!f)
        return;

      std::string text;
      char buffer[4096];
      size_t n;

      while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0 && text.size() < (1u << 20))
        text.append(buffer, n);

      std::fclose(f);
      size_t slash = path.find_last_of("\\/");
      std::string file = lower(slash == std::string::npos ? path : path.substr(slash + 1));
      size_t pos = 0, lineNo = 0;

      while (pos <= text.size() && lineNo < 800) {
        size_t end = text.find('\n', pos);

        if (end == std::string::npos)
          end = text.size();

        std::string line = text.substr(pos, end - pos);

        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
          line.pop_back();

        lineNo++;

        if (!line.empty())
          L.push_back(fmt("INILINE %s %u: ", file.c_str(), uint32_t(lineNo)) + clean(line));

        pos = end + 1;
      }
    }

    // The ini files of the host plugin's folder (<plugins>\<stem>\*.ini, and the ones in <plugins> whose name holds the stem; the stem is the
    // host DLL's name, which comes from the add-on's own ini, never written in the source)
    inline void pluginIniLines(const std::string& hostPath, const std::string& exeFolder, std::vector<std::string>& L) {
      std::vector<std::string> folders;
      std::string stem, plugins;

      if (!hostPath.empty()) {
        plugins = folderOf(hostPath);
        size_t slash = hostPath.find_last_of("\\/");
        std::string file = slash == std::string::npos ? hostPath : hostPath.substr(slash + 1);
        stem = file.substr(0, file.find_last_of('.'));
      }

      if (plugins.empty())
        plugins = exeFolder + "\\Data\\NVSE\\Plugins";

      if (!stem.empty())
        folders.push_back(plugins + "\\" + stem);

      folders.push_back(plugins);
      std::vector<std::string> done;

      for (const std::string& folder : folders) {
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA((folder + "\\*.ini").c_str(), &fd);

        if (h == INVALID_HANDLE_VALUE) {
          L.push_back("INIFILE " + clean(folder) + "\\*.ini none found");
          continue;
        }

        do {
          std::string path = folder + "\\" + fd.cFileName;

          if (folder == plugins && !stem.empty() && lower(fd.cFileName).find(lower(stem)) == std::string::npos)
            continue;

          if (std::find(done.begin(), done.end(), lower(path)) != done.end())
            continue;

          done.push_back(lower(path));
          copyIni(path, L);
        } while (FindNextFileA(h, &fd));

        FindClose(h);
      }
    }

  }   // namespace detail


  // The whole dump as lines (for one log call)
  inline std::vector<std::string> collect(const Env& env, uint32_t id, const char* reason, double gameSeconds) {
    detail::Reader r { env };
    std::vector<std::string> L;
    L.push_back(detail::fmt("SETTINGS-DUMP BEGIN id=%u reason=%s who=%s game_seconds=%.1f", id, reason, env.who.c_str(), gameSeconds));
    detail::settingLines(r, L);
    detail::rendererLines(r, env, L);
    detail::processLines(r, L);

    if (env.extra)
      env.extra(L);

    std::string hostPath, exeFolder;
    detail::moduleLines(env, L, hostPath);
    detail::gameFileLines(L, exeFolder);

    if (env.pluginInis)
      detail::pluginIniLines(hostPath, exeFolder, L);

    L.push_back(detail::fmt("SETTINGS-DUMP END id=%u lines=%u", id, uint32_t(L.size() + 1)));
    return L;
  }

  // When to dump: 20 s and 60 s of play after entering the game (the main menu starts the count again), and 3 s into each ride in a vehicle
  class Scheduler {
  public:
    // inWorld: false in the main menu (the count starts again); inGame: the world runs (not a menu / loading); inVehicle: seated in one
    template<typename Dump>
    void frame(bool inWorld, bool inGame, bool inVehicle, float dt, Dump&& dump) {
      if (!inWorld) {
        m_played = 0.0; m_ride = 0.0; m_away = 0.0;
        m_done20 = m_done60 = m_rideDone = false;
        return;
      }

      if (!inGame)
        return;

      m_played += std::min(dt, 0.25f);

      if (!m_done20 && m_played >= 20.0) { m_done20 = true; run(dump, "t20"); }
      if (!m_done60 && m_played >= 60.0) { m_done60 = true; run(dump, "t60"); }

      if (inVehicle) {
        m_ride += std::min(dt, 0.25f);
        m_away = 0.0;

        if (!m_rideDone && m_ride >= 3.0) {
          m_rideDone = true;
          run(dump, "vehicle");
        }
      } else {
        m_away += std::min(dt, 0.25f);

        if (m_away > 2.0) {
          m_ride = 0.0;
          m_rideDone = false;
        }
      }
    }

    // A game is loaded or left (the add-on's messages): the counts start again (the dump ids go on)
    void restart() {
      m_played = 0.0; m_ride = 0.0; m_away = 0.0;
      m_done20 = m_done60 = m_rideDone = false;
    }

  private:
    template<typename Dump> void run(Dump& dump, const char* reason) {
      if (m_id >= 12)
        return;

      dump(++m_id, reason, m_played);
    }

    double   m_played = 0.0, m_ride = 0.0, m_away = 0.0;
    bool     m_done20 = false, m_done60 = false, m_rideDone = false;
    uint32_t m_id = 0;
  };

}
