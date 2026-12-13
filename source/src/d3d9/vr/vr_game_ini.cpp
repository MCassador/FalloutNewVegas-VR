#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_ini.h"
#include "vr_game_settings.h"

namespace dxvk {

  // 19/11: vr_fsr2.cpp (the game's images readable by shaders for FSR temporal)
  extern bool g_vrSampledAttachments;

  namespace {

    using StringFn = DWORD (WINAPI*)(LPCSTR section, LPCSTR key, LPCSTR fallback, LPSTR out, DWORD size, LPCSTR file);
    using IntFn    = UINT  (WINAPI*)(LPCSTR section, LPCSTR key, INT fallback, LPCSTR file);

    // FalloutNV.exe 1.4.0.525's imports of them (in .rdata, outside the code SteamStub decrypts)
    constexpr uintptr_t IniStringImport = 0x00FDF164;
    constexpr uintptr_t IniIntImport    = 0x00FDF0C4;

    struct Forced {
      const char* key;
      const char* value;
    };

    const Forced Settings[] = {
      // 27/10: crashed in an AI thread picking an actor's animations in a fight (0x0051E2EA from 0x00895701): off
      { "bUseThreadedAI",             "0" },
      { "bUseThreadedMorpher",        "1" },
      { "bUseThreadedBlood",          "1" },
      { "bUseThreadedParticleSystem", "1" },
      { "bMultiThreadAudio",          "1" },
      { "iNumHavokThreads",           "2" },
      { "bUseBackgroundFileLoader",   "1" },
      { "bBackgroundLoadLipFiles",    "1" },
      // 14/11 (recurring 10-30 s freezes in co-op on d3d4bdda1118, both players; main thread parked at WinMain's Sleep(50)
      // background-idle path, 0x0086B636): WinMain (main.cpp 0x0086A850) renders+simulates only when the flat window is the
      // foreground window OR a cell test runs OR the model loader is busy OR bAlwaysActive:General (Setting 0x011DEED8) is set.
      // In VR the flat window loses focus (SteamVR/Virtual Desktop overlay, a notification, the desktop) and the game idles,
      // so the headset and the co-op host both freeze until focus returns. bAlwaysActive keeps it running. Undo: bAlwaysActive=0.
      { "bAlwaysActive",              "1" },
      // 27/10 (user: the Pip-Boy's menus hard to read in the headset, the HD retexture only the device's): its screen's
      // blur, scanlines and flicker off, and the menus' scanlines and blur
      { "fBlurRadiusPipboy",          "0" },
      { "fBlurIntensityPipboy",       "0" },
      { "bEnableFlickerPipboy",       "0" },
      { "bEnableScanlinesPipboy",     "0" },
      { "bEnableScanlinesMenus",      "0" },
      { "fBlurRadiusMenus",           "0" },
    };

    StringFn              g_string = nullptr;
    IntFn                 g_int    = nullptr;
    std::atomic<uint32_t> g_answered { 0 };
    const char*           g_state  = "not tried";

    // 11/11 (user: "turn it on for me and my friend"): with New Vegas Co-op installed, both games load the same cells
    // around the player (uGridsToLoad 7, its cell buffer (7+1)^2 = 64), or one game has NPCs the other never loads.
    // d3d9.vrCoopGrids in dxvk.conf: the number (odd, 5-11; default 7, automatic with the co-op installed), 0 leaves the files' values
    bool                  g_threadsOff = false;
    int                   g_grids      = 7;
    std::string           g_folder;
    int                   g_coop       = -1;      // New Vegas Co-op's plugin there: -1 not looked yet
    char                  g_gridText[8]   = { };
    char                  g_bufferText[8] = { };
    std::atomic<uint32_t> g_gridAnswers { 0 };

    // 25/11 (flight stutters; dd68bbb5a67a's log: IOManager::UpdateQueue led the main thread's spikes in flight, its time held at
    // 5.0-5.2 ms = its budget iPostProcessMilliseconds:BackgroundLoad, 5 ms, the setting at 0x01202DA8): d3d9.vrLoadPostProcessMs
    // (default 3; 0 = the game's own) given to the game for that key, the loaded files finished over more frames
    int                   g_postProcessMs = 3;
    char                  g_postProcessText[8] = "3";
    std::atomic<uint32_t> g_postProcessAnswers { 0 };

    // 05/12 (vr_game_settings.cpp, the MODWVR game profile): its items asked in dxvk.conf (d3d9.vrModwvr* = True) or in the VR menu
    // (vr_options.ini Modwvr*=0/1, it wins), read as text; their keys answered with MODWVR 1.2's values (its table 0x10c83eec), the INI
    // files' own values kept (the last read wins, as FalloutPrefs.ini over Fallout.ini) for the put-back when an item is turned off
    // 10/12 (iniparity1012): items 5 / 6 / 7 = d3d9.vrModwvrIniParity / IniThreads / IniDecals (vr_game_ini.h), the same way
    bool g_modwvr[8] = { };
    int  g_parityThreads = -1, g_parityDecals = -1;   // -1: not set in dxvk.conf, follows the parity key
    struct ProfileKey { uint32_t item; const char* key; const char* value; };
    constexpr ProfileKey ProfileKeys[] = {
      { 0, "bDrawShadows", "0" }, { 0, "iShadowMapResolution", "256" }, { 0, "iShadowFilter", "0" },
      { 0, "iActorShadowCountInt", "0" }, { 0, "iActorShadowCountExt", "0" },
      { 1, "bUseWaterReflections", "0" }, { 1, "iWaterReflectWidth", "256" }, { 1, "iWaterReflectHeight", "256" },
      { 1, "bUseWaterReflectionBlur", "1" }, { 1, "bForceHighDetailReflections", "0" }, { 1, "bAutoWaterSilhouetteReflections", "0" },
      { 1, "bUseWaterDisplacements", "0" }, { 1, "bUseWaterDepth", "0" },
      { 2, "iMaxDecalsPerFrame", "10" },
      { 3, "fLODFadeOutMultObjects", "15.0000" }, { 3, "fLODFadeOutMultActors", "15.0000" }, { 3, "fLODFadeOutMultItems", "15.0000" },
      { 3, "fGrassStartFadeDistance", "11200.0000" }, { 3, "fSpecularLODStartFade", "1500.0000" }, { 3, "fLightLODStartFade", "3500.0000" },
      { 3, "fShadowLODStartFade", "1000.0000" }, { 3, "fTreeLoadDistance", "40000.0000" }, { 3, "fBlockLoadDistanceLow", "50000.0000" },
      { 3, "fSplitDistanceMult", "1.5000" },
      { 4, "iPostProcessMilliseconds", "1" },
      // 10/12 (iniparity1012): MODWVR's runtime values of the keys that still differed (comparacao-vehicle.txt; B = MODWVR). Item 5: the load
      // distances, fade multipliers and shadow settings (the profile's items give some of them too: the first item that is on answers; the
      // values are the same), bDecalOcclusionQuery and fNearDistance
      { 5, "fBlockLoadDistance", "75000.0000" }, { 5, "fBlockLoadDistanceLow", "50000.0000" }, { 5, "fTreeLoadDistance", "40000.0000" },
      { 5, "fLODFadeOutMultObjects", "15.0000" }, { 5, "fLODFadeOutMultActors", "15.0000" },
      { 5, "iShadowMapResolution", "256" }, { 5, "iShadowFilter", "0" },
      { 5, "bDecalOcclusionQuery", "1" }, { 5, "fNearDistance", "5.0000" },
      // item 6 (d3d9.vrModwvrIniThreads): FNVVR forces both to 1 in Settings[] on purpose; MODWVR runs them at 0
      { 6, "bUseThreadedMorpher", "0" }, { 6, "bUseThreadedParticleSystem", "0" },
      // item 7 (d3d9.vrModwvrIniDecals): vr_decals.cpp forces large values on purpose (and writes them again every 600 loops: it takes these
      // while this item is on)
      { 7, "fDecalLOD0", "800.0000" }, { 7, "fDecalLifetime", "60.0000" },
      { 7, "fSkinnedDecalLOD0", "300.0000" }, { 7, "fSkinnedDecalLOD1", "500.0000" }, { 7, "fSkinnedDecalLOD2", "800.0000" },
      { 7, "uMaxSkinDecalPerActor", "3" }, { 7, "uMaxSkinDecals", "24" },
    };
    constexpr uint32_t ProfileKeyCount = sizeof(ProfileKeys) / sizeof(ProfileKeys[0]);
    char g_fileValue[ProfileKeyCount][32] = { };
    bool g_fileValueSet[ProfileKeyCount] = { };
    std::atomic<uint32_t> g_profileAnswers { 0 };
    std::atomic<uint32_t> g_parityAnswers { 0 };   // 10/12: items 5-7's reads answered

    int profileKey(LPCSTR key) {
      if (!key)
        return -1;

      for (uint32_t i = 0; i < ProfileKeyCount; i++) {
        if (g_modwvr[ProfileKeys[i].item] && !_stricmp(key, ProfileKeys[i].key))
          return int(i);
      }

      return -1;
    }

    // Looked for when the game reads its settings (Mod Organizer's virtual folder is up by then, not at our load)
    bool coopThere() {
      if (g_coop < 0) {
        DWORD a = GetFileAttributesA((g_folder + "Data\\NVSE\\Plugins\\NVCoop.dll").c_str());
        g_coop = a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
      }

      return g_coop == 1;
    }

    bool endsWith(const char* text, const char* end) {
      size_t a = std::strlen(text), b = std::strlen(end);
      return a >= b && !_stricmp(text + a - b, end);
    }

    // The game's own two files (Fallout.ini, FalloutPrefs.ini), wherever they are read from
    bool gameFile(LPCSTR file) {
      return file && (endsWith(file, "\\Fallout.ini") || endsWith(file, "\\FalloutPrefs.ini")
        || !_stricmp(file, "Fallout.ini") || !_stricmp(file, "FalloutPrefs.ini"));
    }

    bool g_temporal = false;   // 19/11: FSR 3.1 only with d3d9.vrFsr3 = True in dxvk.conf (the user back on FSR 1 while its wobble is found)
    // 19/11: the VR menu's "MSAA com FSR 3.1" (vr_options.ini Fsr3Msaa 0 / 1 / 2 = off / 2x / 4x; 4x when not written)
    char g_msaaText[4] = "4";
    // 19/11: FSR 1's "Anti-serrilhado" (vr_options.ini AntiAliasing 0 / 1 / 2 / 3 = MSAA 4x / 2x / SMAA / none; 4x when not written)
    char g_aaText[4] = "4";
    // 05/12 (fsr-certo-0512, the MODWVR way): d3d9.vrImageMode 0 = FSR 1 + MSAA (as before) / 1 = FSR 3.1 temporal (test), and
    // d3d9.vrImageQuality 0 Quality 1.5 / 1 Balanced 1.7 / 2 Performance 2.0; the VR menu's ImageMode= / ImageQuality= (vr_options.ini)
    // win; read as text before the game reads its settings (mode 1: its MSAA off, its images readable by shaders)
    int g_imageMode = 0, g_imageQuality = 1;
    // 05/12 stage 1: the external upscaler (the 64-bit host): it runs the MODWVR way's inputs (MSAA off, jitter) without FFX in the game
    int g_upscalerHost = 0, g_upscalerHostQuality = 1, g_upscalerHostOutput = 0;
    // 05/12 build A (user: FSR 3.1 temporal rejected for good): ImageMode 1 only with d3d9.vrImageModeAllow=True; otherwise FSR 1 + MSAA
    bool g_imageModeAllow = false, g_imageModeRefused = false;
    // 08/12 (fsr4-0812): "Imagem: como o MODWVR (FSR 4)" - vr_options.ini ModwvrImage / ModwvrImageRes / ModwvrImageQuality
    int g_modwvrImage = 0, g_modwvrImageRes = 150, g_modwvrImageQuality = 2;
    // 11/12 (fsr31nativo-1112): d3d9.vrFsr31Native = True: MODWVR's native FSR 3.1.4 IN THE GAME (his Upscaler=FSR path), its resolution
    // (d3d9.vrFsr31NativeRes, % a side of his base eye, 160 = the user's MODWVR.ini) and ratio (d3d9.vrFsr31NativeQuality, 2 Performance);
    // over the VR menu's image rows; the key itself is the permission (no d3d9.vrImageModeAllow needed)
    bool g_fsr31Native = false;
    int  g_fsr31NativeRes = 160, g_fsr31NativeQuality = 2;

    const char* forced(LPCSTR section, LPCSTR key, LPCSTR file) {
      if (!section || !key || !gameFile(file))
        return nullptr;

      if (g_grids > 0 && !_stricmp(section, "General")
       && (!_stricmp(key, "uGridsToLoad") || !_stricmp(key, "uExterior Cell Buffer")) && coopThere()) {
        g_gridAnswers++;
        return !_stricmp(key, "uGridsToLoad") ? g_gridText : g_bufferText;
      }

      // 05/12: FSR 3.1 the MODWVR way never gets an MSAA-resolved picture (MODWVR: "MSAA must be off")
      if (g_imageMode == 1 && !_stricmp(key, "iMultiSample"))
        return "0";

      // 19/11: FSR temporal reads single-sampled colour and depth: the game's MSAA off while it is chosen
      if (g_temporal && !_stricmp(key, "iMultiSample"))
        return g_msaaText;

      // 19/11 (the menu's "Anti-serrilhado"): with FSR 1 the game's MSAA from the VR menu, not the profile's ini
      if (!g_temporal && !_stricmp(key, "iMultiSample"))
        return g_aaText;

      // 25/11: the main thread's time to finish loaded files a frame (d3d9.vrLoadPostProcessMs)
      if (g_postProcessMs > 0 && !_stricmp(section, "BackgroundLoad") && !_stricmp(key, "iPostProcessMilliseconds")) {
        g_postProcessAnswers++;
        return g_postProcessText;
      }

      if (g_threadsOff)
        return nullptr;

      for (const Forced& setting : Settings) {
        if (!_stricmp(key, setting.key))
          return setting.value;
      }

      return nullptr;
    }

    DWORD WINAPI iniString(LPCSTR section, LPCSTR key, LPCSTR fallback, LPSTR out, DWORD size, LPCSTR file) {
      // 05/12: the MODWVR game profile's keys, the file's own value read and kept first
      if (int p = gameFile(file) ? profileKey(key) : -1; p >= 0 && out && size) {
        char own[32] = { };
        g_string(section, key, fallback, own, sizeof(own), file);
        std::snprintf(g_fileValue[p], sizeof(g_fileValue[p]), "%s", own);
        g_fileValueSet[p] = true;
        const char* value = ProfileKeys[p].value;
        DWORD length = std::min<DWORD>(DWORD(std::strlen(value)), size - 1);
        std::memcpy(out, value, length);
        out[length] = '\0';
        g_answered++;
        g_profileAnswers++;

        if (ProfileKeys[p].item >= 5)
          g_parityAnswers++;

        return length;
      }

      const char* value = forced(section, key, file);

      if (!value || !out || !size)
        return g_string(section, key, fallback, out, size, file);

      DWORD length = std::min<DWORD>(DWORD(std::strlen(value)), size - 1);
      std::memcpy(out, value, length);
      out[length] = '\0';
      g_answered++;
      return length;
    }

    UINT WINAPI iniInt(LPCSTR section, LPCSTR key, INT fallback, LPCSTR file) {
      // 05/12: the MODWVR game profile's keys (as in iniString)
      if (int p = gameFile(file) ? profileKey(key) : -1; p >= 0) {
        std::snprintf(g_fileValue[p], sizeof(g_fileValue[p]), "%d", int(g_int(section, key, fallback, file)));
        g_fileValueSet[p] = true;
        g_answered++;
        g_profileAnswers++;

        if (ProfileKeys[p].item >= 5)
          g_parityAnswers++;

        return UINT(std::atoi(ProfileKeys[p].value));
      }

      const char* value = forced(section, key, file);

      if (!value)
        return g_int(section, key, fallback, file);

      g_answered++;
      return UINT(std::atoi(value));
    }

    bool patchImport(uintptr_t at, void* expected, void* hook) {
      MEMORY_BASIC_INFORMATION info = { };

      if (!VirtualQuery(reinterpret_cast<void*>(at), &info, sizeof(info)) || info.State != MEM_COMMIT)
        return false;

      if (*reinterpret_cast<void* const*>(at) != expected)
        return false;

      DWORD old = 0;

      if (!VirtualProtect(reinterpret_cast<void*>(at), sizeof(void*), PAGE_READWRITE, &old))
        return false;

      *reinterpret_cast<void**>(at) = hook;
      VirtualProtect(reinterpret_cast<void*>(at), sizeof(void*), old, &old);
      return true;
    }

    // d3d9.vrGameThreads = False in the dxvk.conf next to the game (read as text: DXVK's config is not set up yet);
    // 11/11: d3d9.vrCoopGrids = N there too
    bool turnedOff(const std::string& folder) {
      FILE* f = std::fopen((folder + "dxvk.conf").c_str(), "rb");

      if (!f)
        return false;

      bool off = false;
      char line[512];

      while (std::fgets(line, sizeof(line), f)) {
        const char* at = std::strstr(line, "d3d9.vrGameThreads");

        if (at && line[0] != '#' && (std::strstr(at, "False") || std::strstr(at, "false") || std::strstr(at, "= 0")))
          off = true;

        // 19/11: FSR 3.1 off by dxvk.conf
        const char* fsr3 = std::strstr(line, "d3d9.vrFsr3");

        if (fsr3 && line[0] != '#' && fsr3[11] != '_' && (fsr3[11] == ' ' || fsr3[11] == '=' || fsr3[11] == '\t'))
          g_temporal = std::strstr(fsr3, "True") || std::strstr(fsr3, "true");

        // 05/12: d3d9.vrImageMode = N, d3d9.vrImageQuality = N
        {
          const char* mode   = std::strstr(line, "d3d9.vrImageMode");
          const char* modeEq = mode && mode[16] != 'A' ? std::strchr(mode, '=') : nullptr;   // 05/12: not d3d9.vrImageModeAllow

          if (modeEq && line[0] != '#')
            g_imageMode = std::atoi(modeEq + 1) == 1 ? 1 : 0;

          const char* allow   = std::strstr(line, "d3d9.vrImageModeAllow");
          const char* allowEq = allow ? std::strchr(allow, '=') : nullptr;

          if (allowEq && line[0] != '#')
            g_imageModeAllow = std::strstr(allowEq, "True") || std::strstr(allowEq, "true") || std::atoi(allowEq + 1) == 1;

          const char* quality   = std::strstr(line, "d3d9.vrImageQuality");
          const char* qualityEq = quality ? std::strchr(quality, '=') : nullptr;

          if (qualityEq && line[0] != '#')
            g_imageQuality = std::clamp(std::atoi(qualityEq + 1), 0, 2);
        }

        // 11/12 (fsr31nativo-1112): d3d9.vrFsr31Native / d3d9.vrFsr31NativeRes / d3d9.vrFsr31NativeQuality
        if (line[0] != '#') {
          const char* nat = std::strstr(line, "d3d9.vrFsr31Native");

          if (nat) {
            const char* rest = nat + 18;
            const char* eq = std::strchr(rest, '=');

            if (eq && (*rest == ' ' || *rest == '=' || *rest == '\t'))
              g_fsr31Native = std::strstr(eq, "True") || std::strstr(eq, "true") || std::atoi(eq + 1) == 1;
            else if (eq && !std::strncmp(rest, "Res", 3) && std::atoi(eq + 1) > 0)
              g_fsr31NativeRes = std::clamp((std::atoi(eq + 1) + 2) / 5 * 5, 100, 275);
            else if (eq && !std::strncmp(rest, "Quality", 7))
              g_fsr31NativeQuality = std::clamp(std::atoi(eq + 1), 0, 2);
          }
        }

        // 25/11: d3d9.vrLoadPostProcessMs = N (0 = the game's own 5 ms)
        const char* post   = std::strstr(line, "d3d9.vrLoadPostProcessMs");
        const char* postEq = post ? std::strchr(post, '=') : nullptr;

        if (postEq && line[0] != '#') {
          int n = std::atoi(postEq + 1);
          g_postProcessMs = n <= 0 ? 0 : std::clamp(n, 1, 20);
          std::snprintf(g_postProcessText, sizeof(g_postProcessText), "%d", g_postProcessMs);
        }

        const char* grids = std::strstr(line, "d3d9.vrCoopGrids");
        // 05/12: d3d9.vrModwvrShadows / Water / Decals / LodFades / PostProcess = True (vr_game_settings.cpp)
        {
          const char* const names[5] = { "d3d9.vrModwvrShadows", "d3d9.vrModwvrWater", "d3d9.vrModwvrDecals", "d3d9.vrModwvrLodFades",
                                         "d3d9.vrModwvrPostProcess" };

          for (uint32_t i = 0; i < 5; i++) {
            const char* at = std::strstr(line, names[i]);
            size_t n = std::strlen(names[i]);

            if (at && line[0] != '#' && (at[n] == ' ' || at[n] == '=' || at[n] == '\t'))
              g_modwvr[i] = std::strstr(at, "True") || std::strstr(at, "true") || std::strstr(at, "= 1");
          }
        }

        // 10/12 (iniparity1012): d3d9.vrModwvrIniParity / IniThreads / IniDecals = True / False (the name first on its line, then a space or '=')
        {
          const char* p = line;

          while (*p == ' ' || *p == '\t')
            p++;

          struct Conf { const char* name; bool* flag; int* tri; };
          static bool parity = false;
          const Conf confs[3] = { { "d3d9.vrModwvrIniParity", &parity, nullptr }, { "d3d9.vrModwvrIniThreads", nullptr, &g_parityThreads },
                                  { "d3d9.vrModwvrIniDecals", nullptr, &g_parityDecals } };

          for (const Conf& c : confs) {
            size_t n = std::strlen(c.name);

            if (_strnicmp(p, c.name, n) || !(p[n] == ' ' || p[n] == '=' || p[n] == '\t'))
              continue;

            const char* eq2 = std::strchr(p + n, '=');

            if (!eq2)
              continue;

            eq2++;

            while (*eq2 == ' ' || *eq2 == '\t' || *eq2 == '"')
              eq2++;

            bool on = !_strnicmp(eq2, "true", 4) || *eq2 == '1';

            if (c.flag)
              *c.flag = on;
            else
              *c.tri = on ? 1 : 0;

            g_modwvr[5] = parity;
          }
        }

        const char* eq    = grids ? std::strchr(grids, '=') : nullptr;

        if (eq && line[0] != '#') {
          int n = std::atoi(eq + 1);
          g_grids = n <= 0 ? 0 : std::clamp(n | 1, 5, 11);
        }
      }

      std::fclose(f);
      return off;
    }

    // Before the game's entry point: its imports are bound, its settings not read yet
    void install() {
      char path[MAX_PATH] = { };

      if (!GetModuleFileNameA(nullptr, path, MAX_PATH) || !endsWith(path, "\\FalloutNV.exe")) {
        g_state = "not the game";
        return;
      }

      std::string folder = path;
      folder.erase(folder.find_last_of('\\') + 1);
      g_folder = folder;
      g_threadsOff = turnedOff(folder);
      // 10/12 (iniparity1012): the sub-keys follow the parity key unless dxvk.conf says otherwise
      g_modwvr[6] = g_parityThreads >= 0 ? g_parityThreads == 1 : g_modwvr[5];
      g_modwvr[7] = g_parityDecals  >= 0 ? g_parityDecals  == 1 : g_modwvr[5];
      std::snprintf(g_gridText,   sizeof(g_gridText),   "%d", g_grids);
      std::snprintf(g_bufferText, sizeof(g_bufferText), "%d", (g_grids + 1) * (g_grids + 1));

      // 19/11: the VR menu's Upscaler = FSR temporal (vr_options.ini, read as text: the options are read later, after the
      // game's settings and its first images): its images readable by shaders from the first one, the game's MSAA off
      // 19/11: the menu's MSAA with FSR 3.1, read as text (the options are read later)
      if (FILE* f = std::fopen((folder + "fnvvr\\vr_options.ini").c_str(), "rb")) {
        char line[256];

        while (std::fgets(line, sizeof(line), f)) {
          if (!_strnicmp(line, "Fsr3Msaa=", 9)) {
            int v = std::atoi(line + 9);
            std::snprintf(g_msaaText, sizeof(g_msaaText), "%d", v == 0 ? 0 : v == 1 ? 2 : 4);
          }

          // 05/12: the VR menu's MODWVR game profile rows (ModwvrShadows=0/1 ...), over dxvk.conf's
          {
            const char* const keys[5] = { "ModwvrShadows=", "ModwvrWater=", "ModwvrDecals=", "ModwvrLodFades=", "ModwvrPostProcess=" };

            for (uint32_t i = 0; i < 5; i++) {
              size_t n = std::strlen(keys[i]);

              if (!_strnicmp(line, keys[i], n) && std::atoi(line + n) >= 0)
                g_modwvr[i] = std::atoi(line + n) != 0;
            }
          }

          // 05/12: the VR menu's image mode / quality (-1 = not chosen)
          if (!_strnicmp(line, "ImageMode=", 10) && std::atoi(line + 10) >= 0)
            g_imageMode = std::atoi(line + 10) == 1 ? 1 : 0;

          if (!_strnicmp(line, "ImageQuality=", 13) && std::atoi(line + 13) >= 0)
            g_imageQuality = std::clamp(std::atoi(line + 13), 0, 2);

          // 05/12 stage 1: the external upscaler's rows
          if (!_strnicmp(line, "UpscalerHost=", 13))
            g_upscalerHost = std::clamp(std::atoi(line + 13), 0, 3);   // (05/12 round 5: 3 = FSR 3.1 through the host)

          if (!_strnicmp(line, "UpscalerHostQuality=", 20))
            g_upscalerHostQuality = std::clamp(std::atoi(line + 20), 0, 4);   // (05/12 quality round: 3 native AA 1.0, 4 ultra quality 1.3)

          if (!_strnicmp(line, "UpscalerHostOutput=", 19))
            g_upscalerHostOutput = std::clamp(std::atoi(line + 19), 0, 2);

          // 08/12 (fsr4-0812): the MODWVR image mode's rows
          if (!_strnicmp(line, "ModwvrImage=", 12) && std::atoi(line + 12) >= 0)
            g_modwvrImage = std::atoi(line + 12) == 1 ? 1 : 0;

          if (!_strnicmp(line, "ModwvrImageRes=", 15) && std::atoi(line + 15) > 0)
            g_modwvrImageRes = std::clamp((std::atoi(line + 15) + 2) / 5 * 5, 100, 275);

          if (!_strnicmp(line, "ModwvrImageQuality=", 19) && std::atoi(line + 19) >= 0)
            g_modwvrImageQuality = std::clamp(std::atoi(line + 19), 0, 2);

          if (!_strnicmp(line, "AntiAliasing=", 13)) {
            int v = std::atoi(line + 13);
            std::snprintf(g_aaText, sizeof(g_aaText), "%d", v == 0 ? 4 : v == 1 ? 2 : 0);
          }
        }

        std::fclose(f);
      }

      if (g_temporal)
        g_vrSampledAttachments = true;

      // 05/12 build A: FSR 3.1 temporal only with d3d9.vrImageModeAllow=True (the menu's / dxvk.conf's ImageMode 1 kept to FSR 1 + MSAA)
      // 05/12 stage 1: the external upscaler takes the temporal way (MSAA off, jitter, the game's images readable) with its own quality;
      // FFX stays out of the game (the lock below is about FSR 3.1 in the game, which this is not)
      // 08/12 (fsr4-0812): MODWVR's image = the external FSR 4 (UpscalerHost 1) at his ratio, the output from his resolution (vr_system.cpp)
      // 11/12 (fsr31nativo-1112): d3d9.vrFsr31Native wins over the menu's rows: the MODWVR image's sizes, the FSR 3.1 IN THE GAME (no host)
      if (g_fsr31Native) {
        g_modwvrImage        = 1;
        g_modwvrImageRes     = g_fsr31NativeRes;
        g_modwvrImageQuality = g_fsr31NativeQuality;
        g_upscalerHost       = 0;
        g_imageMode          = 1;
        g_imageQuality       = g_fsr31NativeQuality;
        g_imageModeAllow     = true;
      }

      if (g_modwvrImage == 1 && !g_fsr31Native) {
        g_upscalerHost        = 1;
        g_upscalerHostQuality = g_modwvrImageQuality;   // (0 Quality 1.5, 1 Balanced 1.7, 2 Performance 2.0: the same numbers as the host's row)
        g_upscalerHostOutput  = 2;                      // (no cap: vr_system.cpp sizes the output from ModwvrImageRes)
      }

      if (g_upscalerHost > 0) {
        g_imageMode = 1;
        g_imageQuality = g_upscalerHostQuality <= 2 ? g_upscalerHostQuality : 0;   // (3 / 4 are the host's own: vr_system.cpp reads them)
      }

      if (g_imageMode == 1 && !g_imageModeAllow && g_upscalerHost == 0) {
        g_imageMode = 0;
        g_imageModeRefused = true;
      }

      // 05/12: FSR 3.1 the MODWVR way reads the game's images too
      if (g_imageMode == 1)
        g_vrSampledAttachments = true;

      // 19/11: iMultiSample is always answered (the VR menu's anti-aliasing), so the INI functions are always hooked
      if (false && g_threadsOff && g_grids <= 0 && !g_temporal) {
        g_state = "off (d3d9.vrGameThreads, d3d9.vrCoopGrids 0)";
        return;
      }

      HMODULE kernel = GetModuleHandleA("kernel32.dll");
      auto string = kernel ? reinterpret_cast<StringFn>(GetProcAddress(kernel, "GetPrivateProfileStringA")) : nullptr;
      auto number = kernel ? reinterpret_cast<IntFn>(GetProcAddress(kernel, "GetPrivateProfileIntA")) : nullptr;

      if (!string || !number) {
        g_state = "kernel32's INI functions not found";
        return;
      }

      g_string = string;
      g_int    = number;
      bool a = patchImport(IniStringImport, reinterpret_cast<void*>(string), reinterpret_cast<void*>(&iniString));
      bool b = patchImport(IniIntImport,    reinterpret_cast<void*>(number), reinterpret_cast<void*>(&iniInt));
      g_state = a && b ? (g_threadsOff ? "off (d3d9.vrGameThreads), the co-op's load range on" : "on") : a ? "on for GetPrivateProfileStringA only" : b ? "on for GetPrivateProfileIntA only"
                                  : "the game's imports are not where they were found (another hook?)";
    }

    struct Early {
      Early() { install(); }
    } g_early;

  }


  // 05/12 (vr_game_settings.cpp): the INI files' own value of a MODWVR profile key answered at start (nullptr: not answered)
  const char* vrGameIniFileValue(const char* key) {
    for (uint32_t i = 0; key && i < ProfileKeyCount; i++) {
      if (g_fileValueSet[i] && !_stricmp(key, ProfileKeys[i].key))
        return g_fileValue[i];
    }

    return nullptr;
  }


  // 10/12 (iniparity1012): see vr_game_ini.h
  bool vrGameIniParityOn(int part) {
    return part >= 0 && part < 3 && g_modwvr[5 + part];
  }


  const char* vrGameIniParityGiven(const char* name) {
    if (!name)
      return nullptr;

    size_t n = std::strcspn(name, ":");

    for (uint32_t i = 0; i < ProfileKeyCount; i++) {
      if (ProfileKeys[i].item >= 5 && g_modwvr[ProfileKeys[i].item] && std::strlen(ProfileKeys[i].key) == n && !_strnicmp(name, ProfileKeys[i].key, n))
        return ProfileKeys[i].value;
    }

    return nullptr;
  }


  // 05/12: the image mode and quality as read at start (vr_system.cpp sizes the eyes from them)
  bool vrGameIniImageModeAllowed() {
    return g_imageModeAllow;
  }


  int vrGameIniImageMode() {
    return g_imageMode;
  }

  int vrGameIniImageQuality() {
    return g_imageQuality;
  }


  int vrGameIniUpscalerHost() {
    return g_upscalerHost;
  }


  int vrGameIniUpscalerHostQuality() {
    return g_upscalerHostQuality;
  }


  int vrGameIniUpscalerHostOutput() {
    return g_upscalerHostOutput;
  }


  bool vrGameIniFsr3() {
    return g_temporal;
  }


  // 08/12 (fsr4-0812)
  bool vrGameIniModwvrImage() {
    return g_modwvrImage == 1;
  }

  int vrGameIniModwvrImageRes() {
    return g_modwvrImageRes;
  }

  int vrGameIniModwvrImageQuality() {
    return g_modwvrImageQuality;
  }

  // 11/12 (fsr31nativo-1112)
  bool vrGameIniFsr31Native() {
    return g_fsr31Native;
  }


  void vrLogGameIni() {
    std::string keys;

    for (const Forced& setting : Settings)
      keys += str::format(keys.empty() ? "" : ", ", setting.key, " ", setting.value);

    Logger::info(str::format("VR: The game's threads from FNVVR (whatever its INI files say): ", g_state, ", ",
      g_answered.load(), " of its INI reads answered so far (", keys, ")"));

    // 11/11: the co-op's load range, and what the game holds now (its uGridsToLoad setting, 0x011C63CC, "name:section" at +8)
    int held = -1;
    const auto* setting = reinterpret_cast<const uint8_t*>(0x011C63CC);
    const char* name    = *reinterpret_cast<const char* const*>(setting + 8);
    uintptr_t   at      = reinterpret_cast<uintptr_t>(name);

    if (at >= 0x00400000 && at < 0x02000000 && !std::strcmp(name, "uGridsToLoad:General"))
      held = int(*reinterpret_cast<const uint32_t*>(setting + 4));

    Logger::info(str::format("VR: Load range for the co-op (d3d9.vrCoopGrids ", g_grids, "): ",
      g_grids <= 0 ? "off, the INI files' values" :
      g_coop == 1  ? str::format("New Vegas Co-op is installed: uGridsToLoad ", g_gridText, ", uExterior Cell Buffer ", g_bufferText,
                                 " given to the game (", g_gridAnswers.load(), " reads), whatever its INI files say") :
      g_coop == 0  ? std::string("New Vegas Co-op is not installed (no Data\\NVSE\\Plugins\\NVCoop.dll): the INI files' values") :
                     std::string("the game has not read them yet"),
      "; the game holds uGridsToLoad ", held < 0 ? std::string("(not found)") : std::to_string(held)));

    // 05/12 build A: FSR 3.1 temporal locked out
    Logger::info(g_imageModeAllow ? "VR: Image mode: d3d9.vrImageModeAllow=True: the FSR 3.1 temporal rows and ImageMode 1 allowed"
      : g_imageModeRefused ? "VR: Image mode: ImageMode 1 (FSR 3.1 temporal) asked and REFUSED: FSR 1 + MSAA (the user rejected FSR 3.1; d3d9.vrImageModeAllow=True to allow it)"
      : "VR: Image mode: FSR 1 + MSAA kept (FSR 3.1 temporal rejected by the user; its VR menu rows hidden; d3d9.vrImageModeAllow=True to allow it)");

    // 05/12 (fsr-certo-0512): the image mode at start
    Logger::info(str::format("VR: Image mode at start (d3d9.vrImageMode / the VR menu's ImageMode): ", g_imageMode == 1
      ? str::format("FSR 3.1 temporal the MODWVR way (test), ", g_imageQuality == 0 ? "Quality 1.5" : g_imageQuality == 1 ? "Balanced 1.7" : "Performance 2.0",
          ", the game's MSAA answered 0")
      : std::string("FSR 1 + MSAA (as before)")));

    // 11/12 (fsr31nativo-1112)
    if (g_fsr31Native)
      Logger::info(str::format("VR: Image mode at start: FSR 3.1 NATIVE as MODWVR (d3d9.vrFsr31Native): resolution ", g_modwvrImageRes,
        " % a side of his base eye, ", g_modwvrImageQuality == 0 ? "Quality 1.5" : g_modwvrImageQuality == 1 ? "Balanced 1.7" : "Performance 2.0",
        "; FSR 3.1 in the game on DXVK's Vulkan device (no host), the game's MSAA answered 0 (iMultiSample); the VR menu's image rows not used"));

    // 08/12 (fsr4-0812)
    if (g_modwvrImage == 1 && !g_fsr31Native)
      Logger::info(str::format("VR: Image mode at start: 'Imagem: como o MODWVR (FSR 4)' (vr_options.ini ModwvrImage=1): resolution ", g_modwvrImageRes,
        " % a side, ", g_modwvrImageQuality == 0 ? "Quality 1.5" : g_modwvrImageQuality == 1 ? "Balanced 1.7" : "Performance 2.0",
        "; the external FSR 4 (UpscalerHost 1), the game's MSAA answered 0 (iMultiSample)"));

    // 05/12: the MODWVR game profile's keys at start
    {
      std::string items, own;
      const char* const names[5] = { "shadows", "water", "decals", "LOD", "loading" };

      for (uint32_t i = 0; i < 5; i++)
        items += str::format(i ? ", " : "", names[i], g_modwvr[i] ? " ON" : " off");

      for (uint32_t i = 0; i < ProfileKeyCount; i++) {
        if (g_fileValueSet[i] && ProfileKeys[i].item < 5)
          own += str::format(own.empty() ? "" : ", ", ProfileKeys[i].key, " ", g_fileValue[i], " -> ", ProfileKeys[i].value);
      }

      Logger::info(str::format("VR: MODWVR game profile at start (", items, "): ", g_profileAnswers.load(), " INI reads answered; the files' own -> given: ",
        own.empty() ? std::string("(none)") : own));
    }

    // 10/12 (iniparity1012): MODWVR's INI values at start, every key given and the file's own value (the dump of 10/12 then shows them)
    {
      static const char* const parts[3] = { "d3d9.vrModwvrIniParity", "d3d9.vrModwvrIniThreads", "d3d9.vrModwvrIniDecals" };
      std::string text;
      uint32_t given = 0;

      for (uint32_t i = 0; i < ProfileKeyCount; i++) {
        if (ProfileKeys[i].item < 5 || !g_modwvr[ProfileKeys[i].item])
          continue;

        // (the first entry for a key that was read; the profile's own item may have answered it before this one)
        bool read = g_fileValueSet[i];
        const char* own = read ? g_fileValue[i] : vrGameIniFileValue(ProfileKeys[i].key);
        given += own ? 1 : 0;
        text += str::format(text.empty() ? "" : ", ", ProfileKeys[i].key, " ", own ? own : "(not read yet)", " -> ", ProfileKeys[i].value);
      }

      Logger::info(str::format("VR: MODWVR INI parity at start (", parts[0], " ", g_modwvr[5] ? "ON" : "off", ", ", parts[1], " ", g_modwvr[6] ? "ON" : "off",
        ", ", parts[2], " ", g_modwvr[7] ? "ON" : "off", "): ", g_parityAnswers.load(), " INI reads answered, ", given, " keys read; the files' own -> given: ",
        text.empty() ? std::string("(none: every part off)") : text,
        g_modwvr[7] ? "; vr_decals.cpp takes the decal values from here while d3d9.vrDecals runs" : "",
        "; skipped (UI only or left off on purpose): bDoMotionBlur, fBlurRadius/IntensityMenus/HUD/Pipboy, bStaticMenuBackground, bUseImageSpaceMenuFX, fMenuBackgroundOpacity, iLocation X/Y, bDisableAutoVanityMode, bBloodSplatterEnabled, bCustomSplatterEnabled, bEnableFlickerPipboy"));
    }

    // 25/11: the time to finish loaded files a frame, and what the game holds (setting 0x01202DA8: value +4, "name:section" at +8)
    int post = -1;
    const auto* postSetting = reinterpret_cast<const uint8_t*>(0x01202DA8);
    const char* postName    = *reinterpret_cast<const char* const*>(postSetting + 8);
    uintptr_t   postAt      = reinterpret_cast<uintptr_t>(postName);

    if (postAt >= 0x00400000 && postAt < 0x02000000 && !std::strcmp(postName, "iPostProcessMilliseconds:BackgroundLoad"))
      post = int(*reinterpret_cast<const uint32_t*>(postSetting + 4));

    Logger::info(str::format("VR: Loading: the main thread finishes loaded files for at most ", g_postProcessMs > 0 ? str::format(g_postProcessMs, " ms a frame (d3d9.vrLoadPostProcessMs, given to the game ", g_postProcessAnswers.load(), " times)")
      : std::string("the game's own time (d3d9.vrLoadPostProcessMs 0)"), "; the game holds iPostProcessMilliseconds ", post < 0 ? std::string("(not found)") : std::to_string(post), " (its own 5)"));
  }

}
