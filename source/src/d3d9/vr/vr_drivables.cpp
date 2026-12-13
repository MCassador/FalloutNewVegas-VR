// 02/12 (user: New Vegas Drivables' rides "tem que ser igual ao sistema que usamos nos nossos carros"): FNVVR's seat, view and body in
// that third-party mod's rides. See vr_drivables.h and fnv-re\nv-drivables-analise.md. The mod is GPL-3 without its source: only its
// public state (the DrvState quest's variables), its own INI (read, never written) and the game's own objects are used; nothing of its
// code or assets.
#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_drivables.h"
#include "vr_stats.h"
#include "vr_controller_pad.h"
#include "vr_weapon_drawn.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_math.h"
#include "vr_module_path.h"
#include "vr_nvse.h"
#include "vr_own_car.h"
#include "vr_own_tank.h"
#include "vr_aircraft.h"
#include "vr_weapon_aim.h"
#include "vr_warthog_diag.h"

namespace dxvk {

  bool vrGamepadReportedState(VrPadState& pad);   // vr_gamepad_hook.cpp
  uint32_t vrPlayerProjectileCount();             // vr_weapon_hand.cpp (04/12 f: the fire diagnosis in a ride)
  uint32_t vrPlayerHandProjectileCount();         // vr_weapon_hand.cpp (04/12 j: of them, the ones from our hand's muzzle)
  bool vrPlayerDeadNow();                         // vr_stereo_renderer.cpp (04/12 l: life state 1 dying / 2 dead)
  void vrFsrSetBlink(float amount);               // vr_fsr.cpp (04/12 l: the death view's fade)
  bool vrFsrActive();

  namespace {

    // ---- the keys (vr_system.cpp) ----
    bool  g_on          = true;    // d3d9.vrDrivables
    bool  g_seatEyesOn  = true;    // d3d9.vrDrivablesSeatEyes
    bool  g_firstOn     = true;    // d3d9.vrDrivablesFirstPerson
    bool  g_thirdOn     = true;    // d3d9.vrDrivablesThirdPerson
    bool  g_tiltOn      = false;   // d3d9.vrDrivablesTilt
    bool  g_airTiltOn   = true;    // d3d9.vrDrivablesAirTilt
    bool  g_straddleOn  = true;    // d3d9.vrDrivablesStraddle
    float g_eyeOverHead = 9.0f;    // d3d9.vrDrivablesEyeOverHeadCm
    float g_eyeAhead    = 8.0f;    // d3d9.vrDrivablesEyeAheadOfHeadCm
    float g_pollSeconds = 0.25f;   // d3d9.vrDrivablesPollSeconds
    // 02/12 b (the 52ba test)
    bool  g_sticksOn    = true;    // d3d9.vrDrivablesSticksToGame
    bool  g_refixOn     = false;   // d3d9.vrDrivablesSeatRefix
    bool  g_nodeFwdOn   = true;    // d3d9.vrDrivablesForwardFromNodes
    bool  g_inputDiagOn = true;    // d3d9.vrDrivablesInputDiag
    // 02/12 c (the d910 test)
    bool  g_noArmorTapOn  = true;  // d3d9.vrDrivablesNoArmorTap
    bool  g_defaultXOn    = true;  // d3d9.vrDrivablesDefaultForwardX
    bool  g_seatCacheOn   = true;  // d3d9.vrDrivablesSeatCache
    bool  g_standOn       = true;  // d3d9.vrDrivablesStanding
    bool  g_chaseSizeOn   = true;  // d3d9.vrDrivablesChaseSize
    bool  g_buttonsOn     = true;  // d3d9.vrDrivablesButtons

    constexpr const char* Plugin = "New Vegas Drivables.esm";
    constexpr uintptr_t RefRenderState  = 0x64;
    constexpr uintptr_t RenderStateRoot = 0x14;
    constexpr float U = VrGameUnitsPerMetre;

    const char* kindName(int kind) {
      switch (kind) {
        case 0: return "on foot";
        case 1: return "ground";
        case 2: return "air";
        case 3: return "water";
        case 4: return "mount";
        default: return "unknown";
      }
    }

    float clockNow() {
      static const auto start = std::chrono::steady_clock::now();
      return std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
    }

    template <typename T>
    T rd(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
      return value;
    }

    uintptr_t player() {
      return VrGameMemory::readable(VrGame::Player, 4) ? rd<uintptr_t>(VrGame::Player, 0) : 0;
    }

    bool isCode(uintptr_t address) {
      MEMORY_BASIC_INFORMATION info = { };

      if (!address || !VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) || info.State != MEM_COMMIT)
        return false;

      return info.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY);
    }

    // The reference's 3D (its vtable's Get3D), the function checked once per vtable
    using Get3DFn = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);
    uintptr_t g_get3DVtable = 0;
    uintptr_t g_get3DFn = 0;

    uintptr_t reference3D(uintptr_t reference) {
      if (!reference || !VrGameMemory::readable(reference, 0x70))
        return 0;

      uintptr_t vtable = rd<uintptr_t>(reference, 0);

      // 03/12 b (code review: a ride blown up or a save loaded while riding; the 9736 / 41e5 dumps showed freed references whose first dword
      // is the heap's free-list pointer): a reference whose vtable is not in the game's image, or that is flagged deleted, is not touched
      if (vtable < 0x00400000 || vtable >= 0x01300000 || (rd<uint32_t>(reference, 0x08) & 0x20))
        return 0;

      if (vtable != g_get3DVtable) {
        g_get3DVtable = vtable;
        g_get3DFn = 0;

        if (vtable && VrGameMemory::readable(vtable + VrGame::RefGet3DSlot, 4)) {
          uintptr_t fn = rd<uintptr_t>(vtable, VrGame::RefGet3DSlot);
          g_get3DFn = isCode(fn) ? fn : 0;
        }
      }

      uintptr_t root = g_get3DFn ? reinterpret_cast<Get3DFn>(g_get3DFn)(reference, nullptr) : 0;
      return root && VrGameMemory::readable(root, VrGame::ObjectWorldScale + 4) ? root : 0;
    }

    struct Frame {
      VrVector3 t, x, y, z;   // translation; the model's right, forward, up in the world
    };

    Frame frameOf(uintptr_t root) {
      float r[9];
      std::memcpy(r, reinterpret_cast<const void*>(root + VrGame::ObjectWorldRotation), sizeof(r));
      Frame f;
      f.t = rd<VrVector3>(root, VrGame::ObjectWorldTranslation);
      f.x = { r[0], r[3], r[6] };
      f.y = { r[1], r[4], r[7] };
      f.z = { r[2], r[5], r[8] };
      return f;
    }

    VrVector3 toLocal(const Frame& f, const VrVector3& world) {
      VrVector3 d = world - f.t;
      return { vrDot(d, f.x), vrDot(d, f.y), vrDot(d, f.z) };
    }

    VrVector3 toWorld(const Frame& f, const VrVector3& local) {
      return f.t + f.x * local.x + f.y * local.y + f.z * local.z;
    }

    std::string cm(const VrVector3& v) {
      return str::format(int(v.x / U * 100.0f), " ", int(v.y / U * 100.0f), " ", int(v.z / U * 100.0f));
    }

    // ---- the mod's INI (read once; never written) ----
    struct Profile {
      std::string section, cls, route, plugin;
      std::vector<uint32_t> lows;   // 02/12 c: sForm and its sLiveryIDs (the d910 log: c000d91 / c000dc2 were the gunship's / the balloon's liveries)
      float       camDist = 0.0f, camOffsetZ = 0.0f;   // 02/12 c: the mod's own chase boom (units)
      bool        standing = false;                    // 02/12 c: its own text says a standing rider
      bool        turret = false;                      // 03/12 d: bTurret=1 (its turret laid through the camera)
      float       seat1stFwd = 0.0f, seat1stZ = 0.0f, seat1stCamZ = 0.0f, seatZ = 0.0f;
      float       driverFwd = 0.0f, driverSide = 0.0f, driverZ = 0.0f;
      bool        has1st = false, hasDriver = false;
      bool        hasZ = false, hasSide = false;   // 02/12 d
      // 03/12 g (the 56b2 aircraft test): which of the mod's pad layouts the aircraft takes (its own guide: 'vtol' for the Vertibird and
      // the alien craft, 'plane', 'balloon') and whether it burns fuel standing (the Vertibird's fFuelBase 0: its fuel 100 all along)
      bool        hover = false, balloon = false;      // bHoverBike / bVtol; bFlamerFuel or 'balloon' in its class
      float       fuelBase = -1.0f;                    // fFuelBase (-1 = not in the INI)
      bool        fuelUsed = true;                     // bFuel
      // 04/12 h (user on d31063704891: "the motorcycles are HORRIBLE to turn when going fast"): the mod's steering envelope of the ride, logged
      // against the yaw rate it gives (-1 = not in its section: the [Handling] defaults apply)
      float       steerLatG = -1.0f, steerHighG = -1.0f, steerBlendStart = -1.0f, steerBlendEnd = -1.0f, steerHighRate = -1.0f;
      float       steerMax = -1.0f, steerMin = -1.0f;
      int         driveBy = -1;   // 04/12 j: its bDriveByWeapons (-1 = not in its section: [Handling]'s, 1)
      int         allWeapons = -1;   // 04/12 l: its bDriveByAllWeapons (-1 = not in its section: [Handling]'s)
    };

    std::vector<Profile> g_profiles;
    int       g_driveByAllDefault = 0;   // 04/12 l: [Handling] bDriveByAllWeapons
    bool g_iniRead = false;

    // 02/12 c (the d910 log: 483 'Drivables input' lines, the game's pad only ever got A, Y (Jump), L3 and the left stick: the mod's
    // horn, lights, handbrake, boost, payload, landing gear... had no button): the mod's own keyboard keys ([Keys] / [Interface] of its
    // INI, DirectInput scan codes), held by xNVSE's HoldKey / ReleaseKey (as the Warthog's Activate) from our buttons in its rides
    enum class Key { Horn, Lights, Handbrake, Boost, LookBack, Recover, Payload, Gear, Cruise, Thermal, Weapon, Ignition, Radio, RadioNext, Whistle, Fire, Count };

    struct KeyAction {
      const char* name;      // the mod's action
      const char* section;   // its INI section
      const char* iniKey;
      int         fallback;  // its default (DirectInput)
      const char* button;    // ours (the log, the table in fnv-re\drivables-controles.md)
      int         code;
    };

    KeyAction g_keyActions[int(Key::Count)] = {
      { "Horn",          "Keys",      "iKeyHorn",          19, "X tap",                          19 },
      { "Lights",        "Keys",      "iKeyLights",        38, "X held + A",                     38 },
      { "Handbrake",     "Keys",      "iKeyHandbrake",     56, "B held (cars) / left grip held", 56 },
      { "Boost",         "Keys",      "iKeyBoost",         42, "right stick click (held)",       42 },
      { "LookBack",      "Keys",      "iKeyLookBack",      46, "X held + right stick click",     46 },
      { "Recover",       "Keys",      "iKeyFlip",          20, "X held + B",                     20 },
      { "Payload",       "Interface", "iKeyPayload",       16, "X held + right trigger",         16 },
      { "LandingGear",   "Interface", "iKeyLandingGear",   49, "X held + left trigger",          49 },
      { "Cruise",        "Interface", "iKeyCruise",        76, "X held + left stick click",      76 },
      { "Thermal",       "Interface", "iKeyThermal",       23, "X held + Y (tap)",               23 },
      { "WeaponToggle",  "Keys",      "iKeyWeaponToggle",  34, "X held + right grip",            34 },
      { "Ignition",      "Keys",      "iKeyIgnition",      47, "X held + left grip",             47 },
      { "RadioPower",    "Keys",      "iKeyRadioToggle",   36, "X held + Y (held 0.6 s)",        36 },
      { "RadioNext",     "Keys",      "iKeyRadioNext",     37, "not mapped",                     37 },
      { "HorseWhistle",  "Interface", "iKeyHorseWhistle",  35, "X held 0.8 s alone",             35 },
      // 03/12 d: the mod's {Fire} is the game's left mouse button ('ride controls: ... Fire FF/00'); xNVSE's HoldKey 256 is that button
      { "Fire",          "",          "",                 256, "right grip (tanks, aircraft)",    256 },
    };

    std::string trim(const std::string& s) {
      size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
      return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
    }

    bool readIni(const std::wstring& path, std::map<std::string, std::map<std::string, std::string>>& out, const std::string& prefix = std::string()) {
      // _wfopen: MinGW's ifstream takes no wide path (the game's folder may not be ANSI)
      FILE* file = _wfopen(path.c_str(), L"rb");

      if (!file)
        return false;

      std::string line, section;
      char buffer[2048];

      while (std::fgets(buffer, sizeof(buffer), file)) {
        line = trim(buffer);

        if (line.empty())
          continue;

        bool vehicle = section.compare(0, prefix.size() + 7, prefix + "Vehicle") == 0;

        // 02/12 c: a vehicle section's comments kept (the mod says 'standing player rider' there)
        if (line[0] == ';' || line[0] == '#') {
          if (vehicle)
            out[section]["#comments"] += line + " ";

          continue;
        }

        if (line[0] == '[') {
          size_t e = line.find(']');
          section = e != std::string::npos ? prefix + line.substr(1, e - 1) : std::string();
          continue;
        }

        size_t eq = line.find('=');

        if (eq != std::string::npos)
          out[section][trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
      }

      std::fclose(file);
      return true;
    }

    void loadProfiles() {
      if (g_iniRead)
        return;

      g_iniRead = true;
      std::map<std::string, std::map<std::string, std::string>> sections;
      std::wstring dir = vrModuleDirectory();
      bool base = readIni(dir + L"Data\\config\\NewVegasDrivables.ini", sections);
      bool user = readIni(dir + L"Data\\config\\NewVegasDrivables_user.ini", sections);
      // 02/12 c (the d910 log: base c000d03 'no profile'): the addons' own vehicles (config\NewVegasDrivables\addons\<name>\vehicles.ini)
      uint32_t addons = 0;
      {
        WIN32_FIND_DATAW fd;
        std::wstring root = dir + L"Data\\config\\NewVegasDrivables\\addons\\";
        HANDLE h = FindFirstFileW((root + L"*").c_str(), &fd);

        if (h != INVALID_HANDLE_VALUE) {
          do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == L'.')
              continue;

            std::string name;

            for (const wchar_t* c = fd.cFileName; *c; c++)
              name += char(*c < 128 ? *c : '_');

            if (readIni(root + fd.cFileName + L"\\vehicles.ini", sections, name + ":"))
              addons++;
          } while (FindNextFileW(h, &fd));

          FindClose(h);
        }
      }

      // 02/12 c: its keyboard keys ([Keys], [Interface]: DirectInput scan codes), for our buttons in its rides
      auto keyOf = [&] (const char* sec, const char* key, int fallback) {
        auto s1 = sections.find(sec);

        if (s1 == sections.end())
          return fallback;

        auto k = s1->second.find(key);
        return k == s1->second.end() ? fallback : int(std::strtol(k->second.c_str(), nullptr, 0));
      };

      for (KeyAction& a : g_keyActions)
        a.code = keyOf(a.section, a.iniKey, a.fallback);

      // 04/12 l: [Handling] bDriveByAllWeapons ('drive-by allows one-handed pistols only, set 1 to allow every ranged weapon'; 0 in the INI)
      g_driveByAllDefault = keyOf("Handling", "bDriveByAllWeapons", 0) != 0 ? 1 : 0;

      auto num = [] (const std::map<std::string, std::string>& m, const char* key, float& v) {
        auto it = m.find(key);

        if (it == m.end())
          return false;

        v = float(std::atof(it->second.c_str()));
        return true;
      };

      for (const auto& [name, keys] : sections) {
        if (name.find("Vehicle") == std::string::npos)
          continue;

        auto form = keys.find("sForm");

        if (form == keys.end())
          continue;

        size_t bar = form->second.find('|');

        if (bar == std::string::npos)
          continue;

        Profile p;
        p.section = name;
        p.plugin  = trim(form->second.substr(0, bar));
        p.lows.push_back(uint32_t(std::strtoul(trim(form->second.substr(bar + 1)).c_str(), nullptr, 16)) & 0xFFFFFF);

        if (auto liv = keys.find("sLiveryIDs"); liv != keys.end()) {
          std::string list = liv->second;
          size_t at = 0;

          while (at < list.size()) {
            size_t comma = list.find(',', at);
            std::string one = trim(list.substr(at, comma == std::string::npos ? std::string::npos : comma - at));
            size_t b2 = one.find('|');

            if (b2 != std::string::npos)
              one = one.substr(b2 + 1);

            if (!one.empty())
              p.lows.push_back(uint32_t(std::strtoul(one.c_str(), nullptr, 16)) & 0xFFFFFF);

            if (comma == std::string::npos)
              break;

            at = comma + 1;
          }
        }

        num(keys, "camDistMin", p.camDist);
        num(keys, "camOffsetZ", p.camOffsetZ);
        {
          auto st = keys.find("bStandingRider");
          auto cm2 = keys.find("#comments");
          std::string text = cm2 != keys.end() ? cm2->second : std::string();
          auto tu = keys.find("bTurret");
          p.turret = tu != keys.end() && std::atoi(tu->second.c_str()) != 0;
          p.standing = (st != keys.end() && std::atoi(st->second.c_str()) != 0)
            || text.find("standing player rider") != std::string::npos || text.find("standing rider") != std::string::npos;
        }
        auto c = keys.find("sClass");
        auto r = keys.find("sRouteClass");
        p.cls   = c != keys.end() ? c->second : std::string();
        p.route = r != keys.end() ? r->second : std::string();
        // 03/12 g
        {
          auto flag = [&] (const char* key) { auto it = keys.find(key); return it != keys.end() && std::atoi(it->second.c_str()) != 0; };
          std::string lower = p.cls;

          for (char& ch : lower)
            ch = char(std::tolower(static_cast<unsigned char>(ch)));

          p.hover   = flag("bHoverBike") || flag("bVtol");
          p.balloon = flag("bFlamerFuel") || lower.find("balloon") != std::string::npos;
          num(keys, "fFuelBase", p.fuelBase);
          auto fu = keys.find("bFuel");
          p.fuelUsed = fu == keys.end() || std::atoi(fu->second.c_str()) != 0;
        }
        p.has1st = num(keys, "fSeat1stFwd", p.seat1stFwd) | num(keys, "fSeat1stZ", p.seat1stZ);
        p.hasZ = keys.count("fSeat1stZ") != 0;
        p.hasSide = keys.count("fDriverSeatSide") != 0;
        num(keys, "fSeat1stCameraZOffset", p.seat1stCamZ);
        num(keys, "fSeatZOffset", p.seatZ);
        // 04/12 h
        num(keys, "fSteerLateralG", p.steerLatG);
        num(keys, "fSteerHighSpeedG", p.steerHighG);
        num(keys, "fSteerBlendStart", p.steerBlendStart);
        num(keys, "fSteerBlendEnd", p.steerBlendEnd);
        num(keys, "fSteerHighSpeedRate", p.steerHighRate);
        num(keys, "SteerMax", p.steerMax);
        num(keys, "SteerMin", p.steerMin);
        if (auto db = keys.find("bDriveByWeapons"); db != keys.end())
          p.driveBy = std::atoi(db->second.c_str()) != 0 ? 1 : 0;
        if (auto aw = keys.find("bDriveByAllWeapons"); aw != keys.end())
          p.allWeapons = std::atoi(aw->second.c_str()) != 0 ? 1 : 0;   // 04/12 l
        p.hasDriver = num(keys, "fDriverSeatFwd", p.driverFwd) | num(keys, "fDriverSeatSide", p.driverSide) | num(keys, "fDriverSeatZ", p.driverZ);
        g_profiles.push_back(p);
      }

      uint32_t standing = 0;

      for (const Profile& p : g_profiles)
        standing += p.standing ? 1 : 0;

      Logger::info(str::format("VR: Drivables: the mod's INI read (Data\\config\\NewVegasDrivables.ini ", base ? "found" : "NOT FOUND",
        ", _user.ini ", user ? "found" : "not there", ", ", addons, " addons' vehicles.ini): ", g_profiles.size(), " vehicle profiles with a form (",
        standing, " with a standing rider by its own text)"));

      std::string keys;

      for (const KeyAction& a : g_keyActions)
        keys += str::format(" ", a.name, "=", a.code);

      Logger::info(str::format("VR: Drivables buttons: the mod's keys (DirectInput codes from its INI):", keys));
    }

    const Profile* profileOf(uint32_t baseId, uint32_t pluginIndex) {
      const Profile* loose = nullptr;

      for (const Profile& p : g_profiles) {
        if (std::find(p.lows.begin(), p.lows.end(), baseId & 0xFFFFFF) == p.lows.end())
          continue;

        if (p.plugin == Plugin && (baseId >> 24) == pluginIndex)
          return &p;

        if (p.plugin != Plugin && !loose)
          loose = &p;
      }

      return loose;
    }

    // ---- DrvState, read by our NVSE bridge ----
    enum class Boot { Waiting, Ready, Absent };
    Boot   g_boot = Boot::Waiting;
    void*  g_kindScript = nullptr;
    void*  g_refScript = nullptr;
    void*  g_speedScript = nullptr;
    uint32_t g_pluginIndex = 0xFF;
    uint32_t g_readFails = 0;
    float  g_nextPoll = 0.0f;
    float  g_bootTriedAt = -100.0f;

    // The state as last read (the game's thread: the main loop and the renderer's frame are both on it)
    int       g_kind = 0;
    int       g_airborne = 0;
    float     g_speed = 0.0f;
    uintptr_t g_ref = 0;
    uint32_t  g_refId = 0;
    uint32_t  g_baseId = 0;
    const Profile* g_profile = nullptr;
    float     g_enteredAt = 0.0f;
    float     g_leftAt = -100.0f;
    float     g_lastKindLog = -100.0f;

    // The seat point in the ride's frame (units)
    bool      g_seatHave = false;     // a point to use (live while boarding, fixed after)
    bool      g_seatFixed = false;
    VrVector3 g_seatLocal = { };
    VrVector3 g_lastSample = { };
    bool      g_lastSampleHave = false;
    const char* g_seatFrom = "none";
    uint32_t  g_driftCount = 0;
    float     g_nextHeadLog = 0.0f;

    // The first person kept, the view's switch
    float     g_fpTriedAt = -100.0f;
    uint32_t  g_fpTries = 0;
    uint32_t  g_refused = 0;
    bool      g_third = false;
    bool      g_sneakWas = false;
    float     g_clickAt = -100.0f;
    bool      g_afterLeftSaid = true;

    // 02/12 b (the 52ba log: 'the root's forward to the way it goes 155 / 88 / 118 deg'; the seat 31 cm 'right' on the motorcycle, 228 on
    // the aeroplane: their models' length is along the root's X): the ride's forward in its root's frame, from its own nodes (the front
    // wheels ahead of the rear ones, the yoke ahead of the pilot seat), a creature's +Y, else learned from its motion
    VrVector3 g_fwdLocal = { 0.0f, 1.0f, 0.0f };
    bool      g_fwdKnown = false;
    const char* g_fwdFrom = "the root's +Y (assumed, not proved yet)";
    uint32_t  g_fwdTries = 0;
    VrVector3 g_motionSum = { };
    float     g_motionTime = 0.0f;
    VrVector3 g_learnSum = { };
    float     g_learnTime = 0.0f;
    float     g_yawWas = 0.0f;
    bool      g_yawHave = false;
    float     g_yawRate = 0.0f;
    float     g_nextInputLog = 0.0f;
    uint32_t  g_inputLines = 0;
    bool      g_inputWasActive = false;
    // 04/12 h (the 2044/2045 logs: no 'Drivables input' line in any motorcycle ride: the 800 lines of the session were spent in the buggy
    // before): the input lines counted per ride (300 each); a two-wheeler's turns at speed measured each second (d3d9.vrDrivablesInputDiag)
    uint32_t  g_inputRideLines = 0;
    float     g_bikeTurnFrom = -1.0f, g_bikeTurnStickMost = 0.0f, g_bikeTurnYawMost = 0.0f, g_bikeTurnSpeedAt = 0.0f, g_bikeTurnRackT = -1.0f;
    float     g_bikeTurnStickSum = 0.0f, g_bikeTurnYawSum = 0.0f, g_bikeTurnTime = 0.0f;
    uint32_t  g_bikeTurnLines = 0;

    // 02/12 c: the seat fixed per model (a later boarding that never holds still takes it), the standing rider's feet, the ride's size
    std::map<uint32_t, VrVector3> g_seatCache;
    bool      g_standing = false;
    VrVector3 g_feetLocal = { };
    bool      g_feetHave = false;
    VrVector3 g_boundCentre = { };   // world, read each poll
    float     g_boundRadius = 0.0f;
    float     g_hullRadius = 0.0f;   // 02/12 d
    // 02/12 d: the mod's own commands (DrvGetFuel / DrvGetRideState on the ride), for why a ride does not move (the 9736 log: full stick, 0 m/s)
    void*     g_fuelScript = nullptr;
    void*     g_rideStateScript = nullptr;
    const char* g_fuelHow = "not compiled";
    const char* g_stateHow = "not compiled";
    float     g_nextEngineRead = 0.0f;
    double    g_fuel = -999.0, g_rideState = -999.0;
    bool      g_iniSeatOn = true;      // d3d9.vrDrivablesSeatFromIni
    bool      g_yokeOn = false;        // d3d9.vrDrivablesYokeForward (02/12 e: off)
    bool      g_fpShowOn = true;       // d3d9.vrDrivablesShowArms
    bool      g_showHeadOn = true;     // d3d9.vrDrivablesShowHead
    bool      g_triggersOn = true;     // d3d9.vrDrivablesTriggers (03/12 d)
    // 04/12 l (user: draw on the bikes and cars by the quick wheel): the mod's [Handling] bDriveByAllWeapons (0 = one-handed pistols only);
    // a weapon chosen on the wheel in a ride: G tapped 0.35 s later when the ride takes it (d3d9.vrDrivablesWheelDraw); the wheel's grip +
    // trigger refused while the ride moves over d3d9.vrDrivablesWheelStopSpeed m/s (the trigger is its throttle / brake there)
    bool      g_wheelDrawOn = true;     // d3d9.vrDrivablesWheelDraw
    float     g_wheelStopMs = 1.5f;     // d3d9.vrDrivablesWheelStopSpeed (0 = never refused)
    bool      g_wheelPicked = false;
    float     g_wheelPickAt = -1.0f;
    std::string g_wheelPickName;
    uint32_t  g_wheelRefusedSaid = 0;
    // 05/12 (d3d9.vrDrivablesRideFireFresh): the right trigger's {Fire} only after a release with the weapon-out mapping on, not near A
    bool      g_rideFireFreshOn = true;
    bool      g_rideRtLetGo = false;
    uint32_t  g_rideFreshSaid = 0;
    // 03/12 f (the 9ff4 test)
    bool      g_airKeysOn = true;      // d3d9.vrDrivablesAirKeys
    bool      g_autoIgniteOn = true;   // d3d9.vrDrivablesAutoIgnition
    bool      g_bikeHeadOn = true;     // d3d9.vrDrivablesBikeFollowHead
    bool      g_noBulletOn = true;     // d3d9.vrDrivablesNoBulletTime
    bool      g_vignetteOn = true;     // d3d9.vrDrivablesTurnVignette
    bool      g_ignited = false;
    double    g_fuelAtStart = -999.0;
    VrVector3 g_followLocal = { };
    bool      g_followHave = false;
    float     g_followAt = 0.0f;
    float     g_vignette = 0.0f;
    float     g_slipDeg = 0.0f;   // 03/12 f: the ride's way off its forward (the drift's slip angle)
    bool      g_igniteWanted = false;
    bool      g_ltToGame = false;      // the left trigger handed to the game's pad now (brake / reverse)
    bool      g_rtToGame = false;      // 03/12 e: the right trigger (the throttle), whatever the weapon's state
    bool      g_engineSaid = false;
    // 03/12 g (the 56b2 aircraft test; the mod's own pad layouts, its guide's control-data: 'vtol' RB climb / LB descend / RT fire / Y payload /
    // X thermal / LT flares / L3 tractor beam / R3 gear; 'plane' RT / LT throttle, LS pitch and bank, LB / RB rudder, L3 gear, DUp cruise, Y payload,
    // X guns; 'balloon' RB burner / LB vent; DDown ignition on all three): our buttons onto those pad buttons in an aircraft (d3d9.vrDrivablesAirPad)
    bool      g_airPadOn = true;       // d3d9.vrDrivablesAirPad
    int       g_airClass = 0;          // this ride: 0 not an aircraft, 1 a plane, 2 a VTOL (Vertibird, alien craft), 3 the balloon
    bool      g_airPadLive = false;    // the layout applied to the game's pad now
    uint16_t  g_padHeld = 0;           // pad buttons held from ours this frame
    float     g_padTapUntil[16] = { }; // pad buttons tapped (0.15 s)
    bool      g_padRT = false, g_padLT = false;
    bool      g_padBWas = false;
    float     g_ltTapUntil = 0.0f;      // the VTOL's flares (the pad's LT), a tap
    bool      g_chaseSeatOn = true;     // d3d9.vrDrivablesChaseFromSeat
    // 03/12 h (the 8aa3 test)
    bool      g_airBodyOn = true;       // d3d9.vrDrivablesAirBodyFollow
    bool      g_noBackOn = true;        // d3d9.vrDrivablesNoPadBack
    bool      g_exitMarksOn = true;     // d3d9.vrDrivablesExitMarks
    VrVector3 g_neckRestLocal = { };    // the mod's rider's neck in the ride's frame, taken standing still
    bool      g_neckRestHave = false;
    uint32_t  g_backStripped = 0;
    int       g_exitMarksDone = 3;
    // 03/12 i (the 3e0f test)
    uint32_t  g_lastRideId = 0;         // the ride left last (no hand takes it for 3 s)
    bool      g_reticleOn = true;       // d3d9.vrDrivablesReticle
    uintptr_t g_retRoot = 0, g_retProj = 0, g_retGun = 0;
    bool      g_retBomber = false;
    bool      g_retSaid = false;
    float     g_retLogAt = 0.0f;
    VrVector3 g_rootVel = { };          // the ride's velocity (units/s), for the bomb's drop
    // 03/12 j (the 1c8d test)
    bool      g_vtolAimOn = true;       // d3d9.vrDrivablesVtolAimStick
    VrVector3 g_camFwd = { };           // the game's camera's forward (the mod's crosshair in a ride)
    bool      g_camFwdHave = false;
    float     g_retFrac = 1.0f;         // the ray's last answer, reused between casts
    float     g_retNextRay = 0.0f;
    // 04/12 (the d6f0 test, the skateboard)
    bool      g_headUnderOn = true;     // d3d9.vrDrivablesHeadUnderEyes
    bool      g_bankAirOnlyOn = true;   // d3d9.vrDrivablesBankAirOnly
    bool      g_gripsNoBrakeOn = true;  // d3d9.vrDrivablesBothGripsNoBrake
    float     g_leftGripAloneAt = -1.0f;  // when the left grip went down without the right one (the handbrake's wait)
    bool      g_brakeHeldBack = false;  // the handbrake kept back by both grips (said once a hold)
    uint32_t  g_brakeHeldBackLogs = 0;
    float     g_groundBankSaidAt = -100.0f;
    // 04/12 b (the 88c8 test: the fall out of a moving ride, the horse's seat, the hoverbike's seat)
    bool      g_fallViewOn = true;      // d3d9.vrDrivablesFallView
    bool      g_mountSaddleOn = true;   // d3d9.vrDrivablesMountOnSaddle
    float     g_mountBehindCm = 10.0f;  // d3d9.vrDrivablesMountBehindCm
    bool      g_hoverSeatOn = true;     // d3d9.vrDrivablesHoverSeatNode
    int       g_fallState = 0;          // 0 the game's camera, 1 the eyes on the fallen character's head, 2 easing back to the camera
    float     g_fallDownFor = 0.0f, g_fallUpFor = 0.0f, g_fallLastT = -1.0f, g_fallStartAt = 0.0f, g_fallEndAt = 0.0f, g_fallLogAt = 0.0f;
    float     g_fallMostDrop = 0.0f;
    int       g_fallKnockMost = 0;
    VrVector3 g_fallEye = { };
    uint32_t  g_fallEpisodes = 0;
    // 04/12 h: the eyes' most lag behind the head's eye point (the start's gap shrinking to 15 cm over 0.3 s), the window's gaps (logged), the
    // game's camera of the last call (a load or a teleport seen as a jump of it)
    float     g_fallStartGap = 0.0f, g_fallGapMin = 1e9f, g_fallGapMax = 0.0f, g_fallLagMost = 0.0f;
    uint32_t  g_fallLagClamped = 0;
    VrVector3 g_fallPrevCam = { };
    bool      g_fallPrevCamHave = false;
    // 04/12 i (the 2134 log: 'a load or a teleport ... the game's camera moved 30-335 m in one frame' at 11 of the 14 exits, 1 ms after
    // 'LEFT the ride' (L6748, L8425, L9565, L10474, L11609, L13816, L15380, L15883, L16575, L17018, L18398): the camera kept from BEFORE
    // the ride (vrDrivablesExitGlide is not called while seated: the seat's eyes take the renderer's other branch), so every exit lost its
    // seat glide and its exit hold): the jump measured only against a camera of the last 0.2 s
    float     g_fallPrevCamAt = -100.0f;
    bool      g_leftThird = false;      // 04/12 i: the ride left from FNVVR's third person (its chase)
    // 04/12 l (user: "the DEATH camera is juddering everything, fix this once and for all"; the 2313 log L13051-L13112, thrown off the Light
    // enduro: the fall view's eyes exactly 15.00 cm from the head's eye point in 21, 25, 8, 6, 2, 8 and 16 of each 0.5 s's ~25 frames ('held
    // to 15 cm'), then 1.2, 0.13, 1.7, 3.5 cm: the 0.15 s easing pinned by the hard 15 cm clamp, so the view moved with every jolt of the
    // ragdoll's head and snapped each time the clamp let go; the 2246 log L14476: dead after the chariot, the same view on the corpse's head;
    // the 1919 log L10454: dead on foot, the eyes on the game's own death camera ('89 cm off Camera1st', moving)): dead, a calm view fixed in
    // the world (d3d9.vrDeathCamCalm); down alive, a critically damped follow, ragdoll pops rejected, no hard clamp (d3d9.vrFallViewSmooth)
    bool      g_deathCalmOn = true;     // d3d9.vrDeathCamCalm
    float     g_deathBackM = 1.5f, g_deathOverM = 1.9f, g_deathDriftS = 1.5f;   // d3d9.vrDeathCamBackM / OverM / DriftS
    int       g_deadState = 0;          // 0 alive, 1 the 0.1 s fade out (the view held), 2 the calm view
    float     g_deadAt = 0.0f, g_deadLogAt = 0.0f, g_deadLastT = -1.0f;
    VrGameCameraPose g_deadHold = { };
    VrVector3 g_deadFwd = { 1.0f, 0.0f, 0.0f };
    VrVector3 g_deadAnchor = { }, g_deadAnchorVel = { }, g_deadRawPrev = { };
    uint32_t  g_deadRejectRun = 0, g_deadRejected = 0, g_deadEpisodes = 0;
    // 06/12 (d3d9.vrDeathCamFollow; the 052146 session: killed in the destroyed Little Bird ~20 m over the floor, the corpse fell, 2.4 / 5.6 /
    // 9.2 / 12.4 m from the followed place at 1-4 s, the view 14.45 m over the feet at the end ('Body diag'), its jitter 1.3 -> 8.3 cm a frame:
    // the 1.5 s critically damped follow lags a falling body by tau x its speed and then chases it in uneven frames): the corpse's place
    // low-passed (0.4 s, pops judged against its own motion), the view's anchor moved toward it slowly (at most 1.2 m/s, 2 m/s2), re-anchored
    // behind a blink when the body is over 4 m away or out of sight (once it has slowed, or 2.5 s on), the view kept off walls by a ray
    bool      g_deathFollowOn = true;
    // 06/12 (the 060003 session: the body slid / fell at 6.9 m/s (death 1) and 2.7-8.2 m/s for 9 s (death 2): the 1.2 m/s follow fell 4-17 m
    // behind, 4 re-anchors; MARK #6 / #9 / #10 taken in those death views): the follow's cap raised to the body's low-passed speed + 0.5 m/s
    // (at most 12) and its easing to 5 m/s2 (d3d9.vrDeathCamFollowFast)
    bool      g_deathFollowFast = true;
    // 06/12 b (user: "still buggy when dying"; the 060523 session, the jet / Vertibird destroyed: the body low-passed moving 9.6-14.7 m/s for
    // 9 s, the view's place capped at 12 m/s and following the 0.4 s low-pass, which lags v x 0.4 s = 4-6 m: 'the corpse 346-2666 cm from the
    // followed place', re-anchored behind a blink by 6.1 and 23.2 m at 5.6 / 8.3 s; the 060420 death the same, 487-965 cm, 2 re-anchors of
    // 8.7 / 4.6 m): the low-passed body led by its velocity x 0.4 s (the filter's own lag at a steady speed) and the place's cap 20 m/s
    // (d3d9.vrDeathCamLead)
    bool      g_deathLeadOn = true;
    float     g_deadCapNow = 1.2f;
    VrVector3 g_deadLow = { }, g_deadLowVel = { }, g_deadFollowVel = { }, g_deadViewPos = { };
    float     g_deadReAt = 0.0f, g_deadBlinkT = -1.0f, g_deadSlowFor = 0.0f, g_deadHiddenFor = 0.0f, g_deadFrac = 1.0f;
    bool      g_deadJumped = false, g_deadInRide = false, g_deadViewHave = false;
    uint32_t  g_deadReCount = 0;
    const char* g_deadReWhy = "";
    bool      g_fallSmoothOn = true;    // d3d9.vrFallViewSmooth
    float     g_fallSmoothS = 0.3f;     // d3d9.vrFallViewSmoothS
    VrVector3 g_fallEyeVel = { }, g_fallRawPrev = { }, g_fallRawVel = { };
    bool      g_fallRawHave = false;
    uint32_t  g_fallRejectRun = 0, g_fallRejected = 0, g_fallSoftCapped = 0;

    // 04/12 l: the view's per-frame jitter (the 2nd difference of a place, cm a frame) over each log window
    struct Jitter {
      VrVector3 p1 = { }, p2 = { };
      int       have = 0;
      double    sum2 = 0.0;
      float     peak = 0.0f;
      uint32_t  n = 0;

      void add(const VrVector3& p, float unit) {
        if (have >= 2) {
          float d = vrLength(p - p1 * 2.0f + p2) / unit * 100.0f;
          sum2 += double(d) * d;
          peak = std::max(peak, d);
          n++;
        }

        p2 = p1;
        p1 = p;
        have = std::min(have + 1, 2);
      }

      float rms() const { return n ? float(std::sqrt(sum2 / double(n))) : 0.0f; }
      void window() { sum2 = 0.0; peak = 0.0f; n = 0; }
      void reset() { have = 0; window(); }
    };

    Jitter    g_jitView, g_jitHead;

    // 04/12 l: a critically damped follow (no overshoot): x and its velocity v towards the target over about tau
    void smoothDamp(VrVector3& x, VrVector3& v, const VrVector3& target, float tau, float dt) {
      if (dt <= 0.0f)
        return;

      float omega = 2.0f / std::max(tau, 0.01f);
      float k = omega * dt;
      float e = 1.0f / (1.0f + k + 0.48f * k * k + 0.235f * k * k * k);
      VrVector3 change = x - target;
      VrVector3 temp = (v + change * omega) * dt;
      v = (v - temp * omega) * e;
      x = target + (change + temp) * e;
    }

    // 04/12 l (the camera agent's scan of the 2313 log: after boarding, standing (speed 0, the ride's heading -136.963 in every 'Drivables
    // input'), the first-person turn measure saw the seat's heading turn at peak 1599 deg/s (hot rod L5611), 1266 (flatbed L7661), 983
    // (interceptor L9844), 919 (unicycle L11481), 749 (wheelchair L12023), the view 13.4 deg a frame rms; and the eyes' height jump when the
    // seat point is fixed 1.3-2.6 s after boarding: peak 89 cm (hot rod), 194 (flatbed), 136 (chariot)): the seat's heading in the first 3 s
    // of a standing ride held against single-frame swings (over 20 deg: held up to 0.2 s) and turned at most 90 deg/s (until it agrees with
    // the ride, 6 s at most; d3d9.vrDrivablesBoardHeadingHold); the seat point's jumps (over 5 cm in a call) glided over 0.3 s in the ride's
    // frame (d3d9.vrDrivablesSeatGlide); a per-call diagnosis of both logged 5 s after boarding
    bool      g_boardHeadOn = true;     // d3d9.vrDrivablesBoardHeadingHold
    bool      g_seatGlideOn = true;     // d3d9.vrDrivablesSeatGlide
    bool      g_bhHave = false, g_bhSaid = false, g_bhHolding = false;
    float     g_bhYaw = 0.0f, g_bhAt = -1.0f, g_bhSpikeFor = 0.0f, g_bhPrevRaw = 0.0f, g_bhPrevShown = 0.0f;
    float     g_bhRawStepMost = 0.0f, g_bhRawStepAt = 0.0f, g_bhShownStepMost = 0.0f;
    uint32_t  g_bhCalls = 0, g_bhFastCalls = 0, g_bhSpikes = 0, g_bhLimited = 0, g_bhRootChanges = 0, g_bhRawBig = 0;
    uintptr_t g_bhRoot = 0;
    VrVector3 g_sgTarget = { }, g_sgShown = { }, g_sgFrom = { };
    bool      g_sgHave = false;
    float     g_sgAt = -100.0f, g_sgJumpMost = 0.0f;
    uint32_t  g_sgGlides = 0;
    // 04/12 i (user on 531cc9f5ed10: "in THIRD person, getting out of the car my HAND stretches until it reaches the character ... getting IN
    // the hand goes inside first, before the body"): a hand out of the body's reach in the seconds around boarding and leaving is drawn at
    // the reach's end towards its controller (d3d9.vrDrivablesTransitionHands)
    bool      g_transHandsOn = true;
    float     g_transReachCm = 60.0f;
    bool      g_transPinned[2] = { false, false };
    VrVector3 g_transPinAt[2] = { };
    float     g_transInFor[2] = { 0.0f, 0.0f };
    float     g_transMost[2] = { 0.0f, 0.0f };
    uint32_t  g_transFrames[2] = { 0, 0 };
    float     g_transLastT = -1.0f;
    // 04/12 i (camera agent's scan of the 2134 log; the first kick skateboard boarding L15671: 'riding 0.0017 s ... measured 26.3518 m/s,
    // yaw rate 42.755', then 'Warthog eyes smooth: ... the view's yaw jitter ... peak 132.046 against the car's ... peak 146.771; ... the eye's
    // height 2nd difference 29.6481 cm rms (peak 303.474)' and 'first-person turn ... the vehicle turned ... peak 1455.27' (L15733-L15734):
    // the board thrown about by the mod while boarding, our eyes tied to its frame and to the live head point re-read every 0.25 s until the
    // fix at 1.81 s (L15716)): for 3 s after boarding (first person, not a cached seat) the eyes' place eased (0.15 s) and their heading turned
    // at most 180 deg/s (d3d9.vrDrivablesBoardingEase)
    // 04/12 k (user on 563c: "now the body is very DELAYED when getting into cars until it reaches the correct position"; the 2246 log against
    // 2134: the eased eyes up to 119 cm (buggy), 154 cm (monster truck), 83 cm (interceptor) behind the seat point; the seat point is the
    // live head bone, fixed when still, and our body's neck is drawn to the eyes, so the lagging eyes held the fix back (buggy 1.80 s,
    // interceptor 2.59 s, against 1.27-1.31 s for the 2134 cars) and the body with it; the heading limit held back 0 frames in every
    // boarding): off by default
    bool      g_boardEaseOn = false;
    bool      g_boardEaseHave = false;
    VrVector3 g_boardEasePos = { };
    float     g_boardEaseYaw = 0.0f, g_boardEaseAt = -1.0f, g_boardGapMost = 0.0f, g_boardYawHeldMost = 0.0f;
    uint32_t  g_boardFrames = 0, g_boardYawHeld = 0;
    bool      g_boardSaid = true;
    float     g_mountSaidAt = -100.0f;
    uintptr_t g_hoverSeatRoot = 0;      // the hover ride's 3D whose 'HoverSeat' was looked for
    bool      g_hoverSeatHave = false;
    VrVector3 g_hoverSeatLocal = { };   // the HoverSeat in the ride's frame (units)
    bool      g_hoverSeatSaid = false;
    // 04/12 c (the skateboard's tricks twisting the body)
    bool      g_skateStableOn = true;   // d3d9.vrDrivablesSkateStable
    // 04/12 d (user: "in THIRD PERSON keep the MOD's body, not my VR body")
    bool      g_thirdModPoseOn = true;  // d3d9.vrDrivablesThirdModPose
    int       g_modPoseSaid = -1;       // the last said: 1 the mod's pose (our fitting off), 0 ours
    // 04/12 e (user: "in FIRST person on the skateboard keep the mod's REAL hand and arm")
    bool      g_skateModArmsOn = true;  // d3d9.vrDrivablesSkateModArms
    int       g_skateArmsSaid = -1;
    // 04/12 f (user: "on motorcycles and bicycles keep the MOD's body in third person, and in first person also the mod's rider holding the
    // handlebar, but the RIGHT hand must be able to shoot"): a two-wheeler (route 'motorcycle' / 'bicycle') in our first person
    bool      g_bikeRiderOn = true;     // d3d9.vrDrivablesBikeModRider
    float     g_bikeLeftBarCm = 45.0f;  // d3d9.vrDrivablesBikeLeftBarCm: with a weapon out the left hand kept on its grip within this
    bool      g_bikeFireLmbOn = false;  // d3d9.vrDrivablesBikeFireLmb: with a weapon out the right trigger also holds the mod's {Fire}
    // 04/12 j (user: "I want to SHOOT while riding motorcycles, and cars"; PROVED: in every fire window the player's action is 13 = the game
    // waiting for a special idle (the mod's seated rider idle; include\ANIMATION_ACTION.h of the decomp), so the game's own attack never
    // starts (PlayerCharacter::CheckUserInputAttacks 0x948310 starts one only from the idle state); the fighting controls were allowed
    // (0x40, L19508-L19888 of the 2134 log); the mod shoots by its own drive-by on its {Fire} (the left mouse button; its INI 'lmb fires the
    // equipped weapon while driving, first press draws it', its guide: on the pad the bumpers with a weapon drawn), which FNVVR never held
    // there; its shots go through the game's TESObjectWEAP::Fire, whose Projectile::Create call (0x5245BD) the mod chains to ours
    // ('weapon projectile spawn installed (chained 709591C0)'), which puts a player's shot on the hand's muzzle along its aim). The user's
    // controls with a weapon OUT in a ride that takes one: the right trigger = the mod's {Fire} only, the left trigger = the throttle (the
    // game's pad RT, as the right one did), the left stick back = the game's MoveBack key (the mod's 'Brake / reverse', on a horse 'tap
    // {MoveBack} to slow your horse. Hold it to stop'); holstered: as before (d3d9.vrDrivablesRideFire)
    bool      g_rideFireOn = true;      // d3d9.vrDrivablesRideFire
    bool      g_rideArmedMap = false;   // the weapon-out mapping on this frame
    float     g_rideArmedUntil = -1.0f; // the mapping kept 0.3 s after the weapon went (the mod's re-holster flicker)
    int       g_rideNoWeaponSaid = 0;   // 'this ride takes no personal weapon' said once a ride
    float     g_gTapAt = -100.0f;       // our last tap of the mod's WeaponToggle (G), by a chord or by the sync below
    bool      g_gSyncRetry = false;     // the sync's tap put the weapon away (the mod was armed): one more
    uint32_t  g_gAutoTaps = 0;          // the sync's taps in this ride (at most 8)
    bool      g_gArmedPrev = false;     // the game's weapon out, as the sync saw it last
    bool      g_gSyncLive = false;      // the sync has looked once in this ride (1.5 s after boarding)
    // 04/12 k (the 2246 log: at 9 of 11 exits A (the game's Activate, the mod's exit) was pressed, the mod's exit brought the weapon out
    // and the sync tapped G during the exit, L8881 L13081 L13650 L15732 L16723 L19763 L20404 L22289 L25853; L14456 / L30968 with no A):
    // no sync tap within 2.5 s of an A press in a ride; a weapon coming out is tapped for 0.3 s later only if the ride is still on
    float     g_aPressedAt = -100.0f;   // A pressed in a ride (the exit)
    bool      g_gOutPending = false;    // the weapon came out (not by our G): the tap waits 0.3 s
    float     g_gOutAt = -100.0f;
    int       g_modArmed = -1;          // the mod's drive-by from its log: 1 armed, 0 holstered, -1 not told
    float     g_modHolsterAt = -100.0f; // the mod put the weapon away (its log)
    uint32_t  g_gLines = 0;
    // the mod's own log (new_vegas_drivables.log in the game's folder): its drive-by / weapon lines copied into ours
    std::wstring g_modLogPath;
    uint64_t  g_modLogPos = ~0ull;
    float     g_modLogReadAt = -100.0f;
    uint32_t  g_modLogLines = 0;
    int       g_modLogSaid = -1;
    std::string g_modLogPart;
    uint32_t  g_fireModLines = 0;       // its weapon lines seen in the fire window
    std::string g_fireModRefusal;       // the last refusal among them
    int       g_bikeRiderSaid = -1;     // the last said: 1 the mod's rider used, 0 not
    int       g_bikeGunSaid = -1;       // the last said: 1 the right arm off the bar (a weapon out), 0 on it
    // 04/12 f: each right-trigger press in a ride with a weapon out, and the projectiles the game fired in the next 0.6 s
    bool      g_fireRtWas = false;
    bool      g_fireWatch = false;
    float     g_fireRtAt = 0.0f;
    uint32_t  g_fireCountAt = 0;
    uint32_t  g_fireHandAt = 0;           // 04/12 j: our hand's shots before the window (vrPlayerHandProjectileCount)
    int       g_fireControls = -1;        // 04/12 j: the player's disabled controls at the press (+0x680)
    bool      g_fireLmbSeen = false;      // 04/12 j: the mod's {Fire} held by us in the window
    int32_t   g_fireType = -1;
    bool      g_fireLmb = false;
    uint32_t  g_fireLines = 0;
    bool      g_fireArmedWas = false;   // 04/12 g: a weapon out last frame
    bool      g_fireHeld = false;       // 04/12 g: the window started with the trigger already held
    // 04/12 g: vr_body's last bike lean / arms to the grips, for the MARK
    float     g_bikeLeanCm = -1.0f, g_bikeHeadGapCm = -1.0f;
    float     g_bikeHandGap[2][2] = { { -1.0f, -1.0f }, { -1.0f, -1.0f } };   // [hand][0 before our reach, 1 after], cm
    // 05/12: d3d9.vrDrivablesBikeHandFromBike, and the last frame's hands for the MARK (vr_body; -1 = not measured)
    bool      g_bikeHandFromBikeOn = true;
    float     g_bikeTiltNote = -1.0f;
    float     g_bikeHandNote[2][6] = { { -1, -1, -1, -1, -1, -1 }, { -1, -1, -1, -1, -1, -1 } };   // lean turn, wrist off, need, elbow mod, elbow ours, pre grip
    // 04/12 h (the 1959 log, the saddle horse; user: "riding the HORSE I'm too close to its head; jumping, its head goes INTO my camera"):
    // the eyes re-fixed on the mod's rider's head once it sits still on a standing mount, and the mount's head / neck hidden near the eyes
    bool      g_mountSeatRestOn = true;   // d3d9.vrDrivablesMountSeatAtRest
    // 06/12 (the 060446 session, the saddle horse: "mounting the horse: the camera moves, goes inside the body")
    bool      g_moHoldOn = true;          // d3d9.vrDrivablesMountHoldView
    bool      g_moNeckSeatOn = true;      // d3d9.vrDrivablesMountNeckFromSeat
    int       g_moState = 0;              // 0 none / done, 1 holding the eyes, 2 placing them on the seat (0.4 s)
    VrVector3 g_moLocal = { };            // the held point in the ride's frame (units, the seat function's unit frame)
    float     g_moStartAt = 0.0f, g_moEndAt = 0.0f;
    bool      g_moTried = false;          // this boarding looked at once
    float     g_footFreezeUntil = -1.0f;  // the on-foot eye kept through a one-frame jump of the game's camera (a mount's clip)
    float     g_moDiagNext = 0.0f;        // the boarding lines (vrDrivablesMountBodyNote)
    VrVector3 g_moDiagSeat = { };
    bool      g_moDiagSeatHave = false;
    uint32_t  g_moFrames = 0, g_moInside = 0;
    float     g_moNearMost = 1e9f, g_moClock = 0.0f, g_moSaidAt = 0.0f;
    float     g_mountHeadHideCm = 25.0f;  // d3d9.vrDrivablesMountHeadHideCm (0 = never hidden, still measured)
    uintptr_t g_mhRoot = 0, g_mhHead = 0, g_mhNeck = 0;   // the mount's 3D root and its 'Bip01 Head' / 'Bip01 Neck2' found under it
    float     g_mhFoundAt = -100.0f;
    float     g_mhMinHead = 1e9f, g_mhMinNeck = 1e9f, g_mhSumHead = 0.0f, g_mhSaidAt = -100.0f;
    float     g_mhLastHead = -1.0f, g_mhLastNeck = -1.0f;   // cm, the last frame (the MARK)
    uint32_t  g_mhFrames = 0, g_mhHidHead = 0, g_mhHidNeck = 0, g_mhLines = 0, g_mhRedone = 0, g_mhKept = 0;
    struct MountHidden { uintptr_t node; float scale; };
    MountHidden g_mhHidden[40];
    uint32_t  g_mhHiddenCount = 0;
    constexpr float MountHiddenScale = 0.0001f;
    // 07/12 (user on the saddle horse: "my body keeps going forward and back with the terrain's height"; the 1905 log): the eyes and our
    // body's neck were held on points fixed in the mount's ROOT frame, and that root stays level ('the root's Z up 0 deg off vertical' in
    // every riding line) while the mod pitches the drawn horse and its rider to the slope (its INI: bMountSlopeAlignment=1, fMountRiderTilt=1,
    // sMountNode=DrvHorseSaddle): the saddle swung under us. The seat's eye point and the rider's neck at rest are carried by the
    // DrvHorseSaddle node's move since they were taken (d3d9.vrDrivablesMountSaddleCarry; the eyes eased over
    // d3d9.vrDrivablesMountSaddleEyeSec, d3d9.vrDrivablesMountSaddleEyes off = the eyes left as before)
    bool      g_sdOn = true;              // d3d9.vrDrivablesMountSaddleCarry
    bool      g_sdEyesOn = true;          // d3d9.vrDrivablesMountSaddleEyes
    float     g_sdEyeSec = 0.4f;          // d3d9.vrDrivablesMountSaddleEyeSec
    uintptr_t g_sdRoot = 0, g_sdNode = 0;
    float     g_sdFoundAt = -100.0f;
    bool      g_sdSeatRefHave = false, g_sdNeckRefHave = false;
    Frame     g_sdSeatRef = { }, g_sdNeckRef = { };   // the saddle node in the root's frame when the seat point / the neck at rest were taken
    VrVector3 g_sdEyeOff = { };           // the eyes' carry now (eased), units in the root's frame
    VrVector3 g_sdNeckOff = { };          // the neck's carry, last frame (for the log)
    bool      g_sdNeckOffHave = false;
    float     g_sdEyeAt = -1.0f;
    float     g_sdCarryMost = 0.0f;       // the largest carry asked over the 2 s window (cm)
    uint32_t  g_sdCarryFrames = 0, g_sdLostFrames = 0;
    // the 2 s measure (vrDrivablesMountBodyNote)
    float     g_sdDiagClock = 0.0f, g_sdDiagSaidAt = 0.0f;
    uint32_t  g_sdDiagFrames = 0;
    float     g_sdNeckFwdMin = 1e9f, g_sdNeckFwdMax = -1e9f, g_sdEyeFwdMin = 1e9f, g_sdEyeFwdMax = -1e9f;
    float     g_sdPitchMin = 1e9f, g_sdPitchMax = -1e9f, g_sdSlopeMin = 1e9f, g_sdSlopeMax = -1e9f;
    uint32_t  g_fireActions = 0;         // 04/12 h: the player's actions seen in the fire window (bit action + 1; bit 0 = none / -1)
    // 03/12 l (the 339d test: "the tank reticles only appear in the SKY; make it like the weapons' LASERS"): the beam's dots
    constexpr uint32_t BeamDots = 14;
    void*     g_beamPrim[BeamDots] = { };
    uint8_t*  g_beamNode[BeamDots] = { };
    float     g_beamRadius0 = 0.0f;
    bool      g_beamFailed = false;
    bool      g_beamShown = false;
    VrVector3 g_retFromNow = { };       // the reticle's line this frame (its start), for the beam
    bool      g_retFromHave = false;
    // 03/12 l: a mount's right-grip tap away from the rein (the mod's weapon draw / holster)
    bool      g_mountGripWas = false;
    float     g_mountGripAt = 0.0f;
    bool      g_mountGripFar = false;
    // 03/12 k (the 5cee test): the hover rides' bank node
    uintptr_t g_rcRoot = 0, g_rcNode = 0;
    VrGameRotation g_rcRest;            // RotControl in the root's frame as boarded (parked: no bank)
    bool      g_rcFresh = false;
    bool      g_chaseSeatSaid = false;
    uint16_t  g_padSaid = 0;
    uint32_t  g_padLines = 0;
    void*     g_altScript = nullptr;   // DrvState.fAltitude
    double    g_altitude = -999.0;
    float     g_vertSpeed = 0.0f;      // m/s, the ride's root
    float     g_rootZStart = 0.0f;
    bool      g_rootZHave = false;
    float     g_rootZ = 0.0f;
    float     g_nextFlightLog = 0.0f;
    uint32_t  g_flightLines = 0;
    // 03/12 d (user in the battle tank: "this tank has no cockpit, the camera must be third person only; I must be able to TURN THE CANNON with
    // the stick"; the mod's text: "Look towards your target to aim the turret", its INI: "turret and gun laid through the camera")
    bool      g_noCockpitOn = true;    // d3d9.vrDrivablesNoCockpitThird
    bool      g_turretOn = true;       // d3d9.vrDrivablesTurretStick
    bool      g_noCockpit = false;     // this ride: tracked or a turret
    bool      g_turretRide = false;
    uintptr_t g_turretNode = 0;
    uintptr_t g_turretRoot = 0;
    float     g_turretYaw = 0.0f;
    float     g_turretSaidAt = 0.0f;
    float     g_turretSaidYaw = 1e9f;
    // 03/12 a (the 5b9a test)
    bool      g_copyOn = true;         // d3d9.vrDrivablesCopyPose
    bool      g_gripOn = true;         // d3d9.vrDrivablesGripHands
    bool      g_exitHoldOn = true;     // d3d9.vrDrivablesExitHold
    bool      g_standLegsOn = true;    // d3d9.vrDrivablesStandFromLegs
    bool      g_bikeCentreOn = true;   // d3d9.vrDrivablesBikeCentre
    // the hands on the ride's grips (handlebars, reins, levers)
    uintptr_t g_gripRoot = 0;
    uintptr_t g_gripNode[2] = { 0, 0 };
    const char* g_gripName[2] = { nullptr, nullptr };
    bool      g_gripPinned[2] = { false, false };
    float     g_gripDist[2] = { 0.0f, 0.0f };
    float     g_gripSaidAt = 0.0f;
    bool      g_gripSearched = false;
    // getting out: the body held back while the mod's exit clip moves the character
    bool      g_exitHolding = false;
    // 03/12 b: the eyes glided in (from the last on-foot camera) and out (from the last seat eyes), the seat's source, the poll's health
    bool      g_camNodeOn = true;      // d3d9.vrDrivablesCameraNode
    bool      g_glideOn = true;        // d3d9.vrDrivablesEyeGlide
    VrVector3 g_lastFootEye = { };
    bool      g_lastFootEyeHave = false;
    VrVector3 g_lastSeatEye = { };
    bool      g_lastSeatEyeHave = false;
    float     g_seatStartAt = -1.0f;
    VrVector3 g_entryFrom = { };
    bool      g_entryGlide = false;
    bool      g_seatFromCache = false;
    uint32_t  g_cacheDrift = 0;
    float     g_lastGoodPoll = 0.0f;
    float     g_exitCloseFor = 0.0f;
    float     g_exitFrom = 0.0f;
    bool      g_mountKeysOn = true;    // d3d9.vrDrivablesMountMoveKeys
    int       g_moveKey[4] = { 0, 0, 0, 0 }; // the game's MoveForward / MoveBack / Jump / Crouch keys (GetControl 0 / 1 / 12 / 8)
    bool      g_moveDown[4] = { false, false, false, false };
    uint32_t  g_fpShown = 0;
    bool      g_fpSaid = false;
    bool      g_stickMountOnly = true; // d3d9.vrDrivablesRightStickMountOnly
    float     g_chaseBack = 6.0f, g_chaseOver = 2.2f;
    bool      g_chaseSaid = false;
    // the buttons' state
    bool      g_keyDown[int(Key::Count)] = { };
    float     g_keyUpAt[int(Key::Count)] = { };
    void*     g_keyScript = nullptr;
    bool      g_keyTried = false;
    uint32_t  g_keyLines = 0;
    bool      g_xWas = false, g_xChord = false, g_yWasX = false;
    float     g_xSince = 0.0f, g_yXSince = 0.0f;
    bool      g_chordWas[8] = { };

    // The renderer's diagnostics
    float     g_nextSummary = 0.0f;
    VrVector3 g_prevRootAt = { };
    bool      g_prevRootHave = false;
    float     g_measuredSpeed = 0.0f;
    int       g_earlyLines = 0;

    // 03/12 g: pad buttons by name (the log)
    std::string padNames(uint16_t bits) {
      static const char* names[16] = { "DUp", "DDown", "DLeft", "DRight", "Start", "Back", "L3", "R3", "LB", "RB", "?", "?", "A", "B", "X", "Y" };
      std::string s;

      for (int i = 0; i < 16; i++) {
        if (bits & (1u << i))
          s += std::string(s.empty() ? "" : " ") + names[i];
      }

      return s.empty() ? std::string("none") : s;
    }

    bool loading() {
      return VrGameMemory::readable(VrGame::LoadingMenu, 4) && rd<uintptr_t>(VrGame::LoadingMenu, 0) != 0;
    }

    bool rideValid() {
      if (!g_ref || !VrGameMemory::readable(g_ref, 0x40) || rd<uint32_t>(g_ref, VrGame::FormId) != g_refId)
        return false;

      uintptr_t vtable = rd<uintptr_t>(g_ref, 0);
      return vtable >= 0x00400000 && vtable < 0x01300000 && !(rd<uint32_t>(g_ref, 0x08) & 0x20);   // 03/12 b: not freed, not deleted
    }

    // 04/12 f: a two-wheeler of the mod: its INI's sRouteClass 'motorcycle' (pre-war motorcycle, light enduro, light scrambler) or 'bicycle'
    // (pedal bicycle, BMX, tandem); not the unicycle ('other'), the hoverbike ('hover') nor a horse
    // 04/12 j: a ride where the mod lets the rider draw a personal weapon (its guide: cars, motorbikes, the bicycle, unicycle, wheelchair, Hopper,
    // pogo stick, hover bike, horses; NOT the skateboard, boats, aircraft, tanks, APC); its INI's bDriveByWeapons=0 refuses one too
    bool rideTakesWeapon() {
      if (g_turretRide || (g_kind != 1 && g_kind != 4))
        return false;

      if (!g_profile)
        return g_kind == 4;

      if (g_profile->driveBy == 0 || g_profile->turret)
        return false;

      const std::string& r = g_profile->route;

      if (r == "boat" || r == "aircraft" || r == "tracked" || r == "industrial" || r == "trailer")
        return false;

      std::string lower = g_profile->cls;

      for (char& ch : lower)
        ch = char(std::tolower(static_cast<unsigned char>(ch)));

      return lower.find("skateboard") == std::string::npos;
    }


    // 04/12 j: the mod's own log read as it grows (in a ride and 3 s after): its drive-by / weapon lines copied into ours, its drive-by state
    // kept from them (so our WeaponToggle taps never fight its own draw / holster)
    void modLogPoll(float now) {
      if (now - g_modLogReadAt < 0.2f)
        return;

      g_modLogReadAt = now;

      if (g_modLogPath.empty()) {
        std::wstring dir = vrModuleDirectory();
        g_modLogPath = dir + L"new_vegas_drivables.log";
      }

      HANDLE h = CreateFileW(g_modLogPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);

      if (h == INVALID_HANDLE_VALUE) {
        if (g_modLogSaid != 0) {
          g_modLogSaid = 0;
          Logger::info("VR: Drivables mod log: new_vegas_drivables.log NOT found next to d3d9.dll: the mod's drive-by lines are not copied here");
        }

        return;
      }

      LARGE_INTEGER size = { };
      GetFileSizeEx(h, &size);
      uint64_t end = uint64_t(size.QuadPart);

      if (g_modLogSaid != 1) {
        g_modLogSaid = 1;
        Logger::info(str::format("VR: Drivables mod log: new_vegas_drivables.log found (", end, " bytes): its drive-by and weapon lines are copied here as 'Drivables mod log:'"));
      }

      if (g_modLogPos == ~0ull || end < g_modLogPos)
        g_modLogPos = end;   // the old part skipped; a new file read from its start

      if (end > g_modLogPos) {
        uint64_t want = std::min<uint64_t>(end - g_modLogPos, 65536);
        std::string buf(size_t(want), '\0');
        LARGE_INTEGER at;
        at.QuadPart = LONGLONG(g_modLogPos);
        DWORD got = 0;

        if (SetFilePointerEx(h, at, nullptr, FILE_BEGIN) && ReadFile(h, buf.data(), DWORD(want), &got, nullptr)) {
          buf.resize(got);
          g_modLogPos += got;
          g_modLogPart += buf;
          size_t nl;

          while ((nl = g_modLogPart.find('\n')) != std::string::npos) {
            std::string line = g_modLogPart.substr(0, nl);
            g_modLogPart.erase(0, nl + 1);

            while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
              line.pop_back();

            bool weaponLine = line.find("driveby") != std::string::npos || line.find("weapon holster") != std::string::npos
              || line.find("horse gun:") != std::string::npos || line.find("weapon transition") != std::string::npos
              || line.find("Pistols only") != std::string::npos || line.find("mounted melee") != std::string::npos
              || line.find("mount approach holsters") != std::string::npos;

            if (!weaponLine || line.find("driveby ai") != std::string::npos)
              continue;

            if (line.find("driveby: armed") != std::string::npos || line.find("driveby: weapon drawn") != std::string::npos
             || line.find("driveby: switched to") != std::string::npos)
              g_modArmed = 1;

            if (line.find("driveby: holstered") != std::string::npos || line.find("driveby: holster on mount") != std::string::npos
             || line.find("holstered by ready-item hold") != std::string::npos) {
              g_modArmed = 0;
              g_modHolsterAt = now;
            }

            if (line.find("weapon holster (wants") != std::string::npos && line.find("-> 0/0") != std::string::npos)
              g_modHolsterAt = now;   // its bicycle / bike rider put the weapon away

            if (g_fireWatch) {
              g_fireModLines++;

              if (line.find("refus") != std::string::npos || line.find("reject") != std::string::npos || line.find("Pistols only") != std::string::npos)
                g_fireModRefusal = line;
            }

            if (g_modLogLines < 400) {
              g_modLogLines++;
              Logger::info(str::format("VR: Drivables mod log: ", line, " (the mod's drive-by now: ",
                g_modArmed == 1 ? "ARMED" : g_modArmed == 0 ? "holstered" : "not told", ")"));
            }
          }

          if (g_modLogPart.size() > 8192)
            g_modLogPart.clear();
        }
      }

      CloseHandle(h);
    }


    bool bikeRoute() {
      return g_kind == 1 && g_profile && (g_profile->route == "motorcycle" || g_profile->route == "bicycle");
    }

    // 05/12 (user: "the mod's MOTORCYCLES are very STIFF to turn"): the mod's own two-wheeler steering numbers, READ ONLY, from its
    // DrivingDynamics::State (NewVegasDrivables.dll 1.0.1, its PDB): the ride being stepped is the mod's thread-local context +0x168
    // (Drivables::CurrentVehicleAngularVelocity, RVA 0x15B9B0, reads it so), its State at +0x152C; ApplyMotorcycleRiderOutput (RVA 0xB8CB0)
    // writes +0x194 the stick the rider control got and +0x198..+0x1C0 MotorcycleRiderControl's output (RVA 0x28AB0): +0x198 the blend w,
    // +0x19C the lateral acceleration commanded (stick x the envelope's g x 9.81, m/s2), +0x1A0 the yaw rate commanded, +0x1A4 the slip
    // angle, +0x1A8 the yaw rate error, +0x1AC the kinematic front angle atan(a L / v2), +0x1B0 / +0x1B4 / +0x1BC its yaw / slip assists,
    // +0x1C0 the angle it asks; +0x28 the front wheel's angle put on the tyre (StepFrame after Ackermann), +0x180 / +0x184 the velocity
    // (m/s), +0x188 the yaw rate (rad/s), +0x18C the drawn lean (rad), +0x234 the lateral acceleration (m/s2). Every byte checked first.
    struct ModBikeNumbers {
      float vx, vy, yawRate, lean, stick, w, aCmd, yawCmd, beta, yawErr, kin, assistYaw, assistSlip, assist, asked, wheel, lat;
    };

    uintptr_t modBikeState() {
      static int checked = 0;   // 0 not yet, 1 ok, -1 refused
      static uintptr_t base = 0;

      if (checked == 0) {
        HMODULE m = GetModuleHandleA("NewVegasDrivables.dll");
        base = reinterpret_cast<uintptr_t>(m);
        static const uint8_t tlsHead[]  = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x8B, 0x0D };
        static const uint8_t tlsTail[]  = { 0x83, 0xEC, 0x10, 0x64, 0xA1, 0x2C, 0x00, 0x00, 0x00, 0x56, 0x8B, 0x34, 0x88, 0x57, 0x80, 0xBE, 0x08, 0x00, 0x00, 0x00, 0x00 };
        static const uint8_t tlsCtx[]   = { 0x8B, 0x86, 0x68, 0x01, 0x00, 0x00 };
        static const uint8_t outWrite[] = { 0xF3, 0x0F, 0x11, 0x81, 0x94, 0x01, 0x00, 0x00, 0x8B, 0x02, 0x89, 0x81, 0x98, 0x01, 0x00, 0x00 };
        static const uint8_t ctlHead[]  = { 0x53, 0x8B, 0xDC, 0x83, 0xEC, 0x08, 0x83, 0xE4, 0xF8, 0x83, 0xC4, 0x04, 0x55, 0x8B, 0x6B, 0x04 };
        static const uint8_t ctlFinal[] = { 0xF3, 0x0F, 0x11, 0x46, 0x28, 0x8B, 0xC6, 0x5F };
        bool ok = base && VrGameMemory::matchesExact(base + 0x15B9B0, tlsHead, sizeof(tlsHead)) && VrGameMemory::matchesExact(base + 0x15B9BC, tlsTail, sizeof(tlsTail))
               && VrGameMemory::matchesExact(base + 0x15B9D8, tlsCtx, sizeof(tlsCtx)) && VrGameMemory::matchesExact(base + 0xB8CC9, outWrite, sizeof(outWrite))
               && VrGameMemory::matchesExact(base + 0x28AB0, ctlHead, sizeof(ctlHead)) && VrGameMemory::matchesExact(base + 0x28F56, ctlFinal, sizeof(ctlFinal));
        checked = ok ? 1 : -1;
        Logger::info(ok ? str::format("VR: Drivables bike steer read: NewVegasDrivables.dll at 0x", std::hex, base, std::dec,
                            " is 1.0.1 as mapped (its rider control, its output and its ride context checked): the mod's own steering numbers read in the 'bike steer' lines")
                        : str::format("VR: Drivables bike steer read: NewVegasDrivables.dll ", base ? "is not the 1.0.1 mapped (bytes differ)" : "not loaded",
                            ": the mod's own steering numbers NOT read"));
      }

      if (checked != 1 || !VrGameMemory::readable(base + 0x15B9B8, 4))
        return 0;

      uintptr_t indexAt = rd<uintptr_t>(base, 0x15B9B8);

      if (!VrGameMemory::readable(indexAt, 4))
        return 0;

      uint32_t index = rd<uint32_t>(indexAt, 0);
      uintptr_t slots = __readfsdword(0x2C);

      if (!slots || index > 1024 || !VrGameMemory::readable(slots + index * 4, 4))
        return 0;

      uintptr_t block = rd<uintptr_t>(slots, index * 4);

      if (!block || !VrGameMemory::readable(block, 0x16C) || rd<uint8_t>(block, 8) == 0)
        return 0;

      uintptr_t ctx = rd<uintptr_t>(block, 0x168);

      if (!ctx || !VrGameMemory::readable(ctx + 0x152C, 0x240))
        return 0;

      return ctx + 0x152C;
    }

    bool modBikeNumbers(ModBikeNumbers& n) {
      uintptr_t st = modBikeState();

      if (!st)
        return false;

      n.vx = rd<float>(st, 0x180);      n.vy = rd<float>(st, 0x184);       n.yawRate = rd<float>(st, 0x188);  n.lean = rd<float>(st, 0x18C);
      n.stick = rd<float>(st, 0x194);   n.w = rd<float>(st, 0x198);        n.aCmd = rd<float>(st, 0x19C);     n.yawCmd = rd<float>(st, 0x1A0);
      n.beta = rd<float>(st, 0x1A4);    n.yawErr = rd<float>(st, 0x1A8);   n.kin = rd<float>(st, 0x1AC);      n.assistYaw = rd<float>(st, 0x1B0);
      n.assistSlip = rd<float>(st, 0x1B4); n.assist = rd<float>(st, 0x1BC); n.asked = rd<float>(st, 0x1C0);   n.wheel = rd<float>(st, 0x28);
      n.lat = rd<float>(st, 0x234);
      const float* all = &n.vx;

      for (size_t i = 0; i < sizeof(ModBikeNumbers) / sizeof(float); i++) {
        if (!std::isfinite(all[i]) || std::fabs(all[i]) > 1.0e5f)
          return false;
      }

      return true;
    }

    // the 'bike steer' window's sums (the mod's own numbers, while turning)
    struct BikeSteerWin {
      uint32_t frames = 0, mismatched = 0, unread = 0;
      float stick = 0, stickMost = 0, aCmd = 0, yawCmd = 0, yaw = 0, yawMost = 0, kin = 0, asked = 0, wheel = 0, wheelMost = 0, lean = 0, leanMost = 0, lat = 0,
            assist = 0, w = 0, speed = 0, beta = 0;
    };
    BikeSteerWin g_bsw;
    uint32_t g_bikeSteerLines = 0;
    uint32_t g_bikeOvershootLines = 0;
    float    g_bikeOvershootSaidAt = -100.0f;

    // 05/12 (user: "the mod's MOTORCYCLES are very STIFF to turn"; d3d9.vrDrivablesBikeTurnAssist): MotorcycleRiderControl (RVA 0x28AB0) adds to its
    // kinematic front angle a yaw-rate feedback (gain x (commanded - real yaw rate)) and a slip feedback, their sum capped; the gains and the cap are
    // hard-coded in ResolveMotorcycleControlPreset (RVA 0x27BA0): class 2 gain 0.05 cap 0.08, class 0 gain 0.1 cap 0.14, the others 0.08 / 0.1 (with
    // the motorcycle flag x1.25 / x1.4 from shared constants) and clamped in the rider control at 0.3 / 0.35 rad. The 051955 log's full-stick turns
    // (0.45 of the commanded yaw at 15 m/s, 0.23 at 25-29) fit the kinematic angle alone with an understeer growing with v2: the feedback as it is
    // closes little of it. The yaw gain and the cap scaled x2.5 (level 1) or x4 (level 2) - the immediates in the preset, the motorcycle multipliers
    // and the two clamps pointed at our own constants -; the slip gain, the crawl lock and SteerMax left as they are. Every site byte-checked against
    // 1.0.1, the values read back and said; level 0 (or the key off) puts the mod's own bytes back
    int   g_bikeAssistKey  = 1;    // d3d9.vrDrivablesBikeTurnAssist
    int   g_bikeAssistMenu = -1;   // vr_options.ini (-1 = not chosen)
    int   g_bikeAssistDone = -2;   // the level now in the mod's code (-2 not tried, -3 refused)
    float g_bkMulKp = 1.25f, g_bkMulCap = 1.4f, g_bkClampKp = 0.3f, g_bkClampCap = 0.35f;   // read by the patched code

    struct BikeImmSite { uint32_t rva; uint8_t op[3]; uint32_t orig; const char* what; };
    const BikeImmSite BikeImmSites[6] = {
      { 0x27BBF, { 0xC7, 0x40, 0x0C }, 0x3D4CCCCD, "class 2 yaw gain" }, { 0x27BCD, { 0xC7, 0x40, 0x14 }, 0x3DA3D70A, "class 2 cap" },
      { 0x27C0D, { 0xC7, 0x40, 0x0C }, 0x3DCCCCCD, "class 0 yaw gain" }, { 0x27C1B, { 0xC7, 0x40, 0x14 }, 0x3E0F5C29, "class 0 cap" },
      { 0x27C57, { 0xC7, 0x40, 0x0C }, 0x3DA3D70A, "class 1+ yaw gain" }, { 0x27C65, { 0xC7, 0x40, 0x14 }, 0x3DCCCCCD, "class 1+ cap" },
    };
    struct BikeDispSite { uint32_t rva; uint8_t op[4]; uint32_t origVa; float* ours; const char* what; };
    const BikeDispSite BikeDispSites[4] = {
      { 0x27C8D, { 0xF3, 0x0F, 0x59, 0x0D }, 0x10631C04, &g_bkMulKp,    "motorcycle yaw gain x1.25" },
      { 0x27C9D, { 0xF3, 0x0F, 0x59, 0x1D }, 0x10631C40, &g_bkMulCap,   "motorcycle cap x1.4" },
      { 0x28DDF, { 0xF3, 0x0F, 0x10, 0x0D }, 0x10631964, &g_bkClampKp,  "the rider control's yaw gain clamp 0.3" },
      { 0x28E31, { 0xF3, 0x0F, 0x10, 0x15 }, 0x1063199C, &g_bkClampCap, "its cap clamp 0.35" },
    };

    int bikeAssistWanted() {
      return std::clamp(g_bikeAssistMenu >= 0 ? g_bikeAssistMenu : g_bikeAssistKey, 0, 2);
    }

    float asFloat(uint32_t bits) {
      float f;
      std::memcpy(&f, &bits, 4);
      return f;
    }

    uint32_t asBits(float f) {
      uint32_t b;
      std::memcpy(&b, &f, 4);
      return b;
    }

    // on the game's main loop: the mod's code brought to the wanted level (once, and at each change)
    void bikeAssistTick() {
      int want = bikeAssistWanted();

      if (g_bikeAssistDone == -3 || want == g_bikeAssistDone)
        return;

      uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA("NewVegasDrivables.dll"));

      if (!base)
        return;

      const float factor = want == 2 ? 4.0f : want == 1 ? 2.5f : 1.0f;
      const uint32_t relocate = uint32_t(base) - 0x10000000u;

      // every site: its opcode, and its operand either the mod's own or the one we wrote for some level
      auto immOk = [&] (const BikeImmSite& s, uint32_t& now) {
        if (!VrGameMemory::matchesExact(base + s.rva, s.op, 3) || !VrGameMemory::readable(base + s.rva + 3, 4))
          return false;

        now = rd<uint32_t>(base, s.rva + 3);
        return now == s.orig || now == asBits(asFloat(s.orig) * 2.5f) || now == asBits(asFloat(s.orig) * 4.0f);
      };
      auto dispOk = [&] (const BikeDispSite& s, uint32_t& now) {
        if (!VrGameMemory::matchesExact(base + s.rva, s.op, 4) || !VrGameMemory::readable(base + s.rva + 4, 4))
          return false;

        now = rd<uint32_t>(base, s.rva + 4);
        return now == s.origVa + relocate || now == uint32_t(reinterpret_cast<uintptr_t>(s.ours));
      };

      uint32_t immNow[6] = { }, dispNow[4] = { };
      bool ok = true;

      for (int i = 0; i < 6 && ok; i++)
        ok = immOk(BikeImmSites[i], immNow[i]);

      for (int i = 0; i < 4 && ok; i++)
        ok = dispOk(BikeDispSites[i], dispNow[i]);

      if (!ok) {
        g_bikeAssistDone = -3;
        Logger::warn("VR: Drivables bike turn assist: NewVegasDrivables.dll's control preset / rider control are not the 1.0.1 bytes mapped: NOT patched (the mod's own steering)");
        return;
      }

      // our constants first (the code may read them as soon as it points at them)
      for (const BikeDispSite& s : BikeDispSites)
        *s.ours = asFloat(rd<uint32_t>(s.origVa + relocate, 0)) * factor;

      std::string said;

      for (int i = 0; i < 6; i++) {
        const BikeImmSite& s = BikeImmSites[i];
        uint32_t value = want ? asBits(asFloat(s.orig) * factor) : s.orig;
        uint8_t from[4], to[4];
        std::memcpy(from, &immNow[i], 4);
        std::memcpy(to, &value, 4);

        if (immNow[i] != value && !VrGameMemory::replaceBytes(base + s.rva + 3, from, to, 4))
          ok = false;

        said += str::format(i ? "; " : "", s.what, " ", asFloat(immNow[i]), " -> ", asFloat(rd<uint32_t>(base, s.rva + 3)));
      }

      for (int i = 0; i < 4; i++) {
        const BikeDispSite& s = BikeDispSites[i];
        uint32_t target = want ? uint32_t(reinterpret_cast<uintptr_t>(s.ours)) : s.origVa + relocate;
        uint8_t from[4], to[4];
        std::memcpy(from, &dispNow[i], 4);
        std::memcpy(to, &target, 4);

        if (dispNow[i] != target && !VrGameMemory::replaceBytes(base + s.rva + 4, from, to, 4))
          ok = false;

        uintptr_t reads = rd<uint32_t>(base, s.rva + 4);
        said += str::format("; ", s.what, " ", asFloat(rd<uint32_t>(dispNow[i], 0)), " -> ",
          VrGameMemory::readable(reads, 4) ? asFloat(rd<uint32_t>(reads, 0)) : -1.0f);
      }

      g_bikeAssistDone = ok ? want : -3;
      Logger::info(str::format("VR: Drivables bike turn assist: ", ok ? "" : "FAILED (left as far as it got; no more tries) ", "level ", want,
        want == 2 ? " (strong: yaw gain and cap x4)" : want == 1 ? " (moderate: yaw gain and cap x2.5)" : " (the mod's own)",
        " (d3d9.vrDrivablesBikeTurnAssist", g_bikeAssistMenu >= 0 ? ", the VR menu's choice" : "", "): ", said));
    }

    uintptr_t playerRoot3rd(uintptr_t pc) {
      uintptr_t state = pc && VrGameMemory::readable(pc + RefRenderState, 4) ? rd<uintptr_t>(pc, RefRenderState) : 0;
      return state && VrGameMemory::readable(state + RenderStateRoot, 4) ? rd<uintptr_t>(state, RenderStateRoot) : 0;
    }

    bool headWorld(VrVector3& at) {
      uintptr_t root = playerRoot3rd(player());
      uintptr_t head = root ? vrFindGameObject(root, "Bip01 Head", 40) : 0;

      if (!head || !VrGameMemory::readable(head + VrGame::ObjectWorldTranslation, 12))
        return false;

      at = rd<VrVector3>(head, VrGame::ObjectWorldTranslation);
      return std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z);
    }

    // 04/12 b: the game's knock state of the player (MiddleHighProcess +0x13C: 1/2 pushed down, 3/4 knocked out, 5 getting up, 6 its idle
    // ending, 0 standing; vr_body.cpp's knockState), -1 unread
    int knockStateNow() {
      uintptr_t pc = player();
      uintptr_t process = pc && VrGameMemory::readable(pc + VrGame::ActorProcess, 4) ? rd<uintptr_t>(pc, VrGame::ActorProcess) : 0;
      return process && VrGameMemory::readable(process + 0x13C, 1) ? int(rd<uint8_t>(process, 0x13C)) : -1;
    }

    void boot() {
      float now = clockNow();

      if (now - g_bootTriedAt < 2.0f)
        return;

      g_bootTriedAt = now;

      if (!vrNvseAvailable() || !player())
        return;

      static void* loaded = vrNvseCompile("ref rWho\nfloat wqV\nBegin Function { rWho }\nlet wqV := 0\n"
                                          "if IsModLoaded \"New Vegas Drivables.esm\"\nlet wqV := 1\nendif\nSetFunctionValue wqV\nEnd\n");
      double value = 0.0;

      if (!loaded || !vrNvseNumber(loaded, reinterpret_cast<void*>(player()), value)) {
        Logger::warn("VR: Drivables: the 'is the mod loaded' script did not run: nothing done for New Vegas Drivables");
        g_boot = Boot::Absent;
        return;
      }

      if (value < 0.5) {
        Logger::info("VR: Drivables: New Vegas Drivables.esm not loaded: nothing to do (d3d9.vrDrivables)");
        g_boot = Boot::Absent;
        return;
      }

      // its quest, for the plugin's index in this load order
      void* questScript = vrNvseCompile("ref rWho\nref wqQ\nBegin Function { rWho }\nlet wqQ := GetFormFromMod \"New Vegas Drivables.esm\" \"47B423\"\n"
                                        "SetFunctionValue wqQ\nEnd\n");
      void* quest = nullptr;

      if (questScript && vrNvseForm(questScript, reinterpret_cast<void*>(player()), quest) && quest
       && VrGameMemory::readable(uintptr_t(quest), 0x10))
        g_pluginIndex = rd<uint32_t>(uintptr_t(quest), VrGame::FormId) >> 24;

      // DrvState's variables by name (xNVSE's GetVariable / GetRefVariable on the quest found by its id); the editor ID's way if those
      // do not compile
      const char* how = "GetVariable on GetFormFromMod 47B423";
      g_kindScript = vrNvseCompile("ref rWho\nref wqQ\nfloat wqK\nBegin Function { rWho }\n"
                                   "let wqQ := GetFormFromMod \"New Vegas Drivables.esm\" \"47B423\"\n"
                                   "if eval (IsFormValid wqQ) == 0\nSetFunctionValue -1\nreturn\nendif\n"
                                   "let wqK := (GetVariable \"iRideKind\" wqQ) + 10 * (GetVariable \"iAirborne\" wqQ)\nSetFunctionValue wqK\nEnd\n");
      g_refScript = vrNvseCompile("ref rWho\nref wqQ\nref wqR\nBegin Function { rWho }\n"
                                  "let wqQ := GetFormFromMod \"New Vegas Drivables.esm\" \"47B423\"\n"
                                  "let wqR := GetRefVariable \"rRide\" wqQ\nSetFunctionValue wqR\nEnd\n");
      g_speedScript = vrNvseCompile("ref rWho\nref wqQ\nfloat wqK\nBegin Function { rWho }\n"
                                    "let wqQ := GetFormFromMod \"New Vegas Drivables.esm\" \"47B423\"\n"
                                    "let wqK := GetVariable \"fSpeed\" wqQ\nSetFunctionValue wqK\nEnd\n");

      if (!g_kindScript || !g_refScript || !g_speedScript) {
        how = "the editor ID DrvState";
        g_kindScript  = vrNvseCompile("ref rWho\nfloat wqK\nBegin Function { rWho }\nlet wqK := DrvState.iRideKind + 10 * DrvState.iAirborne\nSetFunctionValue wqK\nEnd\n");
        g_refScript   = vrNvseCompile("ref rWho\nref wqR\nBegin Function { rWho }\nlet wqR := DrvState.rRide\nSetFunctionValue wqR\nEnd\n");
        g_speedScript = vrNvseCompile("ref rWho\nfloat wqK\nBegin Function { rWho }\nlet wqK := DrvState.fSpeed\nSetFunctionValue wqK\nEnd\n");
      }

      if (!g_kindScript || !g_refScript) {
        Logger::warn("VR: Drivables: DrvState's variables could not be read (neither GetVariable nor the editor ID compiled): nothing done for the mod");
        g_boot = Boot::Absent;
        return;
      }

      // 03/12 g (the 56b2 log had no height: whether the Vertibird climbed could not be told): DrvState's fAltitude, for the flight line
      g_altScript = vrNvseCompile("ref rWho\nref wqQ\nfloat wqK\nBegin Function { rWho }\n"
                                  "let wqQ := GetFormFromMod \"New Vegas Drivables.esm\" \"47B423\"\n"
                                  "let wqK := GetVariable \"fAltitude\" wqQ\nSetFunctionValue wqK\nEnd\n");

      if (!g_altScript)
        g_altScript = vrNvseCompile("ref rWho\nfloat wqK\nBegin Function { rWho }\nlet wqK := DrvState.fAltitude\nSetFunctionValue wqK\nEnd\n");

      loadProfiles();

      // 02/12 d: the mod's own commands for the ride's fuel and state (their parameters are not documented: the forms that compile are used)
      {
        const char* head = "ref rWho\nref wqQ\nref wqR\nfloat wqK\nBegin Function { rWho }\nlet wqQ := GetFormFromMod \"New Vegas Drivables.esm\" \"47B423\"\n"
                           "let wqR := GetRefVariable \"rRide\" wqQ\nif eval (IsFormValid wqR) == 0\nSetFunctionValue -999\nreturn\nendif\n";
        const char* forms[3] = { "let wqK := %s wqR\n", "let wqK := wqR.%s\n", "let wqK := %s\n" };
        const char* names[3] = { "with the ride as its argument", "called on the ride", "with no argument" };
        auto make = [&] (const char* cmd, void*& out, const char*& how) {
          for (int i = 0; i < 3 && !out; i++) {
            char line[96];
            std::snprintf(line, sizeof(line), forms[i], cmd);
            out = vrNvseCompile((std::string(head) + line + "SetFunctionValue wqK\nEnd\n").c_str());

            if (out)
              how = names[i];
          }
        };
        // 02/12 e: the game's own MoveForward / MoveBack keys (the horse's walk by its keys, d3d9.vrDrivablesMountMoveKeys)
        // 03/12 f: also the Jump and Crouch keys (the Vertibird's "Hold {Jump} to climb", "Hold {Crouch} to descend")
        for (int c = 2; c < 4; c++) {
          void* gc = vrNvseCompile(c == 2 ? "ref rWho\nBegin Function { rWho }\nSetFunctionValue (GetControl 12)\nEnd\n"
                                          : "ref rWho\nBegin Function { rWho }\nSetFunctionValue (GetControl 8)\nEnd\n");
          double v = 0.0;

          if (gc && vrNvseNumber(gc, reinterpret_cast<void*>(player()), v))
            g_moveKey[c] = int(v);
        }

        for (int c = 0; c < 2; c++) {
          void* gc = vrNvseCompile(c == 0 ? "ref rWho\nBegin Function { rWho }\nSetFunctionValue (GetControl 0)\nEnd\n"
                                          : "ref rWho\nBegin Function { rWho }\nSetFunctionValue (GetControl 1)\nEnd\n");
          double v = 0.0;

          if (gc && vrNvseNumber(gc, reinterpret_cast<void*>(player()), v))
            g_moveKey[c] = int(v);
        }

        Logger::info(str::format("VR: Drivables buttons: the game's MoveForward key ", g_moveKey[0], ", MoveBack ", g_moveKey[1], " (held from the left stick on a horse), Jump ",
          g_moveKey[2], ", Crouch ", g_moveKey[3], " (held by B / the left stick's click in an aircraft: climb / descend)"));
        make("DrvGetFuel", g_fuelScript, g_fuelHow);
        make("DrvGetRideState", g_rideStateScript, g_stateHow);
        Logger::info(str::format("VR: Drivables: the mod's DrvGetFuel ", g_fuelHow, ", DrvGetRideState ", g_stateHow, " (read each second in a ride, for the log)"));
      }
      g_boot = Boot::Ready;
      Logger::info(str::format("VR: Drivables: New Vegas Drivables.esm loaded at index 0x", std::hex, g_pluginIndex, std::dec, " (its DrvState quest ",
        quest ? "found" : "NOT found", "); DrvState read by ", how, " every ", g_pollSeconds, " s riding (0.5 s on foot); seat eyes ",
        g_seatEyesOn ? "on" : "off", ", first person kept ", g_firstOn ? "on" : "off", ", our third person ", g_thirdOn ? "on" : "off",
        ", tilt ", g_tiltOn ? "on" : "off", " (aircraft ", g_airTiltOn ? "on" : "off", ")"));
    }

    bool nodeLocal(uintptr_t root, const Frame& f, const char* name, VrVector3& out) {
      uintptr_t node = vrFindGameObject(root, name, 24);

      if (!node || !VrGameMemory::readable(node + VrGame::ObjectWorldTranslation, 12))
        return false;

      out = toLocal(f, rd<VrVector3>(node, VrGame::ObjectWorldTranslation));
      return true;
    }

    // 07/12: a frame's axes made unit length
    Frame unitFrame(Frame f) {
      float xl = vrLength(f.x), yl = vrLength(f.y), zl = vrLength(f.z);
      f.x = xl > 1e-4f ? f.x * (1.0f / xl) : VrVector3 { 1.0f, 0.0f, 0.0f };
      f.y = yl > 1e-4f ? f.y * (1.0f / yl) : VrVector3 { 0.0f, 1.0f, 0.0f };
      f.z = zl > 1e-4f ? f.z * (1.0f / zl) : VrVector3 { 0.0f, 0.0f, 1.0f };
      return f;
    }

    // 07/12: a mount's saddle node (DrvHorseSaddle, the mod's sMountNode of all its 15 horses) in its root's frame: its place (units) and
    // its axes (d3d9.vrDrivablesMountSaddleCarry; found again every 2 s, like the mount's head)
    bool saddleInRoot(uintptr_t root, const Frame& rootWorld, Frame& out) {
      if (g_kind != 4 || !root)
        return false;

      float now = clockNow();

      if (root != g_sdRoot || now - g_sdFoundAt > 2.0f) {
        g_sdRoot = root;
        g_sdFoundAt = now;
        g_sdNode = vrFindGameObject(root, "DrvHorseSaddle", 40);
      }

      if (!g_sdNode || !VrGameMemory::readable(g_sdNode, VrGame::ObjectWorldScale + 4))
        return false;

      Frame r = unitFrame(rootWorld);
      Frame s = unitFrame(frameOf(g_sdNode));
      auto dir = [&] (const VrVector3& v) { return VrVector3 { vrDot(v, r.x), vrDot(v, r.y), vrDot(v, r.z) }; };
      out.t = toLocal(r, s.t);
      out.x = dir(s.x);
      out.y = dir(s.y);
      out.z = dir(s.z);
      return std::isfinite(out.t.x) && std::isfinite(out.t.y) && std::isfinite(out.t.z) && std::isfinite(out.x.x) && std::isfinite(out.y.y)
        && std::isfinite(out.z.z) && vrLength(out.t) < 6.0f * U;
    }

    // 07/12: a point in the root's frame, taken while the saddle was at 'ref', carried by the saddle's move since then (its pitch to the
    // slope, its lift); false (the point as it was) without the saddle, or past 1.5 m
    bool saddleCarry(uintptr_t root, const Frame& rootWorld, const Frame& ref, const VrVector3& p, VrVector3& out) {
      Frame now;

      if (!saddleInRoot(root, rootWorld, now))
        return false;

      out = toWorld(now, toLocal(ref, p));
      return std::isfinite(out.x) && std::isfinite(out.y) && std::isfinite(out.z) && vrLength(out - p) < 1.5f * U;
    }

    // 07/12: the saddle's place taken with the seat point and / or the rider's neck at rest (the carry's reference)
    void saddleTakeRef(bool seat, bool neck, uintptr_t root, const Frame& rootWorld, const char* why) {
      Frame s;

      if (!saddleInRoot(root, rootWorld, s))
        return;

      if (seat) {
        g_sdSeatRef = s;
        g_sdSeatRefHave = true;
      }

      if (neck) {
        g_sdNeckRef = s;
        g_sdNeckRefHave = true;
      }

      Logger::info(str::format("VR: Drivables mount saddle: its node taken with ", seat && neck ? "the seat point and the rider's neck" : seat ? "the seat point" : "the rider's neck",
        " (", why, "): ", cm(s.t), " cm in the ride's frame, its Y axis ", int(s.y.x * 100.0f), " ", int(s.y.y * 100.0f), " ", int(s.y.z * 100.0f), " % (",
        g_sdOn ? "carried from here: d3d9.vrDrivablesMountSaddleCarry" : "NOT carried: d3d9.vrDrivablesMountSaddleCarry off, measured only", ")"));
    }

    std::string axisName(const VrVector3& d) {
      if (std::fabs(d.x) > 0.999f)
        return d.x > 0.0f ? "+X" : "-X";

      if (std::fabs(d.y) > 0.999f)
        return d.y > 0.0f ? "+Y" : "-Y";

      return str::format("(", d.x, ", ", d.y, ")");
    }

    // a level direction in the root's frame, snapped onto an axis within 15 degrees
    bool setForward(VrVector3 dir, const char* from, const char* extra) {
      dir.z = 0.0f;
      float l = std::hypot(dir.x, dir.y);

      if (l < 1e-4f)
        return false;

      dir = dir * (1.0f / l);
      VrVector3 raw = dir;
      const VrVector3 axes[4] = { { 1.0f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f } };

      for (const VrVector3& a : axes) {
        if (vrDot(a, dir) > 0.9659f)
          dir = a;
      }

      g_fwdLocal = dir;
      g_fwdKnown = true;
      g_fwdFrom = from;
      Logger::info(str::format("VR: Drivables frame: the ride's forward is its root's ", axisName(dir), " (", std::atan2(raw.x, raw.y) * 57.2957795f,
        " deg from +Y measured, ", extra, "; from ", from, ")"));
      return true;
    }

    void findForward(uintptr_t root) {
      if (!g_nodeFwdOn || g_fwdKnown || g_fwdTries >= 20)
        return;

      g_fwdTries++;
      Frame f = frameOf(root);
      VrVector3 fl, fr, rl, rr, yoke, seat;
      bool hfl = nodeLocal(root, f, "WheelFL", fl), hfr = nodeLocal(root, f, "WheelFR", fr);
      bool hrl = nodeLocal(root, f, "WheelRL", rl), hrr = nodeLocal(root, f, "WheelRR", rr);

      if ((hfl || hfr) && (hrl || hrr)) {
        VrVector3 front = hfl && hfr ? (fl + fr) * 0.5f : hfl ? fl : fr;
        VrVector3 rear  = hrl && hrr ? (rl + rr) * 0.5f : hrl ? rl : rr;
        setForward(front - rear, "its wheels (WheelF* ahead of WheelR*)", str::format("the axles ", vrLength(front - rear) / U * 100.0f, " cm apart").c_str());
        return;
      }

      // 02/12 e (the 41e5 log: the aeroplane's 'PlanePilotSeat' at -20 -7 -2 cm, its yoke 21 cm from it, a forward 70 degrees off +X,
      // the seat then put 75 cm aside by fDriverSeatSide on that wrong axis): its nodes sit on animated parents, not usable; the
      // mod's models' +X stays (every wheeled ride and the learned ones) unless d3d9.vrDrivablesYokeForward
      if (g_yokeOn && nodeLocal(root, f, "PlaneYoke", yoke) && nodeLocal(root, f, "PlanePilotSeat", seat)) {
        setForward(yoke - seat, "its yoke ahead of its pilot seat (PlaneYoke - PlanePilotSeat)", str::format("the yoke ", vrLength(yoke - seat) / U * 100.0f,
          " cm from the seat; the seat at ", cm(seat), " cm").c_str());
        return;
      }

      uintptr_t base = g_ref && VrGameMemory::readable(g_ref + VrGame::RefBaseForm, 4) ? rd<uintptr_t>(g_ref, VrGame::RefBaseForm) : 0;
      int baseType = base && VrGameMemory::readable(base, 0x10) ? int(rd<uint8_t>(base, VrGame::FormType)) : -1;

      if (baseType == 43) {   // a creature (the horses): the actor's root turns with its heading, its model faces +Y
        setForward(VrVector3 { 0.0f, 1.0f, 0.0f }, "a creature's root (+Y, the game's own)", "the rule for actors");
        return;
      }

      // 03/12 g (the 56b2 log said '+Y assumed' 9 times while every summary and MARK used +X, d3d9.vrDrivablesDefaultForwardX, and the
      // motion confirmed +X 86-94 deg each time): the line now says the axis really in use
      if (g_fwdTries == 20)
        Logger::info(str::format("VR: Drivables frame: no wheels / yoke nodes found in the ride's 3D after 20 reads: its forward stays ", axisName(g_fwdLocal),
          " (", g_fwdFrom, ") until its motion says otherwise"));
    }

    // 02/12 d (the 9736 / d910 / 52ba logs, the eyes from the head bone against the mod's INI, in units: racer 84 / fSeat1stZ 86, aeroplane
    // 174 / 174, interceptor 105 / 100, hoverbike 107 / 110, motorcycle 108 / 100, scout car 122 / 116, buggy 91 / 100; the side against
    // fDriverSeatSide: scout car 35 / 36, interceptor -35 / -35.7, racer 0 / 0, tracked hull 54 / 55; but the touring car 137 / 100 and
    // the hot rod 117 / 100: the mod's seated body sits high there): fSeat1stZ is the mod's own first-person eye height over the ride's
    // root and fDriverSeatSide the driver's side (+ = the ride's left): used when present (d3d9.vrDrivablesSeatFromIni), not on mounts;
    // the forward stays the head's (fSeat1stFwd differs from it by 20-55 units in the cars)
    VrVector3 seatUsedLocal() {
      VrVector3 l = g_seatLocal;

      // 03/12 a (the 5b9a log: the pre-war motorcycle's eyes 13 cm aside, its rider leaning at the fix; user: "sitting on the motorbikes is
      // bugged"): a single-track ride's rider sits on its centre line (d3d9.vrDrivablesBikeCentre)
      // 03/12 k (the 5cee log, the ground-effect hoverbike: the seat fixed at 13 31 101 units = 45 cm LEFT of its centre line, the feet at 46 cm,
      // taken while the mod's rider was still climbing on from the side; its NIF's 'HoverSeat' at Y 0; standing still (MARK #18) the rider's head
      // 25 cm and its pelvis 56 cm right of our eyes: "the camera leaves the head"): the hover rides too
      if (g_bikeCentreOn && g_profile && (g_profile->route == "motorcycle" || g_profile->route == "bicycle" || g_profile->route == "hover")) {
        VrVector3 left = { -g_fwdLocal.y, g_fwdLocal.x, 0.0f };
        l = l - left * vrDot(l, left);
      }

      // 04/12 b (the 88c8 log, the ground-effect hoverbike: the seat fixed 6 s after boarding 'it never held still' at -44 56 139 cm, its rider
      // lagging the ride; the NIF's 'HoverSeat' at -6 0 83 cm; the mod's own camera 83-95 cm ahead of our eyes in MARK #19-#21 and the 'Body
      // diag' lines (5.7 to 23 m/s alike), and its INI's first-person eye at fSeat1stFwd 0, fSeat1stZ 110 units = 157 cm): a hover ride's eyes
      // over its HoverSeat along the forward (+ the 8 cm ahead of the head rule), the measured height kept (d3d9.vrDrivablesHoverSeatNode)
      if (g_hoverSeatOn && g_profile && g_profile->route == "hover" && g_ref) {
        uintptr_t root = reference3D(g_ref);

        if (root && root != g_hoverSeatRoot) {
          g_hoverSeatRoot = root;
          VrVector3 hs;
          g_hoverSeatHave = nodeLocal(root, frameOf(root), "HoverSeat", hs);
          g_hoverSeatLocal = hs;
          g_hoverSeatSaid = false;
        }

        if (g_hoverSeatHave) {
          float ahead = vrDot(g_hoverSeatLocal, g_fwdLocal);
          float want = ahead + 0.08f * U;
          float was = vrDot(l, g_fwdLocal);

          if (std::abs(was - want) > 0.15f * U) {
            l = l + g_fwdLocal * (want - was);

            if (!g_hoverSeatSaid) {
              g_hoverSeatSaid = true;
              Logger::info(str::format("VR: Drivables seat: the hover ride's eyes moved ", (want - was) / U * 100.0f, " cm along its forward onto its HoverSeat (",
                ahead / U * 100.0f, " cm + 8 cm ahead; the seat had been fixed from the mod's rider's head; d3d9.vrDrivablesHoverSeatNode)"));
            }
          }
        }
      }

      if (!g_iniSeatOn || !g_profile || g_kind == 4)
        return l;

      // 02/12 e (the 41e5 log: the skateboard's eyes 135 cm by fSeat1stZ 95 for a STANDING rider whose head was at 168; the tanks' 285 / 350
      // against heads at 231 / 254): not for a standing rider, and not more than 20 cm over the head (the tanks' turret-top camera)
      if (g_profile->hasZ && !g_standing && g_profile->seat1stZ <= l.z + 0.20f * U)
        l.z = g_profile->seat1stZ;

      if (g_profile->hasSide) {
        VrVector3 left = { -g_fwdLocal.y, g_fwdLocal.x, 0.0f };
        l = l - left * vrDot(l, left) + left * g_profile->driverSide;
      }

      return l;
    }

    // 03/12 d: the turret's node ('Turret' in the Pershing / Commonwealth tank NIFs) and its yaw off the hull's forward (degrees)
    bool turretYaw(uintptr_t root, const Frame& f, VrVector3& turretFwd, float& yawDeg) {
      if (root != g_turretRoot) {
        g_turretRoot = root;
        g_turretNode = vrFindGameObject(root, "Turret", 24);
      }

      if (!g_turretNode || !VrGameMemory::readable(g_turretNode + VrGame::ObjectWorldRotation, 36))
        return false;

      float r[9];
      std::memcpy(r, reinterpret_cast<const void*>(g_turretNode + VrGame::ObjectWorldRotation), sizeof(r));
      VrVector3 tx = { r[0], r[3], r[6] }, ty = { r[1], r[4], r[7] };
      turretFwd = tx * g_fwdLocal.x + ty * g_fwdLocal.y;   // the hull's forward axis carried by the turret
      VrVector3 hull = f.x * g_fwdLocal.x + f.y * g_fwdLocal.y;
      yawDeg = std::remainder((std::atan2(turretFwd.x, turretFwd.y) - std::atan2(hull.x, hull.y)) * 57.2957795f, 360.0f);
      return std::isfinite(yawDeg);
    }

    void resetSeat() {
      g_followHave = false;   // 03/12 f
      g_seatHave = false;
      g_seatFixed = false;
      g_lastSampleHave = false;
      g_seatFrom = "none";
      g_driftCount = 0;
      g_sdSeatRefHave = false;   // 07/12: the saddle's reference taken again with the seat
    }

    // 02/12 c: the rider's legs (seated or standing, as the mod posed them) and feet, for the log and a standing ride's floor
    void measureLegs(const Frame& f, const VrVector3& local) {
      uintptr_t r3 = playerRoot3rd(player());
      VrVector3 thighL, calfL, footL, footR;
      auto bone = [&] (const char* name, VrVector3& out) {
        uintptr_t n = r3 ? vrFindGameObject(r3, name, 40) : 0;

        if (!n || !VrGameMemory::readable(n + VrGame::ObjectWorldTranslation, 12))
          return false;

        out = toLocal(f, rd<VrVector3>(n, VrGame::ObjectWorldTranslation));
        return true;
      };
      bool legs = bone("Bip01 L Thigh", thighL) && bone("Bip01 L Calf", calfL);
      bool fl = bone("Bip01 L Foot", footL), fr = bone("Bip01 R Foot", footR);
      float thighDeg = -1.0f;

      if (legs) {
        VrVector3 d = calfL - thighL;
        float l = vrLength(d);
        thighDeg = l > 1.0f ? std::acos(std::clamp(std::fabs(d.z) / l, 0.0f, 1.0f)) * 57.2957795f : -1.0f;
      }

      // 03/12 a: the mod's pose sample (the ride's frame, cm): pelvis, knees, feet, hands, the rider's facing against the ride's forward
      {
        VrVector3 pel, calfR, handL, handR;
        bool hp = bone("Bip01 Pelvis", pel), hc = bone("Bip01 R Calf", calfR), hl = bone("Bip01 L Hand", handL), hr = bone("Bip01 R Hand", handR);
        float facing = -999.0f;
        uintptr_t r3now = playerRoot3rd(player());

        if (r3now && VrGameMemory::readable(r3now + VrGame::ObjectWorldRotation, 36)) {
          float rr[9];
          std::memcpy(rr, reinterpret_cast<const void*>(r3now + VrGame::ObjectWorldRotation), sizeof(rr));
          VrVector3 fwWorld = f.x * g_fwdLocal.x + f.y * g_fwdLocal.y;
          VrVector3 rf = { rr[1], rr[4], rr[7] };
          facing = (std::atan2(rf.x, rf.y) - std::atan2(fwWorld.x, fwWorld.y)) * 57.2957795f;
          facing = std::remainder(facing, 360.0f);
        }

        Logger::info(str::format("VR: Drivables pose: the mod's rider (cm in the ride's frame): pelvis ", hp ? cm(pel) : std::string("-"), " | knees L ",
          legs ? cm(calfL) : std::string("-"), " R ", hc ? cm(calfR) : std::string("-"), " | feet L ", fl ? cm(footL) : std::string("-"), " R ", fr ? cm(footR) : std::string("-"),
          " | hands L ", hl ? cm(handL) : std::string("-"), " R ", hr ? cm(handR) : std::string("-"), " | its root faces ", facing, " deg from the ride's forward",
          " (d3d9.vrDrivablesCopyPose ", g_copyOn ? "on: our body takes this pose" : "off", ")"));
      }

      g_feetHave = fl || fr;
      g_feetLocal = fl && fr ? (footL.z < footR.z ? footL : footR) : fl ? footL : footR;
      Logger::info(str::format("VR: Drivables seat: the rider as the mod posed it: the left thigh ", thighDeg, " deg from vertical (near 0 standing, near 90 seated); the feet ",
        g_feetHave ? str::format(g_feetLocal.z / U * 100.0f, " cm over the ride's root, ", (local.z - g_feetLocal.z) / U * 100.0f, " cm under the eyes") : std::string("not found"),
        "; the INI says ", g_profile ? (g_profile->standing ? "a STANDING rider" : "a seated rider") : "nothing", " -> our body ",
        g_copyOn ? "in the mod's own pose (d3d9.vrDrivablesCopyPose)" : g_standOn && g_standing && g_feetHave ? "STANDING on the feet's level" : "seated"));

      // 03/12 a (the 5b9a log: the light enduro's thigh 26 deg, the eyes 144 cm over the feet; the unicycle's 15 deg, 158 cm: the mod stands
      // those riders, the INI says nothing): standing by the pose itself (d3d9.vrDrivablesStandFromLegs)
      if (g_standLegsOn && !g_standing && g_feetHave && thighDeg >= 0.0f && thighDeg < 35.0f && local.z - g_feetLocal.z > 1.30f * U) {
        g_standing = true;
        Logger::info(str::format("VR: Drivables seat: the mod's rider STANDS (the thigh ", thighDeg, " deg, the eyes ", (local.z - g_feetLocal.z) / U * 100.0f,
          " cm over the feet): our body standing (d3d9.vrDrivablesStandFromLegs)"));
      }
      VrVector3 used = seatUsedLocal();
      Logger::info(str::format("VR: Drivables seat: the eyes used ", cm(used), " cm (root X Y Z; the head's ", cm(local), "; d3d9.vrDrivablesSeatFromIni ",
        g_iniSeatOn && g_profile && g_kind != 4 ? str::format("on: height ", g_profile->hasZ ? "fSeat1stZ" : "the head's", ", side ",
        g_profile->hasSide ? "fDriverSeatSide" : "the head's") : std::string("not used"), ")"));
    }

    // The seat's eye point: the seated character's head bone in the ride's frame, plus the eye's place over it (in the ride's axes)
    void measureSeat(uintptr_t root, float now) {
      Frame f = frameOf(root);
      VrVector3 head;
      bool haveHead = headWorld(head);
      VrVector3 local = { };
      bool sane = false;

      if (haveHead) {
        // 02/12 b: the eye's 'ahead' is added along the ride's forward where the seat is used (that axis may be found later)
        local = toLocal(f, head) + VrVector3 { 0.0f, 0.0f, g_eyeOverHead * 0.01f * U };
        // 03/12 g (the 56b2 bomber: 'the character's head is 12.2236 m from the ride (not seated in it?)' -> the eyes on the INI's
        // fSeat1stFwd 761 / fSeat1stZ 280 units, the MARKs #18-19: the mod's pilot's head 1.3 m BEHIND our eyes, the body behind; its
        // cockpit is 11-12 m ahead of its root (31 x 52 m, its bound 26.4 m)): a head within the ride's own bound is seated in it
        sane = vrLength(local) < std::max(6.0f * U, g_boundRadius + 1.0f * U);
      }

      float since = now - g_enteredAt;

      if (!sane) {
        // only while nothing better: the INI's seat values (their meaning not proved: logged as such), or 1.2 m over the ride's root
        if (!g_seatHave || g_seatFrom != std::string("head")) {
          const Profile* p = g_profile;
          VrVector3 l = p && p->has1st ? g_fwdLocal * p->seat1stFwd + VrVector3 { 0.0f, 0.0f, p->seat1stZ } : VrVector3 { 0.0f, 0.0f, 1.2f * U };
          const char* from = p && p->has1st ? "the INI's fSeat1stFwd / fSeat1stZ" : "1.2 m over the ride's root";
          // 03/12 g: an aircraft's own PlaneCamera node (its first-person eye) before the INI's numbers (d3d9.vrDrivablesCameraNode)
          uintptr_t cam = g_camNodeOn && g_kind == 2 ? vrFindGameObject(root, "PlaneCamera", 24) : 0;

          if (cam && VrGameMemory::readable(cam + VrGame::ObjectWorldTranslation, 12)) {
            l = toLocal(f, rd<VrVector3>(cam, VrGame::ObjectWorldTranslation));
            from = "the aircraft's PlaneCamera node";
          }

          bool changed = !g_seatHave || vrLength(l - g_seatLocal) > 1.0f;
          g_seatLocal = l;
          g_seatHave = true;
          g_seatFrom = from;

          if (changed)
            Logger::warn(str::format("VR: Drivables seat: the character's head ", haveHead ? str::format("is ", vrLength(toLocal(f, head)) / U, " m from the ride (not seated in it?)")
              : std::string("bone not found"), ": the eyes at ", g_seatFrom, " (", cm(l), " cm right/forward/up of the ride's root; NOT proved)"));
        }

        return;
      }

      // 03/12 h (the 8aa3 log: in the Vertibird and the alien craft the mod's rider's head 40-365 cm from the fixed seat point while flying,
      // 4-12 cm standing; 'our neck's place 100-295 cm from the mod's rider's neck'; MARK #3 / #7: the pelvis 1-1.9 m from our eyes): the
      // rider's neck in the ride's frame, taken while it stands still, is where our copied body is held in an aircraft (vrDrivablesRiderNeck)
      // 04/12 h (the 1959 log, the saddle horse: the eyes fixed 1.33 s after boarding at -1 42 224 cm with the mod's rider's pelvis at
      // -1 28 153 and its hands at 44-46 = still sliding onto the saddle; the same horse class fixed 2.36 s / 2.84 s after boarding in
      // the 88c8 / 339d logs at 0 16 227 / -4 11 227 with the pelvis at 0 8 155 / -3 4 155 and the neck at rest 0 10 211 / -1 5 211,
      // 17-18 cm from the eye point; here the neck at rest 5 -11 210 = 56.9 cm from it; 'the head bone 42-94 cm from the fixed seat point'
      // the whole ride; MARK #30: our body's neck 71 cm behind the eyes): on a mount the rest sample waits 2.5 s and the rider's head still
      // (3 cm over a 0.25 s read), and the eyes are re-fixed there (d3d9.vrDrivablesMountSeatAtRest)
      static VrVector3 restPrev = { };
      static bool restPrevHave = false;
      bool mountRest = g_kind == 4 && g_mountSeatRestOn;
      bool headStill = !mountRest || (restPrevHave && vrLength(local - restPrev) < 0.03f * U);
      restPrev = local;
      restPrevHave = true;

      if (g_seatFixed && !g_neckRestHave && g_measuredSpeed < 0.3f && now - g_enteredAt >= (mountRest ? 2.5f : 1.2f) && headStill) {
        uintptr_t r3 = playerRoot3rd(player());
        uintptr_t n = r3 ? vrFindGameObject(r3, "Bip01 Neck1", 40) : 0;

        if (n && VrGameMemory::readable(n + VrGame::ObjectWorldTranslation, 12)) {
          VrVector3 nl = toLocal(f, rd<VrVector3>(n, VrGame::ObjectWorldTranslation));

          if (vrLength(nl - g_seatLocal) < 1.0f * U) {
            g_neckRestLocal = nl;
            g_neckRestHave = true;
            Logger::info(str::format("VR: Drivables pose: the mod's rider's neck taken standing still at ", cm(nl), " cm in the ride's frame (",
              vrLength(nl - g_seatLocal) / U * 100.0f, " cm from the seat's eye point); in an aircraft our body is held there (d3d9.vrDrivablesAirBodyFollow ",
              g_airBodyOn ? "on" : "off", ")"));

            if (mountRest) {
              VrVector3 fwL = g_fwdLocal;
              VrVector3 moved = local - g_seatLocal;
              float apart = vrLength(moved);
              // the mount's own nodes in the ride's frame, for the next log's proof
              auto nodeAt = [&] (const char* nodeName) {
                uintptr_t nd = vrFindGameObject(root, nodeName, 40);
                return nd && VrGameMemory::readable(nd + VrGame::ObjectWorldTranslation, 12)
                  ? str::format(cm(toLocal(f, rd<VrVector3>(nd, VrGame::ObjectWorldTranslation)))) : std::string("-");
              };
              std::string nodes = str::format("; the mount's DrvHorseSaddle ", nodeAt("DrvHorseSaddle"), ", Bip01 Neck2 ", nodeAt("Bip01 Neck2"),
                ", Bip01 Head ", nodeAt("Bip01 Head"), " cm (the ride's frame)");

              if (apart > 0.10f * U) {
                Logger::info(str::format("VR: Drivables seat: a mount: the eyes RE-FIXED on the mod's rider's head sitting still (the mount standing): ",
                  cm(local), " cm, was ", cm(g_seatLocal), " (", apart / U * 100.0f, " cm apart, ", vrDot(moved, fwL) / U * 100.0f, " cm along the forward, ",
                  moved.z / U * 100.0f, " cm up)", nodes, " (d3d9.vrDrivablesMountSeatAtRest)"));
                g_seatLocal = local;
                g_seatFrom = "the rider's head at rest";
                g_seatFromCache = false;
                g_driftCount = 0;

                if (g_seatCacheOn)
                  g_seatCache[g_baseId] = local;
              } else {
                Logger::info(str::format("VR: Drivables seat: a mount: the eyes kept, the mod's rider's head sitting still ", apart / U * 100.0f,
                  " cm from them", nodes, " (d3d9.vrDrivablesMountSeatAtRest)"));
              }
            }

            // 07/12: the saddle's place with the neck at rest (and the seat, fixed again or kept within 10 cm of the head at rest)
            if (g_kind == 4)
              saddleTakeRef(mountRest, true, root, f, "the rider sitting still on the standing mount");
          }
        }
      }

      if (g_seatFixed) {
        // 02/12 c: a seat taken from this model's fix: the legs read once here
        if (!g_feetHave && now - g_enteredAt >= 1.2f) {
          static uint32_t legsFor = 0;

          if (legsFor != g_refId + uint32_t(g_enteredAt * 10.0f)) {
            legsFor = g_refId + uint32_t(g_enteredAt * 10.0f);
            measureLegs(f, g_seatLocal);
          }
        }

        // fixed: compared now and then (the log), fixed again if the head stays far (another seat)
        float off = vrLength(local - g_seatLocal);

        // 03/12 b (code review: the seat cached per model, then boarding the same model as a passenger): a cached seat the head stays 40 cm
        // from for 3 reads in the first 8 s is measured again
        if (g_seatFromCache && now - g_enteredAt < 8.0f) {
          g_cacheDrift = off > 0.40f * U ? g_cacheDrift + 1 : 0;

          if (g_cacheDrift >= 3) {
            Logger::info(str::format("VR: Drivables seat: the head ", off / U * 100.0f, " cm from this model's cached seat (another seat, a passenger?): measured again"));
            resetSeat();
            g_seatFromCache = false;
            g_cacheDrift = 0;
            return;
          }
        }
        g_driftCount = off > 0.30f * U ? g_driftCount + 1 : 0;

        // 02/12 b (the 52ba log: 'fixed again' while driving and galloping, 34-94 cm: the mod's rider animation, not another seat): only
        // with d3d9.vrDrivablesSeatRefix; otherwise said once in a while and the point kept
        if (g_driftCount >= 3 && !g_refixOn) {
          static float saidAt = -100.0f;

          if (now - saidAt > 10.0f) {
            saidAt = now;
            Logger::info(str::format("VR: Drivables seat: the head bone ", off / U * 100.0f, " cm from the fixed seat point for 3 reads (the mod's rider animation): the seat point KEPT"
              " (d3d9.vrDrivablesSeatRefix off)"));
          }

          g_driftCount = 0;
        }

        if (g_driftCount >= 3) {
          Logger::info(str::format("VR: Drivables seat: the head stayed ", off / U * 100.0f, " cm from the fixed seat point for 3 reads (another seat?): fixed again at ",
            cm(local), " cm right/forward/up of the ride's root"));
          g_seatLocal = local;
          g_driftCount = 0;

          if (g_kind == 4)
            saddleTakeRef(true, false, root, f, "the seat fixed again");
        }

        if (now >= g_nextHeadLog) {
          g_nextHeadLog = now + 10.0f;
          Logger::info(str::format("VR: Drivables seat: the eyes ", off / U * 100.0f, " cm from the mod's head bone (+ the eye's place) now; the seat point ",
            cm(g_seatLocal), " cm (from ", g_seatFrom, ")"));
        }

        return;
      }

      // boarding: the live point; fixed once it holds still (3 cm between two reads) after 1.2 s, or after 6 s whatever it does
      bool still = g_lastSampleHave && vrLength(local - g_lastSample) < 0.03f * U;
      g_lastSample = local;
      g_lastSampleHave = true;
      g_seatLocal = local;
      g_seatHave = true;
      g_seatFrom = "head";

      // 04/12 h (the 1959 log: a mount's eyes fixed 1.33 s after boarding with the mod's rider still sliding onto the saddle, 26-31 cm ahead
      // of the 88c8 / 339d fixes taken 2.36 / 2.84 s after boarding): a mount's first fix waits 2.5 s (d3d9.vrDrivablesMountSeatAtRest)
      float settle = g_kind == 4 && g_mountSeatRestOn ? 2.5f : 1.2f;

      if ((since >= settle && still) || since >= 6.0f) {
        g_seatFixed = true;
        g_nextHeadLog = now + 10.0f;

        // 03/12 b (the offline sweep, fnv-re\drivables-veiculos.md: the aeroplanes' 'PlaneCamera' node is the mod's own first-person eye,
        // = its INI fSeat1stFwd / fSeat1stZ (the twin: 174 / 174 units), and the 52ba head bone 13 units from it): an aircraft's eye on that
        // node when it has one (d3d9.vrDrivablesCameraNode)
        if (g_camNodeOn && g_kind == 2) {
          uintptr_t cam = vrFindGameObject(root, "PlaneCamera", 24);

          if (cam && VrGameMemory::readable(cam + VrGame::ObjectWorldTranslation, 12)) {
            VrVector3 cl = toLocal(f, rd<VrVector3>(cam, VrGame::ObjectWorldTranslation));
            Logger::info(str::format("VR: Drivables seat: the aircraft's PlaneCamera node taken as the eyes: ", cm(cl), " cm (the head's ", cm(local), ", ",
              vrLength(cl - local) / U * 100.0f, " cm apart; d3d9.vrDrivablesCameraNode)"));
            local = cl;
            g_seatLocal = local;
            g_seatFrom = "the aircraft's PlaneCamera node";
            still = true;
          }
        }

        // 02/12 c (the d910 log: the alien craft's third boarding 'never held still' fixed at 130 58 364, its two before at 185 -1 328): a
        // boarding that never held still takes this model's last still fix (d3d9.vrDrivablesSeatCache); a still one is kept for the next
        auto memo = g_seatCache.find(g_baseId);

        if (g_seatCacheOn && !still && memo != g_seatCache.end()) {
          Logger::info(str::format("VR: Drivables seat: it never held still: this model's last still fix taken (", cm(memo->second), " cm, the head now ",
            vrLength(local - memo->second) / U * 100.0f, " cm from it; d3d9.vrDrivablesSeatCache)"));
          local = memo->second;
          g_seatLocal = local;
          g_seatFrom = "this model's last still fix";
        } else if (still) {
          g_seatCache[g_baseId] = local;
        }

        measureLegs(f, local);

        // 07/12: the saddle's place with the seat point (a cached fix: none until the rest sample)
        if (g_kind == 4 && g_seatFrom != std::string("this model's last still fix"))
          saddleTakeRef(true, false, root, f, "the seat fixed");

        VrVector3 actor = toLocal(f, rd<VrVector3>(player(), VrGame::RefLocation));
        Logger::info(str::format("VR: Drivables seat: the eyes fixed in the ride ", since, " s after boarding", still ? "" : " (it never held still)", ": ",
          cm(local), " cm (its root's X Y Z) (the head bone + ", g_eyeOverHead, " cm over; ", g_eyeAhead, " cm ahead added along the forward, now ", axisName(g_fwdLocal),
          " from ", g_fwdFrom, "); the character's root at ",
          cm(actor), " cm; ", g_profile ? str::format("the INI's ", g_profile->section, ": fSeat1stFwd ", g_profile->seat1stFwd, ", fSeat1stZ ", g_profile->seat1stZ,
          ", fSeat1stCameraZOffset ", g_profile->seat1stCamZ, ", fSeatZOffset ", g_profile->seatZ, g_profile->hasDriver ? str::format(", fDriverSeatFwd/Side/Z ",
          g_profile->driverFwd, " ", g_profile->driverSide, " ", g_profile->driverZ) : std::string()) : std::string("no INI profile")));
      }
    }

    void entered(float now, uintptr_t root) {
      g_enteredAt = now;
      g_moState = 0;            // 06/12
      g_moTried = false;
      g_moDiagSeatHave = false;
      g_moDiagNext = 0.0f;
      g_rideArmedMap = false;   // 04/12 j
      g_rideArmedUntil = -1.0f;
      g_rideNoWeaponSaid = 0;
      g_gSyncRetry = false;
      g_gAutoTaps = 0;
      g_gArmedPrev = false;
      g_gSyncLive = false;
      g_gOutPending = false;   // 04/12 k
      g_rideRtLetGo = false;   // 05/12
      g_rideFreshSaid = 0;
      g_bhHave = g_bhSaid = g_bhHolding = false;   // 04/12 l
      g_bhAt = -1.0f;
      g_bhRawStepMost = g_bhShownStepMost = 0.0f;
      g_bhCalls = g_bhFastCalls = g_bhSpikes = g_bhLimited = g_bhRootChanges = g_bhRawBig = 0;
      g_bhRoot = 0;
      g_sgHave = false;
      g_sgAt = -100.0f;
      g_sgJumpMost = 0.0f;
      g_sgGlides = 0;
      g_modArmed = -1;
      g_fpTries = 0;
      g_fpTriedAt = now;
      g_third = false;
      g_afterLeftSaid = false;
      g_earlyLines = 0;
      g_nextSummary = 0.0f;
      g_prevRootHave = false;
      resetSeat();
      g_fwdLocal = { 0.0f, 1.0f, 0.0f };
      g_fwdKnown = false;
      g_fwdFrom = "the root's +Y (assumed, not proved yet)";
      g_fwdTries = 0;
      g_motionSum = { };
      g_motionTime = 0.0f;
      g_learnSum = { };
      g_learnTime = 0.0f;
      g_yawHave = false;
      g_inputWasActive = false;
      g_inputRideLines = 0;   // 04/12 h
      g_fallPrevCamHave = false;   // 04/12 i
      g_leftThird = false;
      g_boardEaseHave = false;
      g_boardGapMost = g_boardYawHeldMost = 0.0f;
      g_boardFrames = g_boardYawHeld = 0;
      g_boardSaid = false;
      g_bikeTurnFrom = -1.0f;
      g_bikeTurnLines = 0;
      g_bikeSteerLines = 0;   // 05/12
      g_bikeOvershootLines = 0;
      g_bsw = BikeSteerWin();
      g_feetHave = false;
      g_chaseSaid = false;
      g_boundRadius = 0.0f;
      g_hullRadius = 0.0f;
      g_seatStartAt = -1.0f;
      g_entryGlide = g_glideOn && g_lastFootEyeHave;
      g_entryFrom = g_lastFootEye;
      g_seatFromCache = false;
      g_cacheDrift = 0;
      g_fpSaid = false;
      g_fpShown = 0;
      g_fuel = g_rideState = -999.0;
      g_nextEngineRead = 0.0f;
      g_engineSaid = false;
      g_ignited = false;
      g_fuelAtStart = -999.0;
      g_chaseBack = 6.0f;
      g_chaseOver = 2.2f;
      uintptr_t base = g_ref && VrGameMemory::readable(g_ref + VrGame::RefBaseForm, 4) ? rd<uintptr_t>(g_ref, VrGame::RefBaseForm) : 0;
      g_baseId = base && VrGameMemory::readable(base, 0x10) ? rd<uint32_t>(base, VrGame::FormId) : 0;
      int baseType = base && VrGameMemory::readable(base, 0x10) ? int(rd<uint8_t>(base, VrGame::FormType)) : -1;
      g_profile = profileOf(g_baseId, g_pluginIndex);
      uintptr_t pc = player();
      VrVector3 actor = pc ? rd<VrVector3>(pc, VrGame::RefLocation) : VrVector3 { };
      VrVector3 at = root ? rd<VrVector3>(root, VrGame::ObjectWorldTranslation) : (g_ref ? rd<VrVector3>(g_ref, VrGame::RefLocation) : VrVector3 { });
      Logger::info(str::format("VR: Drivables: ENTERED a ride: kind ", g_kind, " (", kindName(g_kind), "), ride ", std::hex, g_refId, " base ", g_baseId, std::dec,
        " (form type ", baseType, "), ", g_profile ? str::format("[", g_profile->section, "] '", g_profile->cls, "' route class ", g_profile->route)
        : std::string("no profile in the mod's INI"), "; airborne ", g_airborne, ", speed (DrvState) ", g_speed, "; its 3D ", root ? "found" : "NOT found",
        "; the character ", vrLength(actor - at) / U, " m from it (", (actor.z - at.z) / U * 100.0f, " cm over); the game in ",
        pc && rd<uint8_t>(pc, VrGame::PlayerThirdPerson) ? "THIRD" : "first", " person"));

      // 02/12 c (the d910 log: every ride with wheels had its forward on its root's +X, 11 of 11, and the hoverbike / alien craft learned +X
      // from their motion): the mod's models face +X; a creature's root faces +Y (d3d9.vrDrivablesDefaultForwardX); nodes or motion still decide
      int typeNow = 0;
      {
        uintptr_t b = g_ref && VrGameMemory::readable(g_ref + VrGame::RefBaseForm, 4) ? rd<uintptr_t>(g_ref, VrGame::RefBaseForm) : 0;
        typeNow = b && VrGameMemory::readable(b, 0x10) ? int(rd<uint8_t>(b, VrGame::FormType)) : -1;
      }

      if (g_defaultXOn && typeNow != 43) {
        g_fwdLocal = { 1.0f, 0.0f, 0.0f };
        g_fwdFrom = "the mod's models' +X (assumed until its nodes or motion say)";
      }

      // 03/12 g: the aircraft's pad layout (the mod's guide: 'vtol' = the Vertibird and the alien craft, 'balloon', else 'plane')
      g_airClass = g_kind != 2 ? 0 : g_profile && g_profile->balloon ? 3 : g_profile && g_profile->hover ? 2 : 1;
      g_padHeld = 0;
      std::fill(std::begin(g_padTapUntil), std::end(g_padTapUntil), 0.0f);
      g_padRT = g_padLT = g_padBWas = false;
      g_padSaid = 0;
      g_altitude = -999.0;
      g_vertSpeed = 0.0f;
      g_rootZHave = false;
      g_nextFlightLog = 0.0f;
      g_chaseSeatSaid = false;
      g_neckRestHave = false;   // 03/12 h
      g_sdSeatRefHave = g_sdNeckRefHave = false;   // 07/12: the saddle's carry
      g_sdEyeOff = { };
      g_sdEyeAt = -1.0f;
      g_sdNeckOffHave = false;
      g_sdRoot = 0;
      g_rcRoot = 0;             // 03/12 k: the bank's parked turn taken again
      g_backStripped = 0;

      if (g_airClass)
        Logger::info(str::format("VR: Drivables air pad: '", g_profile ? g_profile->cls : std::string("no profile"), "' flies by the mod's ",
          g_airClass == 1 ? "PLANE pad layout (right trigger = RT throttle up, left trigger = LT throttle down / brake, left stick = pitch and bank (PULL BACK to lift"
          " the nose), right stick left / right = LB / RB rudder, right grip = X guns, B = Y payload, X + left trigger = L3 gear, X + left stick click = DUp cruise)"
          : g_airClass == 2 ? "VTOL pad layout (right trigger = RB CLIMB, left trigger = LB DESCEND, left stick = move / steer, right grip = RT gun, B = Y payload,"
          " X tap = X thermal, X + right trigger = LT flares, X + left trigger = R3 gear, X + A = DUp searchlight, X + left stick click held = L3 tractor beam)"
          : "BALLOON pad layout (right trigger = RB burner / climb, left trigger = LB vent / descend, left stick = slow move / turn)",
          "; X + left grip = DDown ignition; the left stick's click = our view (d3d9.vrDrivablesAirPad ", g_airPadOn ? "on" : "OFF: the old keys", ")",
          g_profile && (!g_profile->fuelUsed || g_profile->fuelBase == 0.0f) ? "; it burns no fuel standing (fFuelBase 0 / bFuel 0): its fuel does not tell its engine" : ""));

      g_standing = g_profile && g_profile->standing;
      g_turretRide = g_turretOn && g_profile && g_profile->turret;
      g_noCockpit = g_noCockpitOn && g_profile && (g_profile->route == "tracked" || g_profile->turret);
      g_turretNode = 0;
      g_turretRoot = 0;
      g_turretSaidYaw = 1e9f;

      if (g_noCockpit) {
        g_third = true;
        Logger::info(str::format("VR: Drivables view: '", g_profile->cls, "' has no cockpit to see from (", g_profile->route, g_profile->turret ? ", a turret" : "",
          "): FNVVR's third person from the start, our body not drawn (the left stick's click still switches; d3d9.vrDrivablesNoCockpitThird)"));
      }

      if (g_turretRide)
        Logger::info("VR: Drivables turret: the right stick goes to the game (the mod lays the turret where its camera looks), the right grip fires ({Fire}, the left mouse button), X + right trigger the missiles");

      auto memo = g_seatCache.find(g_baseId);

      if (g_seatCacheOn && memo != g_seatCache.end() && g_seatEyesOn) {
        g_seatLocal = memo->second;
        g_seatHave = true;
        g_seatFixed = true;
        g_seatFrom = "this model's last still fix";
        g_seatFromCache = true;
        g_nextHeadLog = now + 10.0f;
        Logger::info(str::format("VR: Drivables seat: this model's seat fixed before taken at once: ", cm(memo->second), " cm (d3d9.vrDrivablesSeatCache)"));
      }
    }

    void poll() {
      float now = clockNow();
      uintptr_t pc = player();

      if (!pc || loading())
        return;

      double k = 0.0;

      if (!vrNvseNumber(g_kindScript, reinterpret_cast<void*>(pc), k)) {
        if (g_readFails++ < 5)
          Logger::warn("VR: Drivables: DrvState could not be read this time");

        return;
      }

      g_lastGoodPoll = clockNow();
      int code = int(std::lround(k));
      int kind = code < 0 ? 0 : code % 10;
      int airborne = code < 0 ? 0 : code / 10;

      if (code < 0 && g_readFails++ < 5)
        Logger::warn("VR: Drivables: the DrvState quest (47B423) is not a valid form now");

      uintptr_t ref = 0;
      float speed = 0.0f;

      if (kind != 0) {
        void* form = nullptr;

        if (vrNvseForm(g_refScript, reinterpret_cast<void*>(pc), form))
          ref = uintptr_t(form);

        double s = 0.0;

        if (g_speedScript && vrNvseNumber(g_speedScript, reinterpret_cast<void*>(pc), s))
          speed = float(s);
      }

      uint32_t refId = ref && VrGameMemory::readable(ref, 0x40) ? rd<uint32_t>(ref, VrGame::FormId) : 0;

      if (kind != 0 && !refId) {
        // a ride said with no reference (yet): kept as on foot, said once in a while
        if (now - g_lastKindLog > 5.0f) {
          g_lastKindLog = now;
          Logger::info(str::format("VR: Drivables: DrvState says kind ", kind, " (", kindName(kind), ") but rRide is ", ref ? "not readable" : "none", ": not a ride for us yet"));
        }

        kind = 0;
      }

      bool wasRiding = g_kind != 0;
      bool changedRide = kind != 0 && wasRiding && refId != g_refId;

      if (kind == 0 && wasRiding) {
        // 04/12 (the d6f0 log: after the 2nd skateboard ride MARK #16 / #17 'legs by sneak (the game's crouch)', the eyes 111-113 cm over the
        // feet, the cause not proved: the left stick's click switched the view 13 lines before leaving; the game toggles sneak on the Sneak
        // control's press, and that click is ours only in a ride): the click held at the exit said, and the sneak 1 s after
        Logger::info(str::format("VR: Drivables: LEFT the ride ", std::hex, g_refId, std::dec, " after ", now - g_enteredAt, " s (kind was ", g_kind, " ",
          kindName(g_kind), "); the switch to third person refused ", g_refused, " times in it; the eyes back on the game's camera; the left stick's click ",
          g_sneakWas ? "HELD at the exit (from now the game's Sneak)" : "not held"));
        g_lastRideId = g_refId;   // 03/12 i: no hand takes it for 3 s (the horse just left)
        g_kind = 0;
        g_ref = 0;
        g_refId = 0;
        g_leftAt = now;
        // 04/12 i (the 2134 log: the 4 exits in FNVVR's third person (L6743, L8421, L11604, L15879) followed by 'The player was moved 6-7 m
        // (-1 to -1.7 m up) in one frame, the eyes ride there in 2 s' (L6749, L8426, L11610, L15884): the renderer's Titan teleport ride
        // took the view from the chase camera 6 m behind into the body over 2 s, the arms stretched from the body to the hands meanwhile
        // ('Arms: the left arm from the body's shoulder ... the game's 5.29614 m from the hand' L6799; 'Body neck: eyes z 4.25 m ... root
        // 0.26 m' L6772)): out of the chase the view cuts to the game's camera (no glide from the seat; vrDrivablesBlocksTeleportRide for the
        // renderer's ride)
        g_leftThird = g_third && g_thirdOn;

        if (g_leftThird) {
          g_lastSeatEyeHave = false;
          Logger::info("VR: Drivables: left from FNVVR's third person: the view cut onto the game's camera (no seat glide, no teleport ride)");
        }

        g_fallPrevCamHave = false;
        g_third = false;
        g_exitMarksDone = 0;   // 03/12 h
        g_fallState = 0;       // 04/12 b
        g_fallDownFor = 0.0f;
        g_fallLastT = -1.0f;
        resetSeat();
        return;
      }

      if (kind == 0) {
        // 1 s after leaving: which view the game is in (the mod puts its own back)
        if (!g_afterLeftSaid && now - g_leftAt > 1.0f) {
          g_afterLeftSaid = true;
          static const bool sneakCallable = VrGameMemory::matches(VrGame::ActorIsSneaking, VrGame::ActorIsSneakingPrologue, sizeof(VrGame::ActorIsSneakingPrologue));
          int sneaking = sneakCallable ? ((reinterpret_cast<uint32_t (__thiscall*)(uintptr_t)>(VrGame::ActorIsSneaking)(pc) & 0xFF) != 0 ? 1 : 0) : -1;
          Logger::info(str::format("VR: Drivables: 1 s after leaving the game is in ", rd<uint8_t>(pc, VrGame::PlayerThirdPerson) ? "THIRD" : "first", " person",
            sneaking == 1 ? ", SNEAKING (the game's crouch; 04/12)" : sneaking == 0 ? ", not sneaking" : ""));
        }

        return;
      }

      if (changedRide)
        Logger::info(str::format("VR: Drivables: the ride changed from ", std::hex, g_refId, " to ", refId, std::dec, " without leaving"));

      bool kindChanged = wasRiding && !changedRide && (kind != g_kind || airborne != g_airborne);

      if (kindChanged && now - g_lastKindLog > 0.5f) {
        g_lastKindLog = now;
        Logger::info(str::format("VR: Drivables: kind ", g_kind, " -> ", kind, " (", kindName(kind), "), airborne ", g_airborne, " -> ", airborne, ", speed (DrvState) ", speed));
      }

      g_kind = kind;
      g_airborne = airborne;
      g_speed = speed;
      g_ref = ref;
      g_refId = refId;
      uintptr_t root = reference3D(ref);

      if (!wasRiding || changedRide)
        entered(now, root);

      if (root)
        findForward(root);

      // 02/12 c (user on d910: "the third-person cameras of BIG vehicles must be further away"): the ride's world bound (its 3D root's), and
      // the chase's base distance and height from its size and the mod's own boom (camDistMin) (d3d9.vrDrivablesChaseSize)
      if (root && VrGameMemory::readable(root + VrGame::ObjectWorldBound, 4)) {
        uintptr_t bound = rd<uintptr_t>(root, VrGame::ObjectWorldBound);

        if (bound && VrGameMemory::readable(bound, VrGame::BoundSize)) {
          float r = rd<float>(bound, 12);

          if (std::isfinite(r) && r > 1.0f && r < 60.0f * U) {
            g_boundCentre = rd<VrVector3>(bound, 0);
            g_boundRadius = r;

            if (!g_chaseSaid) {
              g_chaseSaid = true;
              float boom = g_profile ? g_profile->camDist / U : 0.0f;
              // 02/12 d (the 9736 log: the cars' 3D bound 9.8-12.4 m in radius, a 13-15 m chase for a car): the root's bound holds far
              // nodes, not the body: the mod's own boom decides (FNVVR's cars' 6 m at least); the bound only caps the own-hull test
              float back = std::clamp(std::max(6.0f, boom), 6.0f, 25.0f);
              g_hullRadius = std::min(r, std::max(2.5f, 0.6f * boom) * U);
              float over = std::clamp(std::max(2.2f, back * 0.38f), 2.2f, 10.0f);
              g_chaseBack = g_chaseSizeOn ? back : 6.0f;
              g_chaseOver = g_chaseSizeOn ? over : 2.2f;
              Logger::info(str::format("VR: Drivables chase: ", g_chaseBack, " m behind, ", g_chaseOver, " m over at rest (its own hull taken as ", g_hullRadius / U,
                " m round its bound's centre; the ride's bound radius ", r / U,
                " m, the mod's own boom camDistMin ", boom, " m; FNVVR's cars 6 / 2.2; d3d9.vrDrivablesChaseSize ", g_chaseSizeOn ? "on" : "off", ")"));
            }
          }
        }
      }

      if (root && g_seatEyesOn)
        measureSeat(root, now);

      // 03/12 g: an aircraft's height as the mod says it (the flight line)
      if (g_kind == 2 && g_altScript) {
        double a = 0.0;

        if (vrNvseNumber(g_altScript, reinterpret_cast<void*>(pc), a))
          g_altitude = a;
      }

      // 02/12 d: the ride's fuel and state from the mod, each second (the summary line), and once 1 s after boarding
      if (now >= g_nextEngineRead) {
        g_nextEngineRead = now + 1.0f;
        double v = -999.0;
        // 03/12 d: said once 1 s after boarding (the old test looked at values already read, never true)
        bool first = !g_engineSaid && now - g_enteredAt >= 1.0f;

        if (first)
          g_engineSaid = true;

        if (g_fuelScript && vrNvseNumber(g_fuelScript, reinterpret_cast<void*>(pc), v))
          g_fuel = v;

        if (g_rideStateScript && vrNvseNumber(g_rideStateScript, reinterpret_cast<void*>(pc), v))
          g_rideState = v;

        if (first)
          Logger::info(str::format("VR: Drivables: 1 s in the ride: the mod's DrvGetFuel ", g_fuel, ", DrvGetRideState ", g_rideState, " (-999 = not read)"));

        // 03/12 f (the 9ff4 gunship: its fuel 100 all along, 0 m/s; the cars' fuel drops from the start, the engine running): an aircraft whose
        // fuel has not moved in 3 s and that stands still may have its engine off: said, and with d3d9.vrDrivablesAutoIgnition the Ignition tapped once
        // 03/12 g (the 56b2 log: the Vertibird flew at 7 m/s with its fuel 100 all along, the alien craft at 55 m/s with 120; their INI:
        // fFuelBase 0 / bFuel 0; the mod's own log: 'vertibird rotor ... motor 0' -> 'motor 1' by itself 1 s after boarding): no engine
        // check for an aircraft whose fuel does not run standing (the warning there was false)
        bool fuelTells = !(g_profile && (!g_profile->fuelUsed || g_profile->fuelBase == 0.0f));

        if (g_kind == 2 && g_fuel > -998.0 && fuelTells) {
          if (g_fuelAtStart < -998.0) {
            g_fuelAtStart = g_fuel;
          } else if (!g_ignited && now - g_enteredAt > 3.0f && std::fabs(g_fuel - g_fuelAtStart) < 1e-6 && g_measuredSpeed < 0.5f) {
            g_ignited = true;
            g_igniteWanted = g_autoIgniteOn;
            Logger::info(str::format("VR: Drivables engine: the aircraft's fuel unchanged (", g_fuel, ") and standing for 3 s: its engine may be off (X + left grip = Ignition)",
              g_autoIgniteOn ? "; the Ignition tapped once (d3d9.vrDrivablesAutoIgnition)" : ""));
          }
        }
      }

      // the game put back in first person (the mod switched it to third before DrvState said the ride; its later switches are refused)
      if (g_firstOn && rd<uint8_t>(pc, VrGame::PlayerThirdPerson) && now - g_enteredAt >= 1.0f && now - g_fpTriedAt >= 0.5f) {
        g_fpTriedAt = now;

        if (g_fpTries < 6) {
          g_fpTries++;
          bool done = vrSetFirstPersonNow();
          Logger::info(str::format("VR: Drivables view: the game in third person in the ride: put back in first person (", g_fpTries, " of 6) ",
            done ? "asked" : "COULD NOT be asked (SetFirstPerson not hooked nor reachable)"));

          if (g_fpTries == 6)
            Logger::warn("VR: Drivables view: the game stays in third person after 6 tries (the mod writes it some other way?): our body and arms stay hidden");
        }
      }
    }

  }


  void vrDrivablesConfigure(bool on, bool seatEyes, bool firstPerson, bool thirdPerson, bool tilt, bool airTilt, bool straddle,
                            float eyeOverHeadCm, float eyeAheadOfHeadCm, float pollSeconds) {
    g_on          = on;
    g_seatEyesOn  = seatEyes;
    g_firstOn     = firstPerson;
    g_thirdOn     = thirdPerson;
    g_tiltOn      = tilt;
    g_airTiltOn   = airTilt;
    g_straddleOn  = straddle;
    g_eyeOverHead = std::clamp(eyeOverHeadCm, -30.0f, 30.0f);
    g_eyeAhead    = std::clamp(eyeAheadOfHeadCm, -30.0f, 30.0f);
    g_pollSeconds = std::clamp(pollSeconds, 0.1f, 2.0f);

    if (on && firstPerson)
      vrSetFirstPersonGuardEnsure("New Vegas Drivables' rides (d3d9.vrDrivablesFirstPerson)");

    Logger::info(str::format("VR: Drivables: d3d9.vrDrivables ", on ? "on" : "off", ", SeatEyes ", seatEyes ? "on" : "off", ", FirstPerson ", firstPerson ? "on" : "off",
      ", ThirdPerson ", thirdPerson ? "on" : "off", ", Tilt ", tilt ? "on" : "off", ", AirTilt ", airTilt ? "on" : "off", ", Straddle ", straddle ? "on" : "off",
      ", EyeOverHeadCm ", g_eyeOverHead, ", EyeAheadOfHeadCm ", g_eyeAhead, ", PollSeconds ", g_pollSeconds, " (New Vegas Drivables' rides with FNVVR's seat and view)"));
  }


  void vrDrivablesOnMainLoop() {
    if (!g_on || g_boot == Boot::Absent)
      return;

    if (g_boot == Boot::Waiting) {
      boot();
      return;
    }

    bikeAssistTick();   // 05/12 (d3d9.vrDrivablesBikeTurnAssist)

    float now = clockNow();

    if (now < g_nextPoll)
      return;

    g_nextPoll = now + (g_kind != 0 ? g_pollSeconds : std::max(g_pollSeconds, 0.5f));
    poll();
  }


  // 03/12 l (user: "make it like the LASERS of the weapons"): a beam of small red dots (the game's primitive sphere, as the turret sight's dot)
  // from the weapon's ProjectileNode to where its line meets something, in both views (world objects)
  static void placeBeam() {
    constexpr uintptr_t CreateSphere = 0x004A5100;
    constexpr uintptr_t BuildSphere  = 0x004A72D0;
    constexpr uintptr_t SphereVtable = 0x0101EA64;
    constexpr uintptr_t PrimitiveNode = 0x2C;
    constexpr uint32_t  BallFlags    = 0x200001;
    static const uint8_t CreateBytes[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x3B, 0x8C, 0xEF, 0x00 };
    static const uint8_t BuildBytes[]  = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0xB3, 0x00, 0xEF, 0x00 };
    alignas(16) static const float Colour[4] = { 1.0f, 0.1f, 0.06f, 0.55f };
    using CreateFn = void* (__cdecl*)(float radius, const float* colour);
    using BuildFn  = void  (__thiscall*)(void* primitive);
    using AttachFn = void  (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using UpdateFn = void  (__fastcall*)(uint8_t* object, void* unused, void* updateData);

    VrVector3 at;
    float radius = 0.0f;
    bool want = !g_beamFailed && vrDrivablesReticle(at, radius) && g_retFromHave;
    uint8_t* graph = VrGameMemory::readable(VrGame::WorldSceneGraph, 4) ? *reinterpret_cast<uint8_t* const*>(VrGame::WorldSceneGraph) : nullptr;

    if (!want || !graph) {
      if (g_beamShown) {
        for (uint8_t* n : g_beamNode)
          if (n)
            *reinterpret_cast<uint32_t*>(n + VrGame::ObjectFlags) |= VrGame::ObjectFlagAppCulled;

        g_beamShown = false;
      }

      return;
    }

    if (!g_beamNode[0]) {
      if (!VrGameMemory::matches(CreateSphere, CreateBytes, sizeof(CreateBytes)) || !VrGameMemory::matches(BuildSphere, BuildBytes, sizeof(BuildBytes))) {
        g_beamFailed = true;
        Logger::warn("VR: Drivables reticle: the game's primitive sphere does not verify: no beam");
        return;
      }

      g_beamRadius0 = 0.05f * U;

      for (uint32_t i = 0; i < BeamDots; i++) {
        void* prim = reinterpret_cast<CreateFn>(CreateSphere)(g_beamRadius0, Colour);

        if (!prim || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(prim), 0x34) || *reinterpret_cast<const uintptr_t*>(prim) != SphereVtable) {
          g_beamFailed = true;
          Logger::warn("VR: Drivables reticle: a beam dot could not be made: no beam");
          return;
        }

        reinterpret_cast<BuildFn>(BuildSphere)(prim);
        uint8_t* node = *reinterpret_cast<uint8_t**>(static_cast<uint8_t*>(prim) + PrimitiveNode);

        if (!node || !VrGameMemory::readable(reinterpret_cast<uintptr_t>(node), 0xAC)) {
          g_beamFailed = true;
          Logger::warn("VR: Drivables reticle: a beam dot has no node: no beam");
          return;
        }

        *reinterpret_cast<uint32_t*>(node + VrGame::ObjectFlags) |= BallFlags;
        g_beamPrim[i] = prim;
        g_beamNode[i] = node;
      }

      Logger::info(str::format("VR: Drivables reticle: the beam made (", BeamDots, " red dots from the weapon to the reticle)"));
    }

    float gRot[9];
    std::memcpy(gRot, graph + VrGame::ObjectWorldRotation, sizeof(gRot));
    VrVector3 gT = *reinterpret_cast<const VrVector3*>(graph + VrGame::ObjectWorldTranslation);
    float gS = *reinterpret_cast<const float*>(graph + VrGame::ObjectWorldScale);
    gS = gS > 1e-4f ? gS : 1.0f;
    VrVector3 from = g_retFromNow;
    VrVector3 line = at - from;
    float len = vrLength(line);

    for (uint32_t i = 0; i < BeamDots; i++) {
      uint8_t* node = g_beamNode[i];

      if (*reinterpret_cast<uint8_t**>(node + VrGame::ObjectParent) != graph)
        reinterpret_cast<AttachFn>(*reinterpret_cast<const uintptr_t*>(*reinterpret_cast<const uintptr_t*>(graph) + VrGame::NodeAttachChildSlot))(graph, node, 1);

      if (*reinterpret_cast<uint8_t**>(node + VrGame::ObjectParent) != graph)
        return;

      // the dots closer together near the weapon (a squared spacing), each a little bigger farther out (seen the same)
      float t = float(i + 1) / float(BeamDots + 1);
      float s = t * t;
      VrVector3 p = from + line * s;
      float r = std::max(0.02f * U, 0.0025f * len * s);
      VrVector3 d = p - gT;
      // local = graph^T (world - its place) / its scale; the rotation that cancels the graph's
      VrVector3 local = { (gRot[0] * d.x + gRot[3] * d.y + gRot[6] * d.z) / gS, (gRot[1] * d.x + gRot[4] * d.y + gRot[7] * d.z) / gS,
                          (gRot[2] * d.x + gRot[5] * d.y + gRot[8] * d.z) / gS };
      float* lr = reinterpret_cast<float*>(node + VrGame::ObjectLocalRotation);
      lr[0] = gRot[0]; lr[1] = gRot[3]; lr[2] = gRot[6];
      lr[3] = gRot[1]; lr[4] = gRot[4]; lr[5] = gRot[7];
      lr[6] = gRot[2]; lr[7] = gRot[5]; lr[8] = gRot[8];
      *reinterpret_cast<VrVector3*>(node + VrGame::ObjectLocalTranslation) = local;
      *reinterpret_cast<float*>(node + VrGame::ObjectLocalScale) = r / g_beamRadius0 / gS;
      *reinterpret_cast<uint32_t*>(node + VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;
      uint8_t update[VrGame::UpdateDataSize + 12] = { };
      reinterpret_cast<UpdateFn>(VrGame::ObjectUpdate)(node, nullptr, update);
    }

    if (!g_beamShown) {
      g_beamShown = true;
      Logger::info("VR: Drivables reticle: the beam shown (d3d9.vrDrivablesReticle)");
    }
  }


  void vrDrivablesFrame(const VrVector3& gameCamera, float dt) {
    // 03/12 l: the weapon's beam (an armed ride; hidden otherwise)
    if (g_on && g_reticleOn)
      placeBeam();
    // 03/12 b: the eyes on foot, where the boarding's glide starts from
    if (g_on && g_kind == 0) {
      // 06/12 (the 060446 session: 'The player was moved 2.55192 m (2.55192 m up) in one frame' 8 lines before 'ENTERED a ride ... Saddle horse',
      // L25692 / L25700: the mod's mounting clip lifts the character; the boarding's glide then started from that lifted camera, not from where
      // the eyes were): a one-frame jump of the game's camera over 1 m keeps the last on-foot eye for 1.5 s (d3d9.vrDrivablesMountHoldView)
      float nowF = clockNow();
      bool jumped = g_moHoldOn && g_lastFootEyeHave && std::isfinite(gameCamera.x) && vrLength(gameCamera - g_lastFootEye) > 1.0f * U;

      if (jumped && nowF >= g_footFreezeUntil) {
        g_footFreezeUntil = nowF + 1.5f;
        Logger::info(str::format("VR: Drivables boarding: the game's camera jumped ", vrLength(gameCamera - g_lastFootEye) / U, " m in one frame on foot (",
          (gameCamera.z - g_lastFootEye.z) / U, " m up): the eyes' last place on foot kept 1.5 s for a boarding (d3d9.vrDrivablesMountHoldView)"));
      }

      if (nowF >= g_footFreezeUntil) {
        g_lastFootEye = gameCamera;
        g_lastFootEyeHave = std::isfinite(gameCamera.x);
      }
    }

    // 03/12 b (code review: DrvState not read any more while riding, e.g. the bridge failing): after 3 s the ride is let go, not kept forever
    if (g_on && g_kind != 0 && g_boot == Boot::Ready && clockNow() - g_lastGoodPoll > 3.0f) {
      Logger::warn("VR: Drivables: DrvState not read for 3 s while riding: the ride let go (eyes, view, keys and the right stick back to normal)");
      g_kind = 0;
      g_ref = 0;
      g_refId = 0;
      g_leftAt = clockNow();
      g_third = false;
      resetSeat();
      return;
    }

    if (!g_on || g_kind == 0 || !rideValid())
      return;

    uintptr_t root = reference3D(g_ref);

    if (!root)
      return;

    float now = clockNow();
    Frame f = frameOf(root);

    // 02/12 b: the ride's forward in the world (its root's frame, the axis found from its nodes), its yaw rate
    VrVector3 fw = f.x * g_fwdLocal.x + f.y * g_fwdLocal.y;
    float yaw = std::atan2(fw.x, fw.y);

    if (g_prevRootHave && dt > 1e-3f && dt < 0.25f) {
      VrVector3 moved = f.t - g_prevRootAt;
      float v = vrLength(moved) / (U * dt);
      g_measuredSpeed += (v - g_measuredSpeed) * std::min(1.0f, dt / 0.5f);

      if (g_yawHave) {
        float d = yaw - g_yawWas;
        d = d > 3.14159265f ? d - 6.2831853f : d < -3.14159265f ? d + 6.2831853f : d;
        g_yawRate += (d / dt - g_yawRate) * std::min(1.0f, dt / 0.3f);
      }

      // 03/12 f (the drift): the slip angle, the way it goes against its forward, over 2 m/s
      {
        float hv = std::hypot(moved.x, moved.y) / (U * dt);
        float fl2 = std::hypot(fw.x, fw.y);

        if (hv > 2.0f && fl2 > 1e-3f) {
          float slip = std::remainder((std::atan2(moved.x, moved.y) - std::atan2(fw.x, fw.y)) * 57.2957795f, 360.0f);
          g_slipDeg += (slip - g_slipDeg) * std::min(1.0f, dt / 0.2f);
        } else {
          g_slipDeg *= 0.9f;
        }

        // the chase's turn vignette (d3d9.vrDrivablesTurnVignette): from 25 deg/s of the ride's turn, full at 75, 0.6 at most, eased 0.2 s
        float want = g_vignetteOn && g_third ? std::clamp((std::fabs(g_yawRate) * 57.2957795f - 25.0f) / 50.0f, 0.0f, 1.0f) * 0.6f : 0.0f;
        g_vignette += (want - g_vignette) * std::min(1.0f, dt / 0.2f);
      }

      // the way it goes in its root's frame (level), over 4 m/s on the ground: proves (or, with no nodes, learns) the forward
      float h = std::hypot(moved.x, moved.y) / (U * dt);

      if (h > 4.0f && !g_airborne) {
        float xl = vrLength(f.x), yl = vrLength(f.y);
        VrVector3 l = { vrDot(moved, f.x) / std::max(xl, 1e-4f), vrDot(moved, f.y) / std::max(yl, 1e-4f), 0.0f };
        float ll = std::hypot(l.x, l.y);

        if (ll > 1e-4f) {
          l = l * (1.0f / ll);
          g_motionSum = g_motionSum + l * dt;
          g_motionTime += dt;

          if (!g_fwdKnown) {
            g_learnSum = g_learnSum + l * dt;
            g_learnTime += dt;
            float ml = std::hypot(g_learnSum.x, g_learnSum.y) / std::max(g_learnTime, 1e-4f);

            if (g_learnTime >= 1.5f && ml > 0.85f)
              setForward(g_learnSum, "its motion (1.5 s over 4 m/s; reversing would read backwards)", str::format("the way held ", ml * 100.0f, " %").c_str());
          }
        }
      }
    }

    // 03/12 g (the 56b2 log could not tell a climb: no height in it): the ride's vertical speed and its height since boarding
    if (g_prevRootHave && dt > 1e-3f && dt < 0.25f)
      g_vertSpeed += ((f.t.z - g_prevRootAt.z) / (U * dt) - g_vertSpeed) * std::min(1.0f, dt / 0.5f);

    if (!g_rootZHave) {
      g_rootZHave = true;
      g_rootZStart = f.t.z;
    }

    g_rootZ = f.t.z;

    // 03/12 i: the ride's velocity (the bomb's drop point)
    if (g_prevRootHave && dt > 1e-3f && dt < 0.25f)
      g_rootVel = g_rootVel + ((f.t - g_prevRootAt) * (1.0f / dt) - g_rootVel) * std::min(1.0f, dt / 0.3f);

    g_yawWas = yaw;
    g_yawHave = true;
    g_prevRootAt = f.t;
    g_prevRootHave = true;

    // 03/12 d: the turret's yaw off the hull, against the right stick sent (proves which input turns it), each second when it moves or every 5 s
    if (g_turretRide) {
      VrVector3 tf;
      float yaw = 0.0f;

      if (turretYaw(root, f, tf, yaw)) {
        g_turretYaw = yaw;

        if ((std::fabs(std::remainder(yaw - g_turretSaidYaw, 360.0f)) > 2.0f && now - g_turretSaidAt >= 1.0f) || now - g_turretSaidAt >= 5.0f) {
          VrPadState pad;
          bool on = vrGamepadReportedState(pad);
          Logger::info(str::format("VR: Drivables turret: ", yaw, " deg off the hull (was ", g_turretSaidYaw < 1e8f ? g_turretSaidYaw : 0.0f, "); the right stick sent ",
            on ? pad.thumbRightX : 0, " ", on ? pad.thumbRightY : 0, ", the player's heading ", rd<float>(player(), VrGame::RefHeading) * 57.2957795f, " deg"));
          g_turretSaidYaw = yaw;
          g_turretSaidAt = now;
        }
      } else if (now - g_turretSaidAt >= 30.0f) {
        g_turretSaidAt = now;
        Logger::info("VR: Drivables turret: no 'Turret' node in this ride's 3D (its aim not measured)");
      }
    }

    // 02/12 b (user on 52ba: "nenhum controle funciona"; the code: in a ride FNVVR took only the left stick's click): what the game's pad
    // got from us while something is held, against what the ride did (d3d9.vrDrivablesInputDiag)
    if (g_inputDiagOn) {
      VrPadState pad;
      bool on = vrGamepadReportedState(pad);
      bool active = on && (std::abs(pad.thumbLeftX) > 6000 || std::abs(pad.thumbLeftY) > 6000 || std::abs(pad.thumbRightX) > 6000
        || std::abs(pad.thumbRightY) > 6000 || pad.leftTrigger || pad.rightTrigger || pad.buttons);

      if ((active || g_inputWasActive) && now >= g_nextInputLog && g_inputRideLines < 300 && g_inputLines < 4000) {
        g_nextInputLog = now + 0.5f;
        g_inputLines++;
        g_inputRideLines++;
        uintptr_t pcIn = player();
        float heading = pcIn ? rd<float>(pcIn, VrGame::RefHeading) * 57.2957795f : 0.0f;
        Logger::info(str::format("VR: Drivables input: to the game's pad ", on ? "" : "(NOT reported) ", "left stick ", pad.thumbLeftX, " ", pad.thumbLeftY, ", right stick ",
          pad.thumbRightX, " ", pad.thumbRightY, ", LT ", int(pad.leftTrigger), " RT ", int(pad.rightTrigger), ", buttons 0x", std::hex, pad.buttons, std::dec,
          " | the ride ", g_measuredSpeed, " m/s (DrvState ", g_speed, "), yaw rate ", g_yawRate * 57.2957795f, " deg/s, heading ", yaw * 57.2957795f,
          " | the player's heading ", heading, " (FNVVR's head look ", g_sticksOn ? "off" : "on", " in rides) | the mod's fuel ", g_fuel, ", ride state ", g_rideState,
          " | slip ", g_slipDeg, " deg", g_keyDown[int(Key::Handbrake)] ? " (HANDBRAKE held)" : "", " | vignette ", g_vignette));
      }

      g_inputWasActive = active;

      // 04/12 h (user: "the motorcycles are HORRIBLE to turn when going fast"; the 2044 log: their yaw rate at 27-35 m/s never over 18-25 deg/s,
      // what the mod's fSteerHighSpeedG allows, but no input line proved the stick then): on a two-wheeler over 10 m/s with the left stick
      // turned past 30 %, each second (or when the stick comes back): the stick sent (most, mean), the yaw rate (most, mean), the speed, the
      // lateral g it gave (speed x yaw rate) and the mod's envelope's ceiling at that speed, how long before the line the stick first passed
      // 90 %, 120 lines a ride
      if (bikeRoute()) {
        // 05/12: OVERSHOOT (d3d9.vrDrivablesBikeTurnAssist): the ride turning past 1.5 x what the mod commanded, or sliding past 20 degrees
        {
          ModBikeNumbers ob;

          if (g_measuredSpeed > 3.0f && modBikeNumbers(ob)) {
            float sp = std::sqrt(ob.vx * ob.vx + ob.vy * ob.vy);
            float yawAbs = std::fabs(ob.yawRate), cmdAbs = std::fabs(ob.yawCmd);
            bool over = cmdAbs > 0.05f && yawAbs > 1.5f * cmdAbs;
            bool slide = std::fabs(ob.beta) > 20.0f / 57.2957795f;

            if (std::fabs(sp - g_measuredSpeed) <= 2.0f && (over || slide) && now - g_bikeOvershootSaidAt >= 1.0f && g_bikeOvershootLines < 60) {
              g_bikeOvershootSaidAt = now;
              g_bikeOvershootLines++;
              Logger::info(str::format("VR: Drivables bike steer: OVERSHOOT (", over ? "yaw past 1.5 x the commanded" : "", over && slide ? ", " : "",
                slide ? "slip past 20 deg" : "", "): speed ", sp, " m/s, yaw rate ", yawAbs * 57.2957795f, " deg/s against ", cmdAbs * 57.2957795f,
                " commanded, slip ", ob.beta * 57.2957795f, " deg, the stick it got ", ob.stick, ", its assists ", ob.assist * 57.2957795f,
                " deg, the angle asked ", ob.asked * 57.2957795f, " deg, on the tyre ", ob.wheel * 57.2957795f, " deg; the assist level in the mod's code ",
                g_bikeAssistDone, " (d3d9.vrDrivablesBikeTurnAssist)"));
            }
          }
        }

        float sx = on ? std::fabs(float(pad.thumbLeftX)) / 32767.0f : 0.0f;
        float yr = std::fabs(g_yawRate) * 57.2957795f;
        // 05/12: from 3 m/s (user: hard to turn at all, slow too); was 10
        bool turning = sx > 0.3f && g_measuredSpeed > 3.0f;

        if (turning && g_bikeTurnFrom < 0.0f) {
          g_bikeTurnFrom = now;
          g_bikeTurnStickMost = g_bikeTurnYawMost = g_bikeTurnSpeedAt = 0.0f;
          g_bikeTurnStickSum = g_bikeTurnYawSum = g_bikeTurnTime = 0.0f;
          g_bikeTurnRackT = -1.0f;
        }

        if (g_bikeTurnFrom >= 0.0f) {
          float w = std::clamp(dt, 0.0f, 0.1f);
          g_bikeTurnStickSum += sx * w;
          g_bikeTurnYawSum += yr * w;
          g_bikeTurnTime += w;
          g_bikeTurnStickMost = std::max(g_bikeTurnStickMost, sx);

          if (sx > 0.9f && g_bikeTurnRackT < 0.0f)
            g_bikeTurnRackT = now;

          if (yr > g_bikeTurnYawMost) {
            g_bikeTurnYawMost = yr;
            g_bikeTurnSpeedAt = g_measuredSpeed;
          }

          // 05/12: the mod's own numbers this frame (read only): kept when its velocity matches the ride's measured speed within 2 m/s
          {
            ModBikeNumbers mb;
            constexpr float D = 57.2957795f;

            if (!modBikeNumbers(mb)) {
              g_bsw.unread++;
            } else {
              float sp = std::sqrt(mb.vx * mb.vx + mb.vy * mb.vy);

              if (std::fabs(sp - g_measuredSpeed) > 2.0f) {
                g_bsw.mismatched++;
              } else {
                g_bsw.frames++;
                g_bsw.speed += sp;
                g_bsw.stick += std::fabs(mb.stick);       g_bsw.stickMost = std::max(g_bsw.stickMost, std::fabs(mb.stick));
                g_bsw.aCmd += std::fabs(mb.aCmd) / 9.81f;
                g_bsw.yawCmd += std::fabs(mb.yawCmd) * D;
                g_bsw.yaw += std::fabs(mb.yawRate) * D;    g_bsw.yawMost = std::max(g_bsw.yawMost, std::fabs(mb.yawRate) * D);
                g_bsw.kin += std::fabs(mb.kin) * D;
                g_bsw.asked += std::fabs(mb.asked) * D;
                g_bsw.wheel += std::fabs(mb.wheel) * D;    g_bsw.wheelMost = std::max(g_bsw.wheelMost, std::fabs(mb.wheel) * D);
                g_bsw.lean += std::fabs(mb.lean) * D;      g_bsw.leanMost = std::max(g_bsw.leanMost, std::fabs(mb.lean) * D);
                g_bsw.lat += std::fabs(mb.lat) / 9.81f;
                g_bsw.assist += std::fabs(mb.assist) * D;
                g_bsw.w += mb.w;
                g_bsw.beta += std::fabs(mb.beta) * D;
              }
            }
          }

          if (!turning || now - g_bikeTurnFrom >= 1.0f) {
            if (g_bikeTurnTime >= 0.2f && g_bikeTurnLines < 120) {
              g_bikeTurnLines++;
              const Profile* p = g_profile;
              float v = g_bikeTurnSpeedAt;
              float latG = v * (g_bikeTurnYawMost / 57.2957795f) / 9.81f;
              std::string env = "-";

              if (p && p->steerLatG > 0.0f && p->steerHighG > 0.0f && p->steerBlendEnd > p->steerBlendStart) {
                float k = std::clamp((v - p->steerBlendStart) / (p->steerBlendEnd - p->steerBlendStart), 0.0f, 1.0f);
                float g = p->steerLatG + (p->steerHighG - p->steerLatG) * k;
                env = str::format(g, " g (fSteerLateralG ", p->steerLatG, " -> fSteerHighSpeedG ", p->steerHighG, " from ", p->steerBlendStart, " to ",
                  p->steerBlendEnd, " m/s; before the [Handling] fLateralGripScale), so at most ", v > 1.0f ? g * 9.81f / v * 57.2957795f : 0.0f,
                  " deg/s; fSteerHighSpeedRate ", p->steerHighRate, ", SteerMax ", p->steerMax, " SteerMin ", p->steerMin);
              }

              Logger::info(str::format("VR: Drivables bike turn: over ", g_bikeTurnTime, " s at ", g_measuredSpeed, " m/s: the left stick sent most ", g_bikeTurnStickMost,
                " (mean ", g_bikeTurnStickSum / g_bikeTurnTime, "), the yaw rate most ", g_bikeTurnYawMost, " deg/s at ", v, " m/s (mean ",
                g_bikeTurnYawSum / g_bikeTurnTime, ") = ", latG, " g sideways; full stick ", g_bikeTurnRackT < 0.0f ? std::string("never")
                : str::format(now - g_bikeTurnRackT, " s before the line"), " | the mod's envelope of '", p ? p->section : std::string("?"), "': ", env,
                turning ? "" : " | the stick came back"));

              // 05/12: the same window in the mod's own numbers (MotorcycleRiderControl -> the tyre): where the turn is lost
              if (g_bikeSteerLines < 120) {
                g_bikeSteerLines++;

                if (g_bsw.frames) {
                  float n = float(g_bsw.frames);
                  Logger::info(str::format("VR: Drivables bike steer (the mod's own numbers, ", g_bsw.frames, " frames, mean): speed ", g_bsw.speed / n,
                    " m/s; the stick its rider control got ", g_bsw.stick / n, " (most ", g_bsw.stickMost, "); it COMMANDED ", g_bsw.aCmd / n, " g sideways = ",
                    g_bsw.yawCmd / n, " deg/s; the kinematic front angle for that ", g_bsw.kin / n, " deg, its assists ", g_bsw.assist / n, " deg, the angle asked ",
                    g_bsw.asked / n, " deg (blend w ", g_bsw.w / n, "); ON THE TYRE ", g_bsw.wheel / n, " deg (most ", g_bsw.wheelMost, "); the ride's yaw rate ",
                    g_bsw.yaw / n, " deg/s (most ", g_bsw.yawMost, "), its lateral ", g_bsw.lat / n, " g, slip angle ", g_bsw.beta / n, " deg, the drawn lean ",
                    g_bsw.lean / n, " deg (most ", g_bsw.leanMost, ") | got / commanded yaw ", g_bsw.yawCmd > 0.0f ? g_bsw.yaw / g_bsw.yawCmd : -1.0f,
                    "; frames unread ", g_bsw.unread, ", another ride's (speed off) ", g_bsw.mismatched));
                } else {
                  Logger::info(str::format("VR: Drivables bike steer: the mod's own numbers not read in this window (unread ", g_bsw.unread,
                    ", another ride's speed ", g_bsw.mismatched, ")"));
                }
              }
            }

            g_bsw = BikeSteerWin();

            g_bikeTurnFrom = turning ? now : -1.0f;
            g_bikeTurnStickMost = g_bikeTurnYawMost = g_bikeTurnSpeedAt = 0.0f;
            g_bikeTurnStickSum = g_bikeTurnYawSum = g_bikeTurnTime = 0.0f;
            g_bikeTurnRackT = -1.0f;
          }
        }
      }
    }

    // 03/12 g: in an aircraft, each second: its height (the mod's fAltitude, the root's rise since boarding), vertical speed, speed, the
    // pad the game got and the buttons ours hold on it (proves climb / descend / throttle / rudder reach the mod)
    if (g_kind == 2 && now >= g_nextFlightLog && g_flightLines < 1500) {
      g_nextFlightLog = now + 1.0f;
      g_flightLines++;
      VrPadState pad;
      bool on = vrGamepadReportedState(pad);
      uint16_t ours = g_padHeld;

      for (int i = 0; i < 16; i++)
        ours |= now < g_padTapUntil[i] ? uint16_t(1u << i) : 0;

      Logger::info(str::format("VR: Drivables flight: ", g_airClass == 1 ? "plane" : g_airClass == 2 ? "VTOL" : g_airClass == 3 ? "balloon" : "aircraft",
        " | the mod's fAltitude ", g_altitude, ", airborne ", g_airborne, " | the root ", (g_rootZ - g_rootZStart) / U, " m over its boarding height, vertical ",
        g_vertSpeed, " m/s, speed ", g_measuredSpeed, " m/s (DrvState ", g_speed, ") | the game's pad", on ? "" : " (NOT reported)", ": buttons 0x", std::hex, pad.buttons,
        std::dec, " (", padNames(pad.buttons), "), LT ", int(pad.leftTrigger), " RT ", int(pad.rightTrigger), ", left stick ", pad.thumbLeftX, " ", pad.thumbLeftY,
        " | held by our air pad: ", padNames(ours), g_padRT ? " RT" : "", g_padLT ? " LT" : "", " (", g_airPadLive ? "on" : "off", ") | fuel ", g_fuel));
    }

    // 0.5 s and 2 s after boarding, then every 5 s: where things are
    float since = now - g_enteredAt;
    bool early = (g_earlyLines == 0 && since >= 0.5f) || (g_earlyLines == 1 && since >= 2.0f);

    if (!early && now < g_nextSummary)
      return;

    if (early)
      g_earlyLines++;

    g_nextSummary = now + 5.0f;
    uintptr_t pc = player();
    VrVector3 actor = pc ? rd<VrVector3>(pc, VrGame::RefLocation) : VrVector3 { };
    VrVector3 seat = g_seatHave ? toWorld(f, seatUsedLocal()) + fw * (g_eyeAhead * 0.01f * U / std::max(vrLength(fw), 1e-4f)) : f.t;
    VrVector3 head;
    bool haveHead = headWorld(head);
    uintptr_t fp = pc ? rd<uintptr_t>(pc, VrGame::PlayerFirstPersonRoot) : 0;
    uintptr_t third = playerRoot3rd(pc);
    // 02/12 b: the forward in use against where it went since the last line (over 4 m/s on the ground): proves the frame's axes
    std::string axes = "not moving over 4 m/s";

    if (g_motionTime > 0.3f) {
      float ml = std::hypot(g_motionSum.x, g_motionSum.y);
      VrVector3 m = g_motionSum * (1.0f / std::max(ml, 1e-4f));
      axes = str::format(std::acos(std::clamp(m.x * g_fwdLocal.x + m.y * g_fwdLocal.y, -1.0f, 1.0f)) * 57.2957795f, " deg over ", g_motionTime,
        " s (the way held ", ml / g_motionTime * 100.0f, " %; the way in the root's frame ", std::atan2(m.x, m.y) * 57.2957795f, " deg from +Y)");
    }

    g_motionSum = { };
    g_motionTime = 0.0f;

    Logger::info(str::format("VR: Drivables: riding ", since, " s: kind ", g_kind, " (", kindName(g_kind), "), airborne ", g_airborne, ", speed (DrvState) ", g_speed,
      ", measured ", g_measuredSpeed, " m/s, yaw rate ", g_yawRate * 57.2957795f, " deg/s; the forward ", axisName(g_fwdLocal), " (", g_fwdFrom,
      ") to the way it went ", axes, "; the root's Z up ", std::acos(std::clamp(f.z.z / std::max(vrLength(f.z), 1e-4f), -1.0f, 1.0f)) * 57.2957795f, " deg off vertical", " deg | the game's camera ", vrLength(gameCamera - f.t) / U, " m from the ride, ",
      vrLength(gameCamera - seat) / U, " m from the seat's eyes | the character ", vrLength(actor - f.t) / U, " m from the ride (", (actor.z - f.t.z) / U * 100.0f,
      " cm over) | the head bone ", haveHead ? str::format(vrLength(head - seat) / U * 100.0f, " cm from the seat's eyes") : std::string("not found"),
      " | seat ", g_seatHave ? (g_seatFixed ? "fixed" : "live") : "none", " from ", g_seatFrom, " | the game in ", pc && rd<uint8_t>(pc, VrGame::PlayerThirdPerson) ? "THIRD" : "first",
      " person (current byte ", pc ? int(rd<uint8_t>(pc, VrGame::PlayerCurrentThirdPerson)) : -1, "), the first-person root flags 0x", std::hex,
      fp && VrGameMemory::readable(fp + VrGame::ObjectFlags, 4) ? rd<uint32_t>(fp, VrGame::ObjectFlags) : 0u, ", the third-person root flags 0x",
      third && VrGameMemory::readable(third + VrGame::ObjectFlags, 4) ? rd<uint32_t>(third, VrGame::ObjectFlags) : 0u, std::dec, "; refused switches ", g_refused,
      "; our view ", g_third ? "THIRD" : "first", " | the mod's DrvGetFuel ", g_fuel, ", DrvGetRideState ", g_rideState));
  }


  void vrDrivablesInputFrame(bool live, bool rawSneak, bool& takeSneak) {
    takeSneak = false;

    if (!g_on || !g_thirdOn || !live || g_kind == 0 || !g_seatHave) {
      g_sneakWas = rawSneak;
      return;
    }

    float now = clockNow();
    bool press = rawSneak && !g_sneakWas;
    g_sneakWas = rawSneak;

    // 03/12 g: with the aircraft's pad layout (d3d9.vrDrivablesAirPad) the click is ours alone (it was the pad's L3 = a plane's gear, the
    // alien craft's beam): one click switches, as on the ground
    if (g_kind == 2 && !(g_airPadOn && g_airClass != 0)) {
      // an aircraft: the click is the mod's (descend); two within 0.4 s switch the view
      if (press) {
        if (now - g_clickAt < 0.4f) {
          g_third = !g_third;
          g_clickAt = -100.0f;
          Logger::info(str::format("VR: Drivables view: ", g_third ? "THIRD person (FNVVR's chase, behind the aircraft)" : "FIRST person (the seat)",
            " (left stick double click; the clicks still the game's)"));
        } else {
          g_clickAt = now;
        }
      }

      return;
    }

    takeSneak = true;

    if (press) {
      g_third = !g_third;
      Logger::info(str::format("VR: Drivables view: ", g_third ? "THIRD person (FNVVR's chase, behind the ride)" : "FIRST person (the seat)",
        " (left stick click, taken from the game)"));
    }
  }


  void vrDrivablesConfigureMore(bool sticksToGame, bool seatRefix, bool forwardFromNodes, bool inputDiag) {
    g_sticksOn    = sticksToGame;
    g_refixOn     = seatRefix;
    g_nodeFwdOn   = forwardFromNodes;
    g_inputDiagOn = inputDiag;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesSticksToGame ", sticksToGame ? "on" : "off", " (in a ride the right stick is the game's / the mod's, FNVVR's turn,"
      " head-driven heading and right-stick crouch / jump off), SeatRefix ", seatRefix ? "on" : "off", ", ForwardFromNodes ", forwardFromNodes ? "on" : "off",
      ", InputDiag ", inputDiag ? "on" : "off"));
  }


  void vrDrivablesConfigureC(bool noArmorTap, bool defaultForwardX, bool seatCache, bool standing, bool chaseSize, bool buttons) {
    g_noArmorTapOn = noArmorTap;
    g_defaultXOn   = defaultForwardX;
    g_seatCacheOn  = seatCache;
    g_standOn      = standing;
    g_chaseSizeOn  = chaseSize;
    g_buttonsOn    = buttons;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesNoArmorTap ", noArmorTap ? "on" : "off", ", DefaultForwardX ", defaultForwardX ? "on" : "off",
      ", SeatCache ", seatCache ? "on" : "off", ", Standing ", standing ? "on" : "off", ", ChaseSize ", chaseSize ? "on" : "off", ", Buttons ", buttons ? "on" : "off"));
  }


  bool vrDrivablesBlocksArmorTap() {
    return g_on && g_noArmorTapOn && (g_kind != 0 || clockNow() - g_leftAt < 2.5f);
  }


  bool vrDrivablesStanding(float& floorZ) {
    // 03/12 a: with the mod's pose copied the body is never put in FNVVR's own standing mode
    if (!g_on || !g_standOn || !g_standing || !g_feetHave || g_kind == 0 || !rideValid() || (g_copyOn && g_seatHave))
      return false;

    uintptr_t root = reference3D(g_ref);

    if (!root)
      return false;

    floorZ = toWorld(frameOf(root), g_feetLocal).z;
    return std::isfinite(floorZ);
  }


  bool vrDrivablesChaseBase(float& back, float& over) {
    if (!g_on || g_kind == 0)
      return false;

    back = g_chaseBack;
    over = g_chaseOver;

    // 03/12 g (the 56b2 bomber: its eyes at the PlaneCamera / fSeat1stFwd 761 units = 10.9 m ahead of its root, its bound 26.4 m round,
    // the chase 25 m behind the SEAT = only ~14 m behind the root, at its tail): a big aircraft's chase measured from its middle, the
    // seat's lead over the root added (d3d9.vrDrivablesChaseFromSeat)
    if (g_chaseSeatOn && g_kind == 2 && g_seatHave) {
      float ahead = vrDot(g_seatLocal, g_fwdLocal) / U;

      if (ahead > 2.0f) {
        back += ahead - 2.0f;

        if (!g_chaseSeatSaid) {
          g_chaseSeatSaid = true;
          Logger::info(str::format("VR: Drivables chase: the seat ", ahead, " m ahead of the aircraft's root: the chase ", back, " m behind the seat (",
            ahead - 2.0f, " m added; d3d9.vrDrivablesChaseFromSeat)"));
        }
      }
    }

    return true;
  }


  bool vrDrivablesOwnHull(const VrVector3& point) {
    return g_on && g_chaseSizeOn && g_kind != 0 && g_hullRadius > 1.0f && vrLength(point - g_boundCentre) < g_hullRadius;
  }


  void vrDrivablesButtons(const VrDrivablesButtonsIn& in, VrDrivablesButtonsTake& take) {
    take = VrDrivablesButtonsTake();
    float now = clockNow();
    bool live = g_on && g_buttonsOn && in.live && g_kind != 0;

    auto press = [&] (Key k, bool down) {
      int i = int(k);
      KeyAction& a = g_keyActions[i];

      if (!g_keyTried && live && vrNvseAvailable()) {   // 02/12 e: only in a ride (never before the bridge is up)
        g_keyTried = true;
        g_keyScript = vrNvseCompile("ref rWho\nfloat wqDown\nfloat wqKey\nfloat wqC\nfloat wqD\nint wqK\n"
                                    "Begin Function { rWho, wqDown, wqKey, wqC, wqD }\nlet wqK := wqKey\n"
                                    "if wqDown\nHoldKey wqK\nelse\nReleaseKey wqK\nendif\nSetFunctionValue wqK\nEnd\n");

        if (!g_keyScript)
          Logger::warn("VR: Drivables buttons: the HoldKey / ReleaseKey script did NOT compile: the mod's keys cannot be pressed");
      }

      if (down == g_keyDown[i] || a.code <= 0 || a.code > 263)
        return;

      double value = 0.0;
      uintptr_t pc = player();
      bool ok = g_keyScript && pc && vrNvseNumberRefNumbers(g_keyScript, reinterpret_cast<void*>(pc), down ? 1.0f : 0.0f, float(a.code), 0.0f, 0.0f, value);
      g_keyDown[i] = down;

      // 03/12 b: the let-go said too (proves no key stays held)
      if (!down && g_keyLines < 400) {
        g_keyLines++;
        Logger::info(str::format("VR: Drivables buttons: ", a.name, " (key ", a.code, ") let go", ok ? "" : " - the script FAILED"));
      }

      if (down && g_keyLines < 400) {
        g_keyLines++;
        Logger::info(str::format("VR: Drivables buttons: ", a.name, " (key ", a.code, ") pressed by ", a.button, ok ? "" : " - the script FAILED",
          " (ride kind ", g_kind, ", ", g_profile ? g_profile->cls : std::string("no profile"), ")"));
      }
    };
    auto tap = [&] (Key k) {
      press(k, true);
      g_keyUpAt[int(k)] = now + 0.15f;

      if (k == Key::Weapon)
        g_gTapAt = now;   // 04/12 j: the WeaponToggle sync below waits for its result
    };

    // 02/12 e (the 41e5 log: on the horse the left stick's X turned it, 44 deg/s, but its Y full forward for 10 s left it at 0 m/s): on a
    // horse the game's own MoveForward / MoveBack keys held from the left stick's Y as well (d3d9.vrDrivablesMountMoveKeys)
    // 03/12 f (the 9ff4 log, the tilt-rotor gunship: the pad's Jump (B) held, the stick and both triggers, 0 m/s, its fuel 100 all along; the mod:
    // "Hold {Jump} to climb", "Hold {Crouch} to descend", and its controls read the game's KEY binds, 'Jump 39 ... Crouch 1D'): in an aircraft
    // the game's Jump key held with B and its Crouch key with the left stick's click (d3d9.vrDrivablesAirKeys)
    // 03/12 g: with the mod's own pad layout in an aircraft (d3d9.vrDrivablesAirPad) the keys are not held (B is the payload there)
    bool airPad = live && g_airPadOn && g_kind == 2 && g_airClass != 0;

    // 04/12 j (d3d9.vrDrivablesRideFire): a weapon out in a ride that takes one switches the triggers (above, at g_rideFireOn)
    if (g_on && in.live)
      modLogPoll(now);   // every 0.2 s in game (its mount lines come before our ride starts)

    bool weaponOutNow = live && VrWeaponDrawn::weaponOut();
    bool takesWeapon = live && g_rideFireOn && !airPad && rideTakesWeapon();

    if (takesWeapon && weaponOutNow)
      g_rideArmedUntil = now + 0.3f;

    bool armedMap = takesWeapon && (weaponOutNow || now < g_rideArmedUntil);

    if (armedMap != g_rideArmedMap) {
      g_rideArmedMap = armedMap;

      if (g_gLines < 200) {
        g_gLines++;
        Logger::info(armedMap
          ? str::format("VR: Drivables ride fire: a weapon OUT in '", g_profile ? g_profile->cls : std::string("no profile"), "' (kind ", g_kind,
              "): the right trigger = the mod's {Fire} only (the left mouse button, key ", g_keyActions[int(Key::Fire)].code, "), the left trigger = the throttle",
              " (the game's pad RT", g_kind == 4 ? ", the horse's 'move forward'" : "", "), the left stick back = the game's MoveBack (key ", g_moveKey[1],
              g_kind == 4 ? ": slow / stop)" : ": brake / reverse)", " (d3d9.vrDrivablesRideFire)")
          : str::format("VR: Drivables ride fire: the weapon away in '", g_profile ? g_profile->cls : std::string("no profile"),
              "': the triggers back to the ride's (the right one the pad RT, the left one the pad LT)"));
      }
    }

    if (live && g_rideFireOn && weaponOutNow && !takesWeapon && g_kind != 0 && !g_turretRide && g_kind != 2 && !g_rideNoWeaponSaid) {
      g_rideNoWeaponSaid = 1;
      Logger::info(str::format("VR: Drivables ride fire: '", g_profile ? g_profile->cls : std::string("no profile"), "' (route ",
        g_profile ? g_profile->route : std::string("-"), ") takes NO personal weapon (the mod's guide: not the skateboard, boats, aircraft, tanks;",
        " its INI bDriveByWeapons ", g_profile ? g_profile->driveBy : -1, "): the triggers stay the ride's"));
    }

    for (int c = 0; c < 4; c++) {
      bool want = c < 2 ? live && ((g_mountKeysOn && g_kind == 4) || (c == 1 && g_rideArmedMap && g_kind == 1)) && !in.x && (c == 0 ? in.moveY > 0.5f : in.moveY < -0.5f)
                        : live && g_airKeysOn && !airPad && g_kind == 2 && !in.x && (c == 2 ? in.b : in.leftClick);
      int code = g_moveKey[c];

      if (want == g_moveDown[c] || code <= 0 || code > 255)
        continue;

      press(Key::Horn, false);   // (compiles the key script once; the horn is not down here)
      double value = 0.0;
      uintptr_t pc = player();
      bool ok = g_keyScript && pc && vrNvseNumberRefNumbers(g_keyScript, reinterpret_cast<void*>(pc), want ? 1.0f : 0.0f, float(code), 0.0f, 0.0f, value);
      g_moveDown[c] = want;

      if (want && g_keyLines < 400) {
        g_keyLines++;
        Logger::info(str::format("VR: Drivables buttons: the game's ", c == 0 ? "MoveForward" : c == 1 ? "MoveBack" : c == 2 ? "Jump" : "Crouch", " (key ", code, ") held by ",
          c < 2 ? (g_kind == 4 ? "the left stick on the horse" : "the left stick back (a weapon out: the ride's brake / reverse)") : c == 2 ? "B in the aircraft" : "the left stick's click in the aircraft",
          ok ? "" : " - the script FAILED"));
      }
    }

    if (!live) {
      g_ltToGame = false;   // 03/12 d
      g_rtToGame = false;   // 03/12 e
      g_airPadLive = false; // 03/12 g
      g_padHeld = 0;
      g_padRT = g_padLT = g_padBWas = false;
      std::fill(std::begin(g_padTapUntil), std::end(g_padTapUntil), 0.0f);
      g_ltTapUntil = 0.0f;
      g_fireRtWas = g_fireWatch = g_fireArmedWas = false;   // 04/12 f

      for (int i = 0; i < int(Key::Count); i++)
        press(Key(i), false);

      g_xWas = false;
      g_xChord = false;
      g_yWasX = false;
      std::fill(std::begin(g_chordWas), std::end(g_chordWas), false);
      return;
    }

    // 03/12 f: the aircraft's Ignition asked by the engine check
    if (g_igniteWanted) {
      g_igniteWanted = false;
      tap(Key::Ignition);
    }

    // taps let go after 0.15 s (the game's poll sees them down at least a frame)
    for (int i = 0; i < int(Key::Count); i++) {
      if (g_keyDown[i] && g_keyUpAt[i] > 0.0f && now >= g_keyUpAt[i]) {
        g_keyUpAt[i] = 0.0f;
        press(Key(i), false);
      }
    }

    // 03/12 d (user: "I still can't accelerate and drive"; PROVED in the 5b9a log: the buggy sat at 0.03 m/s with the left stick full
    // forward and went 0.03 -> 22 m/s only while the game's pad had RT 255, slowing as soon as RT was 0 again; in c2a6 RT was never pressed
    // and it crawled at 1.9 m/s at most): the mod drives on the pad's triggers, RT throttle (FNVVR's right trigger already reaches the game
    // as RT), LT brake / reverse: our left trigger goes to the game's LT in a ride (d3d9.vrDrivablesTriggers), the boost moved to the right
    // stick's click; in cars the handbrake on B (as FNVVR's own cars; the c2a6 log: the left grip, where VR hands rest, pressed it 20 times)
    bool x = in.x;
    bool carLike = g_kind == 1 && !(g_profile && (g_profile->route == "motorcycle" || g_profile->route == "bicycle" || g_profile->route == "other"
      || g_profile->route == "hover" || g_profile->route == "horse"));
    g_ltToGame = g_triggersOn && in.leftTrigger && !x;
    // 03/12 e (user on 9e16: "the buggy only reverses with the left, the right doesn't work"; the log: RT 0 in every input line, no weapon out,
    // our holster flag 1; the code: vr_controls drops Attack while the hands are free (VrControls::setHandsFree, the holster rule) and
    // the game's RT is our Attack): the raw right trigger goes to the game's RT in a ride whatever the weapon (d3d9.vrDrivablesTriggers)
    g_rtToGame = g_triggersOn && in.rightTrigger && !x;

    // 04/12 j: a weapon out (d3d9.vrDrivablesRideFire): the left trigger is the throttle (the pad's RT), no pad LT, the right one fires (below)
    if (g_rideArmedMap) {
      g_rtToGame = g_triggersOn && in.leftTrigger && !x;
      g_ltToGame = false;
    }
    // 03/12 g (the 56b2 log: in every aircraft the left grip held the mod's Handbrake, 'pressed by ... left grip held (ride kind 2)' dozens of
    // times, the hands resting there): no handbrake in an aircraft with its pad layout
    // 04/12 (user on the skateboard, the d6f0 log: before each of his MARKs #7, #11-#14 'Handbrake (key 56) pressed by ... left grip held (ride
    // kind 1, Kick skateboard)' and the MARK's 'keys held by FNVVR: Handbrake (56)': the MARK's chord is BOTH grips then Y, and on a bike / the
    // skateboard / a mount the left grip is the handbrake = the board's manual (rear wheels) and, in the air, its grab (the mod's help 'deck.manual',
    // 'deck.grab'), so each mark put the rider into those poses (MARK #14 in the air: the mod's head 86 cm under our eyes): with the right grip held
    // too the handbrake is kept back, and the left grip alone counts after 0.08 s (both grips are squeezed together) (d3d9.vrDrivablesBothGripsNoBrake)
    bool leftBrake = in.leftGrip && !x;

    if (g_gripsNoBrakeOn && !carLike && !airPad) {
      if (!in.leftGrip || in.rightGrip)
        g_leftGripAloneAt = -1.0f;
      else if (g_leftGripAloneAt < 0.0f)
        g_leftGripAloneAt = now;

      bool both = in.leftGrip && in.rightGrip;

      if (both && !g_keyDown[int(Key::Handbrake)] && !g_brakeHeldBack && live && g_brakeHeldBackLogs < 40) {
        g_brakeHeldBackLogs++;
        Logger::info(str::format("VR: Drivables buttons: Handbrake kept back: BOTH grips held (the MARK's chord; d3d9.vrDrivablesBothGripsNoBrake) (ride kind ", g_kind,
          ", ", g_profile ? g_profile->cls : std::string("no profile"), ")"));
      }

      g_brakeHeldBack = both;
      leftBrake = leftBrake && !in.rightGrip && g_leftGripAloneAt >= 0.0f && now - g_leftGripAloneAt >= 0.08f;
    }

    press(Key::Handbrake, airPad ? false : carLike ? (in.b && !x) : leftBrake);
    press(Key::Boost, in.rightClick && !x);

    // 03/12 d: the turret's / aircraft's guns ({Fire} = the left mouse button) on the right grip there (the gun hand has no gun in a tank)
    // 03/12 g: an aircraft with its pad layout fires on the pad (a plane's X, a VTOL's RT, the mod's guide), not by the mouse key
    bool fireRide = g_turretRide || g_kind == 2;
    // 04/12 f (user: on the bikes "the RIGHT hand must be able to shoot"): a weapon out in a ride is fired by the right trigger exactly as on the
    // horse: the raw trigger goes to the game's pad RT in every ride (above; vr_controls), and the game's RT is its Attack; on wheels that RT is
    // also the mod's throttle (NOT separated). Whether the game's Attack acts in the mod's rides is NOT proven (no shot ever logged in a ride),
    // so each press with a weapon out is said with the projectiles fired in the next 0.6 s. The mod's own drive-by fires on its {Fire} (the left
    // mouse button; its INI: 'lmb fires the equipped weapon while driving, first press draws it'): on a bike that key is held with the
    // trigger only with d3d9.vrDrivablesBikeFireLmb (off by default; the mod's shot then is its own, from its crosshair, not our hand)
    int32_t armedType = -1;
    bool armed = VrWeaponDrawn::weaponOut() && VrWeaponDrawn::equippedWeapon(armedType) != nullptr;
    bool rtNow = in.rightTrigger && !x;
    bool bikeLmb = !g_rideFireOn && g_bikeFireLmbOn && bikeRoute() && armed && rtNow;
    bool rideLmb = g_rideArmedMap && rtNow;   // 04/12 j (d3d9.vrDrivablesRideFire)

    // 05/12 (the 050106 log: 'RT 255' at L5321 (the trigger held as the throttle), A for the exit, the weapon came out "0 s after A" (L5339)
    // and our right trigger became the mod's {Fire} that same frame (L5338), held until the ride ended (L5358): a shot nobody pressed for):
    // d3d9.vrDrivablesRideFireFresh: the {Fire} by the right trigger only after it was let go once with the weapon-out mapping on, and
    // never from A (the exit) to 2.5 s after it
    if (!g_rideArmedMap)
      g_rideRtLetGo = false;
    else if (!rtNow)
      g_rideRtLetGo = true;

    if (rideLmb && g_rideFireFreshOn) {
      bool aNear = (live && in.a && !x) || now - g_aPressedAt < 2.5f;

      if (!g_rideRtLetGo || aNear) {
        rideLmb = false;

        if (g_rideFreshSaid++ == 0) {
          Logger::info(str::format("VR: Drivables ride fire: the right trigger NOT sent as the mod's {Fire}: ",
            aNear ? str::format("A (the exit) ", std::max(0.0f, now - g_aPressedAt), " s ago (no fire from A to 2.5 s after it)")
                  : std::string("it was already held (the throttle) when the weapon came out: let go and press again to fire"),
            " (d3d9.vrDrivablesRideFireFresh; said once a ride)"));
        }
      }
    }
    g_keyActions[int(Key::Fire)].button = rideLmb ? "the right trigger (a weapon out in a ride; d3d9.vrDrivablesRideFire)"
      : bikeLmb ? "the right trigger (a bike, a weapon out; d3d9.vrDrivablesBikeFireLmb)" : "right grip (tanks, aircraft)";
    press(Key::Fire, (fireRide && !airPad && in.rightGrip && !x) || bikeLmb || rideLmb);

    // the game's Attack (our right trigger) kept from the pad's RT while the weapon-out mapping holds (the RT is the throttle then)
    if (g_rideArmedMap)
      take.attack = true;

    // 04/12 j (user: "when FNVVR draws a weapon in a ride, tap the mod's G so it counts it drawn"; the 2044 mod log: 'driveby: holster on mount',
    // then 'bicycle weapon holster (wants 1 drawn 0 -> 0/0)': a weapon drawn by FNVVR alone is put away again by the mod): from 1.5 s after
    // boarding, the game's weapon coming out with no G of ours in the last second and the mod not armed by its log: G tapped once (the mod
    // draws, its drive-by armed); going away with the mod ARMED by its log and neither our G nor its own holster just before: G tapped so it
    // holsters too; our G that put the weapon away (the mod was armed already) tapped once more; at most 8 a ride
    if (live && in.a && !x)
      g_aPressedAt = now;   // 04/12 k: the exit (the game's Activate; X + A is the lights)

    if (live && g_rideFireOn && rideTakesWeapon() && now - g_enteredAt >= 1.5f) {
      bool ours = now - g_gTapAt < 1.0f;
      bool exiting = now - g_aPressedAt < 2.5f;   // 04/12 k
      bool modAway = now - g_modHolsterAt < 0.6f;
      auto syncTap = [&] (const char* why) {
        if (g_gAutoTaps >= 8) {
          if (g_gLines < 200 && g_gAutoTaps++ == 8) {
            g_gLines++;
            Logger::info("VR: Drivables ride fire: WeaponToggle sync: 8 taps in this ride, no more (they could be fighting the mod's own draw / holster)");
          }

          return;
        }

        g_gAutoTaps++;
        const char* label = g_keyActions[int(Key::Weapon)].button;
        g_keyActions[int(Key::Weapon)].button = "the WeaponToggle sync (no button of the player's)";   // 04/12 k: the log said 'X held + right grip'
        tap(Key::Weapon);
        g_keyActions[int(Key::Weapon)].button = label;

        if (g_gLines < 200) {
          g_gLines++;
          Logger::info(str::format("VR: Drivables ride fire: WeaponToggle (G, key ", g_keyActions[int(Key::Weapon)].code, ") TAPPED: ", why,
            " (the mod's drive-by by its log: ", g_modArmed == 1 ? "ARMED" : g_modArmed == 0 ? "holstered" : "not told", "; tap ", g_gAutoTaps, " of 8)"));
        }
      };

      if (!g_gSyncLive) {
        g_gSyncLive = true;
        g_gArmedPrev = false;   // a weapon already out now counts as coming out
      }

      if (weaponOutNow && !g_gArmedPrev) {
        if (ours) {
          if (g_gLines < 200 && ++g_gLines)
            Logger::info("VR: Drivables ride fire: the weapon came out after our WeaponToggle tap (the mod drew it): no sync tap");
        } else if (g_modArmed == 1) {
          if (g_gLines < 200 && ++g_gLines)
            Logger::info("VR: Drivables ride fire: the weapon came out with the mod's drive-by already ARMED (its log): no sync tap");
        } else if (exiting) {
          if (g_gLines < 200 && ++g_gLines)
            Logger::info(str::format("VR: Drivables ride fire: the weapon came out ", now - g_aPressedAt, " s after A (the exit / the game's Activate): no sync tap"));
        } else {
          g_gOutPending = true;   // 04/12 k: tapped 0.3 s later if the ride is still on (an exit's weapon is not)
          g_gOutAt = now;
        }

        g_gSyncRetry = false;
      } else if (!weaponOutNow && g_gArmedPrev && g_gOutPending) {
        // 04/12 k: gone within 0.3 s (the mod put it back at once, the 2044 log's 'holster (wants 1 drawn 0 -> 0/0)'): the tap below
      } else if (!weaponOutNow && g_gArmedPrev) {
        if (ours && !g_gSyncRetry && now - g_gTapAt < 1.0f && g_gAutoTaps > 0 && g_gAutoTaps <= 8) {
          g_gSyncRetry = true;
          syncTap("our sync tap PUT THE WEAPON AWAY (the mod was armed already): once more so it draws");
        } else if (ours) {
          if (g_gLines < 200 && ++g_gLines)
            Logger::info("VR: Drivables ride fire: the weapon went away after a WeaponToggle tap: no sync tap");
        } else if (modAway || g_modArmed == 0) {
          if (g_gLines < 200 && ++g_gLines)
            Logger::info("VR: Drivables ride fire: the weapon went away by the MOD itself (its log): no sync tap");
        } else if (g_modArmed == 1) {
          syncTap("FNVVR put the weapon away, the mod's drive-by ARMED (its log)");
        } else {
          if (g_gLines < 200 && ++g_gLines)
            Logger::info("VR: Drivables ride fire: the weapon went away; the mod's drive-by not told by its log: no sync tap (no fight)");
        }
      }

      // 04/12 k: the weapon came out 0.3 s ago, the ride still on, no A since: the mod told by G
      if (g_gOutPending && now - g_gOutAt >= 0.3f) {
        g_gOutPending = false;

        if (now - g_aPressedAt < 2.5f) {
          if (g_gLines < 200 && ++g_gLines)
            Logger::info("VR: Drivables ride fire: A pressed (the exit) within 0.3 s of the weapon coming out: no sync tap");
        } else if (now - g_gTapAt < 1.0f) {
          if (g_gLines < 200 && ++g_gLines)
            Logger::info("VR: Drivables ride fire: a WeaponToggle of the player's within 0.3 s of the weapon coming out: no sync tap");
        } else {
          syncTap(weaponOutNow ? "FNVVR drew the weapon (the holster / the wheel) 0.3 s ago, still out, the mod's drive-by not armed"
                               : "FNVVR drew the weapon and it went away within 0.3 s (the mod put it back), the mod's drive-by not armed");
        }
      }

      g_gArmedPrev = weaponOutNow;
    } else {
      g_gOutPending = false;   // 04/12 k: not in a ride (an exit): nothing waits
    }

    // 04/12 l: a weapon chosen on the quick wheel in a ride (vrDrivablesWheelPickedWeapon): 0.35 s later (its equip done), when the ride
    // takes it and the weapon is not out, G tapped so the mod draws it (its drive-by armed); a weapon the ride's INI refuses (one-handed
    // pistols only: animation types 3 and 4) said and not tapped
    if (g_wheelPicked) {
      if (g_wheelPickAt < 0.0f)
        g_wheelPickAt = now;

      if (!live || !g_rideFireOn) {
        g_wheelPicked = false;
      } else if (now - g_wheelPickAt >= 0.35f) {
        g_wheelPicked = false;
        int32_t type = -1;
        bool have = VrWeaponDrawn::equippedWeapon(type) != nullptr;
        int all = g_profile && g_profile->allWeapons >= 0 ? g_profile->allWeapons : g_driveByAllDefault;
        bool allowed = all != 0 || type == 3 || type == 4;
        std::string why;

        if (!rideTakesWeapon())
          why = "this ride takes no personal weapon";
        else if (!have)
          why = "nothing equipped";
        else if (!allowed)
          why = str::format("animation type ", type, " is not a one-handed pistol and this ride takes one-handed pistols only (the mod's INI bDriveByAllWeapons ",
            all, "): choose a pistol");
        else if (weaponOutNow || g_gOutPending)
          why = "the weapon is out already (the sync above tells the mod)";
        else if (now - g_gTapAt < 1.0f)
          why = "a WeaponToggle in the last second";
        else if (now - g_aPressedAt < 2.5f)
          why = "A pressed in the last 2.5 s (the exit)";
        else if (g_gAutoTaps >= 8)
          why = "8 taps in this ride already";

        if (!why.empty()) {
          if (g_gLines < 200 && ++g_gLines)
            Logger::info(str::format("VR: Drivables ride fire: '", g_wheelPickName, "' chosen on the quick wheel in '", g_profile ? g_profile->cls : std::string("no profile"),
              "': no WeaponToggle tap: ", why, " (d3d9.vrDrivablesWheelDraw)"));
        } else {
          g_gAutoTaps++;
          const char* label = g_keyActions[int(Key::Weapon)].button;
          g_keyActions[int(Key::Weapon)].button = "the quick wheel's choice (no button of the player's)";
          tap(Key::Weapon);
          g_keyActions[int(Key::Weapon)].button = label;

          if (g_gLines < 200 && ++g_gLines)
            Logger::info(str::format("VR: Drivables ride fire: WeaponToggle (G, key ", g_keyActions[int(Key::Weapon)].code, ") TAPPED: '", g_wheelPickName,
              "' (animation type ", type, ") chosen on the quick wheel in '", g_profile ? g_profile->cls : std::string("no profile"), "' (the mod's drive-by ",
              all ? "takes every ranged weapon" : "takes one-handed pistols", "; tap ", g_gAutoTaps, " of 8; d3d9.vrDrivablesWheelDraw)"));
        }
      }
    }

    // 04/12 g (the 1919 log: the weapon came out at L17765 with the trigger ALREADY held as the throttle ('RT 255' at L17752 / L17761) and the
    // ride ended 0.2 s later (L17775): no press with a weapon out, no line): a window also starts when the weapon comes out with the trigger
    // held, and every 2 s while it stays held
    bool fireStart = rtNow && armed && !g_fireWatch && (!g_fireRtWas || !g_fireArmedWas || now - g_fireRtAt >= 2.0f);
    g_fireArmedWas = armed;

    if (fireStart) {
      g_fireHeld = g_fireRtWas;
      g_fireWatch = true;
      g_fireRtAt = now;
      g_fireCountAt = vrPlayerProjectileCount();
      g_fireHandAt = vrPlayerHandProjectileCount();
      g_fireLmbSeen = false;
      g_fireModLines = 0;
      g_fireModRefusal.clear();
      uintptr_t pcNow = player();
      g_fireControls = pcNow && VrGameMemory::readable(pcNow + VrGame::PlayerDisabledControls, 1)
        ? int(*reinterpret_cast<const uint8_t*>(pcNow + VrGame::PlayerDisabledControls)) : -1;
      g_fireType = armedType;
      g_fireLmb = bikeLmb;
    }

    g_fireRtWas = rtNow;

    // 04/12 h (the 1959 log: 0 projectiles after all 25 presses, buggy and horse; NOT proven why): the player's actions in the window (the
    // game's own: 2-6 = attack, 9 = reload, -1 = none), so the next log says whether the game started an attack at all
    if (fireStart)
      g_fireActions = 0;

    if (g_fireWatch) {
      g_fireLmbSeen = g_fireLmbSeen || g_keyDown[int(Key::Fire)];
      int32_t act = VrWeaponDrawn::playerAction();
      g_fireActions |= act >= -1 && act < 30 ? (1u << uint32_t(act + 1)) : 0x80000000u;
    }

    if (g_fireWatch && now - g_fireRtAt >= 0.6f) {
      g_fireWatch = false;
      uint32_t fired = vrPlayerProjectileCount() - g_fireCountAt;
      uint32_t fromHand = vrPlayerHandProjectileCount() - g_fireHandAt;
      std::string acts;

      for (int32_t a = -1; a < 30; a++) {
        if (g_fireActions & (1u << uint32_t(a + 1)))
          acts += str::format(acts.empty() ? "" : " ", a);
      }

      if (g_fireActions & 0x80000000u)
        acts += " (other)";

      bool attacked = (g_fireActions & (0x1Fu << 3)) != 0;   // actions 2-6

      if (g_fireLines < 80) {
        g_fireLines++;
        Logger::info(str::format("VR: Drivables fire: the right trigger ", g_fireHeld ? "HELD (a weapon came out with it held, or still held)" : "pressed",
          " with a weapon out (animation type ", g_fireType, ") in '",
          g_profile ? g_profile->cls : std::string("no profile"), "' (kind ", g_kind, g_profile ? ", route " + g_profile->route : std::string(), "): sent to the game's pad RT ",
          g_triggersOn && !airPad ? "yes" : "NO", bikeRoute() || (g_kind == 1 && !g_profile) ? " (on wheels also the mod's throttle)" : "",
          g_fireLmb ? " and the mod's {Fire} (left mouse button) held (d3d9.vrDrivablesBikeFireLmb)" : "",
          "; the game fired ", fired, " projectile(s) in the next 0.6 s", fired ? "" : " (NOTHING fired: the game's Attack did not act in the ride, or the weapon was empty / reloading)",
          fired ? str::format(" (", fromHand, " of them put on our hand's muzzle, along its aim)") : std::string(),
          "; the player's actions in it: ", acts.empty() ? std::string("-") : acts, attacked ? " (an ATTACK started)" : " (NO attack action: the game never began one)",
          (g_fireActions & (1u << 14)) ? " (13 = the game waits for a special idle: the mod's seated rider idle; the attack never starts in it)" : "",
          // 04/12 j: the player's disabled controls at the press (PlayerCharacter +0x680; 0x08 = fighting off) and the mod's {Fire} (its drive-by)
          str::format("; the disabled controls 0x", std::hex, g_fireControls, std::dec, (g_fireControls >= 0 && (g_fireControls & 0x08)) ? " (FIGHTING disabled)" : " (fighting allowed)",
            "; the mod's {Fire} (left mouse button, its drive-by) ", g_fireLmbSeen ? "held in it" : "NOT held in it",
            "; the mod's weapon lines in it ", g_fireModLines, g_fireModRefusal.empty() ? std::string() : " (REFUSED: '" + g_fireModRefusal + "')",
            g_fireLmbSeen && !fired ? " -> the mod's drive-by did NOT fire (fallback: our own TESObjectWEAP::Fire, not built)" : "",
            fired && fromHand < fired ? str::format(" -> ", fired - fromHand, " shot(s) NOT from our hand") : std::string(),
            g_rideArmedMap ? " [weapon-out mapping: right trigger = {Fire}, left = throttle]" : ""),
          g_kind == 1 && bikeRoute() ? str::format("; the right arm ", g_bikeGunSaid == 1 ? "free (off the bar)" : "on the bar") : std::string()));
      }
    }

    // 03/12 g (PROVED in the 56b2 log against the mod's own pad layouts, its guide's control-data.js): (1) the VTOL's climb / descend are the
    // pad's RB / LB, which FNVVR never sent (no 0x100 / 0x200 in any 'Drivables input' line), while B put the pad's Y (0x8000) = the
    // aircraft's PAYLOAD, and the keyboard's Space held by HoldKey did not lift it (0.02-0.03 m/s while held); (2) the planes (twin, bomber,
    // fighter) were driven on RT to 27 / 33 / 23 m/s with the left stick held FORWARD (+31000) the whole run = the nose DOWN on the mod's
    // pad ('LS pitch / bank, pull back to raise the nose'), never pulled back; their rudder is the pad's LB / RB (never sent); (3) the
    // left stick's click went to the game as L3 (0x40 seen) = a plane's landing gear / the alien craft's tractor beam. Now in an aircraft
    // our buttons go onto the mod's own pad buttons (d3d9.vrDrivablesAirPad); vr_controls hands them over (vrDrivablesAirPadApply)
    if (airPad) {
      g_airPadLive = true;
      g_ltToGame = g_rtToGame = false;
      uint16_t held = 0;
      bool rt = false, lt = false;

      if (g_airClass == 1) {
        rt = in.rightTrigger && !x;                                   // throttle up
        lt = in.leftTrigger && !x;                                    // throttle down / brake
        held |= in.turnX < -0.5f && !x ? 0x0100 : 0;                  // LB rudder left
        held |= in.turnX >  0.5f && !x ? 0x0200 : 0;                  // RB rudder right
        held |= in.rightGrip && !x ? 0x4000 : 0;                      // X guns
      } else {
        held |= in.rightTrigger && !x ? 0x0200 : 0;                   // RB climb / burner
        held |= in.leftTrigger && !x ? 0x0100 : 0;                    // LB descend / vent

        if (g_airClass == 2) {
          rt = in.rightGrip && !x;                                    // RT the gun
          held |= x && in.leftClick ? 0x0040 : 0;                     // L3 held: the alien craft's tractor beam
        }
      }

      // B: the payload (the pad's Y), a tap
      if (in.b && !x && !g_padBWas && g_airClass != 3)
        g_padTapUntil[15] = now + 0.15f;

      g_padBWas = in.b && !x;

      if (held != g_padHeld || rt != g_padRT || lt != g_padLT) {
        uint16_t pressed = uint16_t(held & ~g_padHeld);

        if ((pressed || (rt && !g_padRT) || (lt && !g_padLT)) && g_padLines < 400) {
          g_padLines++;
          Logger::info(str::format("VR: Drivables air pad: now held ", padNames(held), rt ? " RT" : "", lt ? " LT" : "", " (",
            g_airClass == 1 ? "plane: RT throttle up, LT down / brake, LB / RB rudder, X guns" : g_airClass == 2 ? "VTOL: RB climb, LB descend, RT gun, L3 beam"
            : "balloon: RB burner, LB vent", ")"));
        }

        g_padHeld = held;
        g_padRT = rt;
        g_padLT = lt;
      }

      take.jump = true;     // B is the payload, never the game's Jump (the pad's Y)
      take.attack = true;   // the pad's RT is set by the layout alone
    } else {
      g_airPadLive = false;
      g_padHeld = 0;
      g_padRT = g_padLT = false;
    }

    // a pad tap of the layout (0.15 s), said in the log
    auto padTap = [&] (int bit, const char* what) {
      g_padTapUntil[bit] = now + 0.15f;

      if (g_padLines < 400) {
        g_padLines++;
        Logger::info(str::format("VR: Drivables air pad: ", what, " (the pad's ", padNames(uint16_t(1u << bit)), ", a tap)"));
      }
    };

    if (fireRide)
      take.rightGrip = true;

    if (carLike)
      take.jump = true;   // B is the handbrake in cars
    take.reload = true;           // X is ours in a ride (its tap the horn, held the chords)
    take.leftTrigger = true;
    take.leftGrip = true;
    take.rightClick = true;

    // 03/12 l (user: "I can't SHOOT on the horse"; the 339d log: 'weapon out 0' all the horse ride, no 'WeaponToggle' pressed, the mod's mounted
    // combat draws by {WeaponToggle} 'Draw weapon'): on a mount a short right-grip tap with the hand away from the right rein (over 30 cm; on it
    // the grip holds the rein) toggles the mod's weapon (its G key); the trigger then fires (the game's RT = its Attack) (d3d9.vrDrivablesGripHands)
    if (g_kind == 4 && g_gripOn && !x) {
      if (in.rightGrip && !g_mountGripWas) {
        g_mountGripAt = now;
        g_mountGripFar = !g_gripNode[1] || g_gripDist[1] > 0.30f * U;
      } else if (!in.rightGrip && g_mountGripWas && g_mountGripFar && now - g_mountGripAt < 0.4f) {
        tap(Key::Weapon);
      }

      g_mountGripWas = in.rightGrip;
    } else {
      g_mountGripWas = false;
    }

    // X held: a chord's button presses its action once (and is kept from the game); X alone let go within 0.4 s: the horn; X alone 0.8 s: the whistle
    if (x) {
      if (!g_xWas) {
        g_xSince = now;
        g_xChord = false;
      }

      const bool buttons[8] = { in.a, in.b, in.rightTrigger, in.leftTrigger, in.leftClick, in.rightClick, in.rightGrip, in.leftGrip };
      const Key actions[8] = { Key::Lights, Key::Recover, Key::Payload, Key::Gear, Key::Cruise, Key::LookBack, Key::Weapon, Key::Ignition };

      for (int i = 0; i < 8; i++) {
        if (buttons[i] && !g_chordWas[i]) {
          g_xChord = true;

          // 03/12 g: the aircraft's chords on the mod's own pad buttons (d3d9.vrDrivablesAirPad)
          if (airPad && i == 0 && g_airClass == 2)
            padTap(0, "the searchlight (X + A)");
          else if (airPad && i == 2 && g_airClass == 2)
            g_ltTapUntil = now + 0.15f;   // the flares (the pad's LT)
          else if (airPad && i == 2 && g_airClass == 1)
            padTap(15, "the payload (X + right trigger)");
          else if (airPad && i == 3 && g_airClass == 1)
            padTap(6, "the landing gear (X + left trigger)");
          else if (airPad && i == 3 && g_airClass == 2)
            padTap(7, "the landing gear: auto / down / up (X + left trigger)");
          else if (airPad && i == 4 && g_airClass == 1)
            padTap(0, "the cruise hold (X + left stick click)");
          else if (airPad && i == 7)
            padTap(1, "the ignition (X + left grip)");
          else if (airPad && (i == 2 || i == 3 || i == 4))
            ;   // the balloon has none of these; the VTOL's L3 is held above
          else
            tap(actions[i]);
        }

        g_chordWas[i] = buttons[i];
      }

      // X + Y: a tap the radio's power, held 0.6 s the next station
      if (in.y && !g_yWasX) {
        g_yXSince = now;
        g_xChord = true;
      } else if (!in.y && g_yWasX) {
        tap(now - g_yXSince >= 0.6f ? Key::Radio : Key::Thermal);   // 03/12 d: tap the thermal view, held the radio
      }

      g_yWasX = in.y;

      if (!g_xChord && now - g_xSince >= 0.8f) {
        tap(Key::Whistle);
        g_xChord = true;
      }

      take.activate = take.jump = take.attack = take.leftClick = take.rightGrip = take.y = true;
    } else {
      if (g_xWas && !g_xChord && now - g_xSince < 0.4f) {
        if (airPad && g_airClass == 2)
          padTap(14, "the thermal view (X tap)");   // 03/12 g: the VTOL's X (its guide: 'X Thermal view / stow gun')
        else
          tap(Key::Horn);
      }

      std::fill(std::begin(g_chordWas), std::end(g_chordWas), false);
      g_yWasX = false;
    }

    g_xWas = x;
  }


  void vrDrivablesConfigureE(bool yokeForward, bool showArms, bool mountMoveKeys, bool showHead) {
    g_yokeOn = yokeForward;
    g_fpShowOn = showArms;
    g_mountKeysOn = mountMoveKeys;
    g_showHeadOn = showHead;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesYokeForward ", yokeForward ? "on" : "off", ", ShowArms ", showArms ? "on" : "off",
      ", MountMoveKeys ", mountMoveKeys ? "on" : "off", ", ShowHead ", showHead ? "on" : "off"));
  }


  // 02/12 e (the 41e5 log: in 109 of 124 ride summaries the first-person root's flags 0x280007 = culled, the third-person root drawn
  // 0x40884006; user: "inside the cars my ARMS and HANDS don't appear"): the mod culls the first-person model in its rides (its own first
  // person draws the seated body); in ours it is shown again before the eyes (the Warthog's one-body frame then culls the game's own
  // third-person draw, our body pass shows it), as in FNVVR's own cars
  void vrDrivablesShowFirstPerson() {
    // 03/12 l (user: "getting out the HAND does a strange STRETCH"; the automatic exit MARKs 0.3 s after leaving: the drawn hands 45-67 cm
    // (3e0f #69, #82) and 208 cm (339d #17, the battle tank) from the controllers while the body is held back for the mod's exit clip, 12 cm
    // again by 0.9 s; 'The first-person model has not been placed for 20 frames' then): the first-person model hidden while the body is held
    // back (at most 2.5 s; d3d9.vrDrivablesExitHold), given back as found
    {
      static bool hidByUs = false;
      uintptr_t pcE = player();
      uintptr_t fpE = pcE && VrGameMemory::readable(pcE + VrGame::PlayerFirstPersonRoot, 4) ? rd<uintptr_t>(pcE, VrGame::PlayerFirstPersonRoot) : 0;
      bool hide = g_on && g_exitHoldOn && g_kind == 0 && g_exitHolding;

      if (fpE && VrGameMemory::readable(fpE + VrGame::ObjectFlags, 4)) {
        uint32_t fl = rd<uint32_t>(fpE, VrGame::ObjectFlags);

        if (hide && !(fl & VrGame::ObjectFlagAppCulled)) {
          *reinterpret_cast<uint32_t*>(fpE + VrGame::ObjectFlags) = fl | VrGame::ObjectFlagAppCulled;

          if (!hidByUs)
            Logger::info("VR: Drivables exit: the first-person arms hidden while the body is held back (the mod's exit clip; d3d9.vrDrivablesExitHold)");

          hidByUs = true;
        } else if (!hide && hidByUs) {
          *reinterpret_cast<uint32_t*>(fpE + VrGame::ObjectFlags) = fl & ~VrGame::ObjectFlagAppCulled;
          hidByUs = false;
          Logger::info("VR: Drivables exit: the first-person arms shown again");
        }
      } else if (!hide) {
        hidByUs = false;
      }
    }

    // 04/12 e: the mod's own rider and its arms in our first person on a standing ride: our first-person arms hidden there, given back after
    // (d3d9.vrDrivablesSkateModArms)
    // 04/12 f: and on a bike in our first person while no weapon is out (the mod's rider's hands on the handlebar); a weapon out shows our
    // first-person arms again: the right one with the weapon at its controller, the left one kept on its grip (d3d9.vrDrivablesBikeModRider)
    {
      static bool culledByUs = false;
      // 06/12: and while a mount's boarding holds the eyes (d3d9.vrDrivablesMountHoldView)
      bool modArms = vrDrivablesModArmsFirstPerson() || (g_on && g_kind == 4 && g_moState != 0);
      uintptr_t pcS = player();
      uintptr_t fpS = pcS && VrGameMemory::readable(pcS + VrGame::PlayerFirstPersonRoot, 4) ? rd<uintptr_t>(pcS, VrGame::PlayerFirstPersonRoot) : 0;

      if (fpS && VrGameMemory::readable(fpS + VrGame::ObjectFlags, 4)) {
        uint32_t fl = rd<uint32_t>(fpS, VrGame::ObjectFlags);

        if (modArms && !(fl & VrGame::ObjectFlagAppCulled)) {
          *reinterpret_cast<uint32_t*>(fpS + VrGame::ObjectFlags) = fl | VrGame::ObjectFlagAppCulled;
          culledByUs = true;
        } else if (!modArms && culledByUs) {
          *reinterpret_cast<uint32_t*>(fpS + VrGame::ObjectFlags) = fl & ~VrGame::ObjectFlagAppCulled;
          culledByUs = false;
        }
      } else if (!modArms) {
        culledByUs = false;
      }

      if (modArms)
        return;
    }

    if (!g_on || !g_fpShowOn || g_kind == 0 || g_third)
      return;

    uintptr_t pc = player();
    uintptr_t fp = pc && VrGameMemory::readable(pc + VrGame::PlayerFirstPersonRoot, 4) ? rd<uintptr_t>(pc, VrGame::PlayerFirstPersonRoot) : 0;

    if (!fp || !VrGameMemory::readable(fp + VrGame::ObjectFlags, 4) || rd<uint8_t>(pc, VrGame::PlayerThirdPerson))
      return;

    uint32_t flags = rd<uint32_t>(fp, VrGame::ObjectFlags);

    if (!(flags & VrGame::ObjectFlagAppCulled))
      return;

    *reinterpret_cast<uint32_t*>(fp + VrGame::ObjectFlags) = flags & ~VrGame::ObjectFlagAppCulled;
    g_fpShown++;

    if (!g_fpSaid) {
      g_fpSaid = true;
      Logger::info(str::format("VR: Drivables arms: the first-person model was culled in the ride (flags 0x", std::hex, flags, std::dec,
        "): shown again for our first person (d3d9.vrDrivablesShowArms)"));
    }
  }


  bool vrDrivablesShowHeadFix() {
    return g_on && g_showHeadOn && g_kind != 0;
  }


  void vrDrivablesConfigureF(bool copyPose, bool gripHands, bool exitHold, bool standFromLegs, bool bikeCentre) {
    g_copyOn = copyPose;
    g_gripOn = gripHands;
    g_exitHoldOn = exitHold;
    g_standLegsOn = standFromLegs;
    g_bikeCentreOn = bikeCentre;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesCopyPose ", copyPose ? "on" : "off", ", GripHands ", gripHands ? "on" : "off", ", ExitHold ",
      exitHold ? "on" : "off", ", StandFromLegs ", standFromLegs ? "on" : "off", ", BikeCentre ", bikeCentre ? "on" : "off"));
  }


  bool vrDrivablesCopyPose() {
    return g_on && g_copyOn && g_kind != 0 && g_seatHave;
  }


  // 03/12 a (user: "on the motorbikes my hands must be connected to the HANDLEBARS"; the mod's NIFs: BicycleGripL/R on the motorcycle, the
  // scrambler / enduro, the bicycles; DrvGripL/R / PogoGripL/R on the hopper and the pogo stick; ChariotGripL/R; DrvHorseReinGripL/R in the
  // horse's skeleton; Left/RightLeverGrip on the bucket loader): a hand within 30 cm of its grip is drawn on it (let go past 40 cm), as
  // FNVVR's own cars pin a hand on their wheel; d3d9.vrDrivablesGripHands
  // 04/12 i (user on 531cc9f5ed10: "in THIRD person, getting out of the car my HAND stretches until it reaches the character, as if my hand were
  // behind the 3rd-person body and then gets pulled ... getting IN the car the hand goes inside first, before the body"; the 2134 log, boarding
  // the touring car (L8032): the eyes on the character's head at once while its root came in from 108 cm behind them over 1.9 s ('Body seat
  // diag ... root ... at -108 75 -131 cm from the eyes' L8065, '-58 43 -157' L8096, '9 39 -129' L8108), the arms 'stretched 1.04 ... reached
  // out 0.18 m' (L8129), 'the left arm from the body's shoulder, not the game's (the game's 1.46236 m from the hand' (L8056); leaving from
  // the chase: 'the game's 5.29614 m from the hand' (L6799)): from boarding for 5 s (first person) and for 3 s after leaving, a hand whose
  // controller is past the reach (d3d9.vrDrivablesTransitionReachCm, 60 cm) of the character's own shoulder (Bip01 L/R UpperArm) is
  // drawn at the reach's end towards it (the hand pin: the renderer's glue eases it there and back), let go once back in reach for 0.25 s
  static void transitionHands(const bool tracked[2], const VrVector3 hand[2]) {
    float now = clockNow();
    float dt = g_transLastT >= 0.0f ? std::clamp(now - g_transLastT, 0.0f, 0.1f) : 0.0f;
    g_transLastT = now;
    bool entering = g_kind != 0 && !(g_thirdOn && g_third) && now - g_enteredAt >= 0.0f && now - g_enteredAt < 5.0f;
    bool leaving = g_kind == 0 && now - g_leftAt >= 0.0f && now - g_leftAt < 3.0f;
    bool window = g_on && g_transHandsOn && (entering || leaving);
    uintptr_t root = window ? playerRoot3rd(player()) : 0;
    static const char* const Shoulders[2] = { "Bip01 L UpperArm", "Bip01 R UpperArm" };
    float reach = g_transReachCm * 0.01f * U;

    for (int h = 0; h < 2; h++) {
      uintptr_t sh = root && tracked[h] ? vrFindGameObject(root, Shoulders[h], 40) : 0;
      VrVector3 at = { };
      bool have = sh && VrGameMemory::readable(sh + VrGame::ObjectWorldTranslation, 12);

      if (have) {
        at = rd<VrVector3>(sh, VrGame::ObjectWorldTranslation);
        have = std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z);
      }

      if (!have) {
        if (g_transPinned[h])
          Logger::info(str::format("VR: Drivables transition hands: the ", h ? "right" : "left", " hand let go (", !window ? "the window's end" : "the shoulder or the controller not read",
            ") after ", g_transFrames[h], " frames, its controller at most ", g_transMost[h] / U * 100.0f, " cm from the shoulder"));

        g_transPinned[h] = false;
        continue;
      }

      VrVector3 off = hand[h] - at;
      float d = vrLength(off);

      if (!g_transPinned[h] && d > reach * 1.1f) {
        g_transPinned[h] = true;
        g_transInFor[h] = 0.0f;
        g_transMost[h] = d;
        g_transFrames[h] = 0;
        Logger::info(str::format("VR: Drivables transition hands: the ", h ? "right" : "left", " controller ", d / U * 100.0f, " cm from the character's shoulder ",
          entering ? str::format(now - g_enteredAt, " s after boarding") : str::format(now - g_leftAt, " s after leaving"),
          ": the hand drawn at ", g_transReachCm, " cm from it towards the controller (d3d9.vrDrivablesTransitionHands)"));
      }

      if (!g_transPinned[h])
        continue;

      g_transMost[h] = std::max(g_transMost[h], d);
      g_transFrames[h]++;
      g_transInFor[h] = d < reach ? g_transInFor[h] + dt : 0.0f;
      g_transPinAt[h] = d > reach && d > 1e-4f ? at + off * (reach / d) : hand[h];

      if (g_transInFor[h] >= 0.25f) {
        g_transPinned[h] = false;
        Logger::info(str::format("VR: Drivables transition hands: the ", h ? "right" : "left", " hand back on its controller (in the shoulder's reach 0.25 s) after ",
          g_transFrames[h], " frames, its controller at most ", g_transMost[h] / U * 100.0f, " cm from the shoulder"));
      }
    }
  }


  void vrDrivablesHandsFrame(const bool tracked[2], const VrVector3 hand[2]) {
    transitionHands(tracked, hand);
    bool live = g_on && g_gripOn && g_kind != 0 && rideValid();
    uintptr_t root = live ? reference3D(g_ref) : 0;

    if (!root) {
      for (int h = 0; h < 2; h++) {
        if (g_gripPinned[h])
          Logger::info(str::format("VR: Drivables hands: the ", h ? "right" : "left", " hand off its grip (out of the ride)"));

        g_gripPinned[h] = false;
      }

      g_gripRoot = 0;
      g_gripSearched = false;
      return;
    }

    if (root != g_gripRoot || !g_gripSearched) {
      static const char* const Pairs[][2] = { { "BicycleGripL", "BicycleGripR" }, { "DrvGripL", "DrvGripR" }, { "PogoGripL", "PogoGripR" },
        { "ChariotGripL", "ChariotGripR" }, { "DrvHorseReinGripL", "DrvHorseReinGripR" }, { "LeftLeverGrip", "RightLeverGrip" } };
      g_gripRoot = root;
      g_gripSearched = true;
      g_gripNode[0] = g_gripNode[1] = 0;

      VrVector3 rootAt = rd<VrVector3>(root, VrGame::ObjectWorldTranslation);

      for (const auto& p : Pairs) {
        uintptr_t l = vrFindGameObject(root, p[0], 24), r = vrFindGameObject(root, p[1], 24);

        // 03/12 b (the offline sweep: the fighter's stick / throttle grips are meshes at the model's origin): a pair at the root is no grip
        if (l && r && vrLength(rd<VrVector3>(l, VrGame::ObjectWorldTranslation) - rootAt) < 0.05f * U && vrLength(rd<VrVector3>(r, VrGame::ObjectWorldTranslation) - rootAt) < 0.05f * U)
          continue;

        if (l && r) {
          g_gripNode[0] = l;
          g_gripNode[1] = r;
          g_gripName[0] = p[0];
          g_gripName[1] = p[1];
          break;
        }
      }

      Logger::info(g_gripNode[0] ? str::format("VR: Drivables hands: the ride's grips found: ", g_gripName[0], " / ", g_gripName[1],
                                               " (a hand within 30 cm is drawn on its grip)")
                                 : std::string("VR: Drivables hands: no grips in this ride's 3D (the hands stay free)"));
    }

    float now = clockNow();
    // 04/12 f: on a bike in our first person with a weapon out (the mod's rider's arms give way to ours) the left hand stays on its grip
    // while its controller is within d3d9.vrDrivablesBikeLeftBarCm (let go 5 cm past it: a hand brought far away is free again)
    const bool bikeGun = vrDrivablesBikeGunArm();

    for (int h = 0; h < 2; h++) {
      uintptr_t n = g_gripNode[h];

      if (!n || !tracked[h] || !VrGameMemory::readable(n + VrGame::ObjectWorldTranslation, 12)) {
        g_gripPinned[h] = false;
        continue;
      }

      float d = vrLength(hand[h] - rd<VrVector3>(n, VrGame::ObjectWorldTranslation));
      g_gripDist[h] = d;
      bool was = g_gripPinned[h];
      // 03/12 b: the gun's hand (the right one, a weapon out) never takes a grip, as in FNVVR's own cars
      bool gunHand = h == 1 && VrWeaponDrawn::weaponOut();
      // 03/12 f (the 9e16 MARK #1: the right hand pinned 19 cm from its controller, the arm stretched): only within 15 cm (let go past 20)
      bool barHand = h == 0 && bikeGun && g_bikeLeftBarCm > 0.0f;
      float onWithin = barHand ? g_bikeLeftBarCm * 0.01f * U : 0.15f * U;
      float offPast = barHand ? (g_bikeLeftBarCm + 5.0f) * 0.01f * U : 0.20f * U;
      g_gripPinned[h] = !gunHand && (was ? d < offPast : d < onWithin);

      if (was != g_gripPinned[h])
        Logger::info(str::format("VR: Drivables hands: the ", h ? "right" : "left", " hand ", g_gripPinned[h] ? "ON" : "off", " its grip ", g_gripName[h], " (",
          d / U * 100.0f, " cm from it)", barHand ? str::format(" [a bike with a weapon out: the left hand kept on the bar within ", g_bikeLeftBarCm,
          " cm, d3d9.vrDrivablesBikeLeftBarCm]") : std::string()));
    }

    if ((g_gripPinned[0] || g_gripPinned[1]) && now - g_gripSaidAt > 5.0f) {
      g_gripSaidAt = now;
      Logger::info(str::format("VR: Drivables hands: the controllers from their grips: L ", g_gripDist[0] / U * 100.0f, " cm", g_gripPinned[0] ? " (on)" : "",
        ", R ", g_gripDist[1] / U * 100.0f, " cm", g_gripPinned[1] ? " (on)" : ""));
    }
  }


  bool vrDrivablesHandPin(uint32_t hand, VrVector3& at) {
    // 04/12 i: boarding / leaving, a hand out of the body's reach (transitionHands)
    if (hand <= 1 && g_transPinned[hand]) {
      at = g_transPinAt[hand];
      return true;
    }

    if (hand > 1 || !g_gripPinned[hand] || !g_gripNode[hand] || g_kind == 0 || !VrGameMemory::readable(g_gripNode[hand] + VrGame::ObjectWorldTranslation, 12))
      return false;

    at = rd<VrVector3>(g_gripNode[hand], VrGame::ObjectWorldTranslation);
    return true;
  }


  // 03/12 a (user: "getting out or jumping out the body gets messed up"; the 5b9a log after each 'LEFT the ride': 'Body: the eyes 0.4-1.9 m
  // above its head (swimming?): raised to them', 'Body neck: ... drop -150 cm ... LOCKED'): the eyes go back to the game's camera at once
  // while the mod's exit clip still carries the character's skeleton from the seat to the door; our body is not drawn until its head is
  // within 50 cm of the eyes for 0.2 s (at most 2.5 s; d3d9.vrDrivablesExitHold)
  bool vrDrivablesBodyHold(const VrVector3& eyes, float dt) {
    // 03/12 d: a ride without a cockpit (a tank): our body is not drawn in it
    if (g_on && g_kind != 0 && g_noCockpit)
      return true;

    // 06/12: a mount's boarding with the eyes held, and their 0.4 s placement (d3d9.vrDrivablesMountHoldView)
    if (g_on && g_kind == 4 && g_moState != 0)
      return true;

    if (!g_on || !g_exitHoldOn || g_kind != 0) {
      g_exitHolding = false;
      return false;
    }

    float now = clockNow();
    float since = now - g_leftAt;

    // 04/12 b: the character down after leaving (vrDrivablesExitGlide's fall view): held back, the first-person arms too, until it stands
    // (d3d9.vrDrivablesFallView; at most the view's 12 s)
    if (g_fallViewOn && g_fallState != 0 && since >= 0.0f && since < 12.5f) {
      if (!g_exitHolding)
        Logger::info(str::format("VR: Drivables exit: the body held back while the character is down (", since, " s after leaving; d3d9.vrDrivablesFallView)"));

      g_exitHolding = true;
      g_exitFrom = g_leftAt;
      g_exitCloseFor = 0.0f;
      return true;
    }

    if (since > 2.5f || since < 0.0f) {
      if (g_exitHolding)
        Logger::info(str::format("VR: Drivables exit: the body shown again after ", since, " s (the time limit)"));

      g_exitHolding = false;
      return false;
    }

    if (!g_exitHolding && g_exitFrom != g_leftAt) {
      g_exitFrom = g_leftAt;
      g_exitHolding = true;
      g_exitCloseFor = 0.0f;
    }

    if (!g_exitHolding)
      return false;

    VrVector3 head;
    float d = headWorld(head) ? vrLength(head - eyes) : 1e9f;
    g_exitCloseFor = d < 0.50f * U ? g_exitCloseFor + dt : 0.0f;

    if (g_exitCloseFor >= 0.2f) {
      g_exitHolding = false;
      Logger::info(str::format("VR: Drivables exit: the body shown again after ", since, " s (its head ", d / U * 100.0f, " cm from the eyes)"));
      return false;
    }

    return true;
  }


  void vrDrivablesConfigureG(bool cameraNode, bool eyeGlide) {
    g_camNodeOn = cameraNode;
    g_glideOn = eyeGlide;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesCameraNode ", cameraNode ? "on" : "off", ", EyeGlide ", eyeGlide ? "on" : "off"));
  }


  // 03/12 b (code review: a save loaded while riding, the mod puts you straight back in the seat): everything per ride forgotten at a
  // load or the main menu, read again from DrvState after it (the third-person refusal, the right stick, the keys, the grips, the holds)
  void vrDrivablesLoading() {
    if (g_kind != 0 || g_exitHolding || g_gripPinned[0] || g_gripPinned[1])
      Logger::info(str::format("VR: Drivables: a load / the main menu while riding (kind ", g_kind, "): the ride's state forgotten, read again after it"));

    g_kind = 0;
    g_ref = 0;
    g_refId = 0;
    g_third = false;
    g_exitHolding = false;
    g_gripPinned[0] = g_gripPinned[1] = false;
    g_gripRoot = 0;
    g_gripSearched = false;
    g_lastSeatEyeHave = false;
    g_lastFootEyeHave = false;
    g_leftAt = -100.0f;
    // 04/12 h: the fall view too (it outlived a death's reload in the 2045 log)
    g_fallState = 0;
    g_deadState = 0;      // 04/12 l: the death view too
    g_deadLastT = -1.0f;
    g_fallDownFor = 0.0f;
    g_fallPrevCamHave = false;
    resetSeat();
  }


  // 03/12 b (the get-out snap): just out of a ride, the eyes glided from the last seat eyes to the game's camera over 0.5 s
  void vrDrivablesExitGlide(VrGameCameraPose& pose) {
    // 04/12 b (user: "when JUMPING out of a car the camera is not correct while FALLING, and when GETTING UP my body bugs"; the 88c8 log, out of
    // the Drivables buggy with A at 13.8 m/s: the game's camera stayed 168-172 cm over the player's feet, which never moved (37435 24545 3 in
    // MARK #2-#6), while his skeleton lay on the ground ('the eyes 1.4753 m above its head (swimming?)' 2.9 s after leaving), the game's
    // temporary third person asked (+64D = 1 in MARK #2-#6, refused by our first person) for about 6 s; the exit hold let the body go at its
    // 2.5 s limit (the head never came near) and the lying body was then raised INTO the view (MARK #5: its pelvis 9 cm over the eyes, the
    // head 41 cm behind them; #6 the root 65 cm under them) until 'back where the game stands it' at about 6 s): while the character is down
    // (the game's knock state not 0, or its head 80+ cm under the game's camera for 0.4 s; the horse's dismount in the same log dipped it 97 cm
    // for a moment only: 'swimming?' and 'back' 4 lines apart) in the 12 s after leaving a ride, the eyes follow
    // its head's PLACE (eased over 0.15 s: no jitter of the ragdoll; never its turn: a tumbling head would spin the view), the body and the
    // first-person arms held back; once it stands again (knock 0 and the head within 60 cm (04/12 h; was 30) of the camera for 0.3 s) the eyes ease
    // back onto the game's camera over 0.5 s and the body comes back standing (d3d9.vrDrivablesFallView)
    // 04/12 l: dead (the life state 1 dying / 2 dead), on foot or out of a ride: the view held 0.1 s while it fades out, then fixed in the
    // world d3d9.vrDeathCamBackM behind the corpse (along the view's heading at death) and d3d9.vrDeathCamOverM over its feet, looking at it
    // (level: only the real head turns and moves the view); the corpse's place followed critically damped over d3d9.vrDeathCamDriftS (its
    // head across, its feet's height; a pop over 50 cm in a frame ignored), never the ragdoll's jolts; until alive again or a load (a jump
    // over 25 m ends it at once) (d3d9.vrDeathCamCalm)
    if (g_deathCalmOn) {
      float now = clockNow();

      if (vrPlayerDeadNow()) {
        float dt = g_deadLastT >= 0.0f ? std::clamp(now - g_deadLastT, 0.0f, 0.1f) : 0.0f;
        g_deadLastT = now;
        VrVector3 head;
        bool haveHead = headWorld(head);
        uintptr_t pc = player();
        VrVector3 feet = pc && VrGameMemory::readable(pc + VrGame::RefLocation, 12) ? rd<VrVector3>(pc, VrGame::RefLocation) : pose.position;
        VrVector3 raw = haveHead ? VrVector3 { head.x, head.y, feet.z } : feet;

        if (g_deadState == 0) {
          g_deadState = 1;
          g_deadAt = now;
          g_deadLogAt = now;
          g_deadEpisodes++;
          g_deadHold = pose;

          if (g_fallState == 1)
            g_deadHold.position = g_fallEye;   // the fall view's eyes, if it was on

          VrVector3 f = { pose.forward.x, pose.forward.y, 0.0f };
          float fl = vrLength(f);
          g_deadFwd = fl > 1e-3f ? f * (1.0f / fl) : VrVector3 { 1.0f, 0.0f, 0.0f };
          g_deadAnchor = raw;
          g_deadAnchorVel = VrVector3 { };
          g_deadRawPrev = raw;
          g_deadLow = raw;   // 06/12 (d3d9.vrDeathCamFollow)
          g_deadLowVel = g_deadFollowVel = VrVector3 { };
          g_deadReAt = now;
          g_deadBlinkT = -1.0f;
          g_deadSlowFor = g_deadHiddenFor = 0.0f;
          g_deadFrac = 1.0f;
          g_deadReCount = 0;
          g_deadViewHave = false;
          g_deadInRide = g_kind != 0 || vrOwnCarSeated() || vrOwnTankBodyHiddenNow() || vrAircraftPiloting();
          g_deadRejectRun = 0;
          g_deadRejected = 0;
          g_jitView.reset();
          g_jitHead.reset();
          bool wasFall = g_fallState == 1;
          g_fallState = 0;
          g_fallDownFor = 0.0f;
          g_lastSeatEyeHave = false;
          Logger::info(str::format("VR: Death view: the player is dead (", g_kind != 0 ? "in a ride" : wasFall ? "down after a ride" : "on foot",
            "): the view held 0.1 s and faded (", vrFsrActive() ? "FSR's blink" : "no fade: FSR off", "), then fixed ", g_deathBackM, " m behind the corpse and ",
            g_deathOverM, " m over its feet, level, the corpse followed over ", g_deathDriftS, " s; the game's camera was ", vrLength(pose.position - raw) / U * 100.0f,
            " cm from the corpse (d3d9.vrDeathCamCalm)"));
        }

        if (vrLength(raw - (g_deathFollowOn ? g_deadRawPrev : g_deadAnchor)) > 25.0f * U) {
          Logger::info(str::format("VR: Death view: the corpse's place jumped ", vrLength(raw - (g_deathFollowOn ? g_deadRawPrev : g_deadAnchor)) / U,
            " m (a load or a teleport): the view ended at once"));
          g_deadState = 0;
          g_deadLastT = -1.0f;
          return;
        }

        if (!g_deathFollowOn) {
          if (vrLength(raw - g_deadRawPrev) > 0.50f * U && g_deadRejectRun < 3) {
            g_deadRejectRun++;
            g_deadRejected++;
            raw = g_deadRawPrev;
          } else {
            g_deadRejectRun = 0;
            g_deadRawPrev = raw;
          }

          smoothDamp(g_deadAnchor, g_deadAnchorVel, raw, g_deathDriftS, dt);
        } else {
          // 06/12: a pop judged against the body's own motion (a falling body is not a pop), at most 3 frames
          VrVector3 predicted = g_deadRawPrev + g_deadLowVel * dt;

          if (dt > 0.0f && vrLength(raw - predicted) > 0.50f * U && g_deadRejectRun < 3) {
            g_deadRejectRun++;
            g_deadRejected++;
            raw = predicted;
          } else {
            g_deadRejectRun = 0;
          }

          g_deadRawPrev = raw;

          if (dt > 0.0f) {
            VrVector3 before = g_deadLow;
            g_deadLow = g_deadLow + (raw - g_deadLow) * (1.0f - std::exp(-dt / 0.4f));
            g_deadLowVel = g_deadLowVel + ((g_deadLow - before) * (1.0f / dt) - g_deadLowVel) * (1.0f - std::exp(-dt / 0.3f));

            // the anchor toward the low-passed body: about 1 s for the gap, at most 1.2 m/s, eased at 2 m/s2
            // 06/12 b: the low-pass's lag taken out (d3d9.vrDeathCamLead)
            VrVector3 lowLead = g_deathLeadOn ? g_deadLow + g_deadLowVel * 0.4f : g_deadLow;
            VrVector3 gap = lowLead - g_deadAnchor;
            VrVector3 wantV = gap * 1.0f;
            float wl = vrLength(wantV);

            float capMs = g_deathFollowFast ? std::clamp(vrLength(g_deadLowVel) / U + 0.5f, 1.2f, g_deathLeadOn ? 20.0f : 12.0f) : 1.2f;
            g_deadCapNow = capMs;

            if (g_deathFollowFast && vrLength(g_deadLowVel) > 1e-3f) {
              // 06/12: the body's own motion plus the gap's pull (the gap's part kept slow)
              VrVector3 pull = gap * 1.0f;
              float pl = vrLength(pull);

              if (pl > 1.2f * U)
                pull = pull * (1.2f * U / pl);

              wantV = g_deadLowVel + pull;
              wl = vrLength(wantV);
            }

            if (wl > capMs * U)
              wantV = wantV * (capMs * U / wl);

            VrVector3 dv = wantV - g_deadFollowVel;
            float dl = vrLength(dv), dmax = (g_deathFollowFast ? 5.0f : 2.0f) * U * dt;

            if (dl > dmax)
              dv = dv * (dmax / dl);

            g_deadFollowVel = g_deadFollowVel + dv;

            if (g_deadBlinkT < 0.0f || g_deadJumped)
              g_deadAnchor = g_deadAnchor + g_deadFollowVel * dt;
          }

          float bodySpeed = vrLength(g_deadLowVel) / U;
          float gapM = vrLength((g_deathLeadOn ? g_deadLow + g_deadLowVel * 0.4f : g_deadLow) - g_deadAnchor) / U;
          g_deadSlowFor = bodySpeed < 2.0f ? g_deadSlowFor + dt : 0.0f;

          // out of sight: the last view's place to a point 0.5 m over the body (the ray's last 5 % left out: the body itself)
          if (g_deadViewHave) {
            float frac = 1.0f;
            VrVector3 target = g_deadLow + VrVector3 { 0.0f, 0.0f, 0.5f * U };
            bool blocked = vrOwnCarCameraRay(g_deadViewPos, target, frac) && frac < 0.95f
                        && !vrDrivablesOwnHull(g_deadViewPos + (target - g_deadViewPos) * frac);
            g_deadHiddenFor = blocked ? g_deadHiddenFor + dt : 0.0f;
          }

          bool tooFar = gapM > 4.0f, hidden = g_deadHiddenFor > 0.6f;

          if (g_deadState == 2 && g_deadBlinkT < 0.0f && (tooFar || hidden) && now - g_deadReAt >= 1.0f
              && (g_deadSlowFor >= 0.3f || now - g_deadReAt >= 2.5f)) {
            g_deadBlinkT = 0.0f;
            g_deadJumped = false;
            g_deadReWhy = tooFar ? "the body over 4 m from the view's place" : "the body out of sight 0.6 s";
          }
        }

        g_jitHead.add(haveHead ? head : raw, U);
        float t = now - g_deadAt;

        if (t < 0.1f) {
          pose = g_deadHold;
          vrFsrSetBlink(t / 0.1f);
        } else {
          bool cutNow = false;

          if (g_deadState == 1) {
            g_deadState = 2;
            cutNow = true;
            Logger::info(str::format("VR: Death view: the calm view on (", t, " s after death)", g_deathFollowOn && g_deadInRide
              ? "; died in a vehicle / aircraft: the view kept at least 4 m behind and 2.5 m over" : ""));
          }

          pose.forward  = g_deadFwd;
          pose.up       = VrVector3 { 0.0f, 0.0f, 1.0f };
          pose.right    = VrVector3 { g_deadFwd.y, -g_deadFwd.x, 0.0f };

          if (!g_deathFollowOn) {
            pose.position = g_deadAnchor - g_deadFwd * (g_deathBackM * U) + VrVector3 { 0.0f, 0.0f, g_deathOverM * U };

            if (t < 0.3f)
              vrFsrSetBlink(1.0f - (t - 0.1f) / 0.2f);
          } else {
            // 06/12: the re-anchor behind a blink (0.15 s out, the jump, 0.25 s in)
            if (g_deadBlinkT >= 0.0f) {
              g_deadBlinkT += std::clamp(dt, 0.0f, 0.1f);

              if (!g_deadJumped && g_deadBlinkT >= 0.15f) {
                VrVector3 onto = g_deathLeadOn ? g_deadLow + g_deadLowVel * 0.4f : g_deadLow;
                float moved = vrLength(onto - g_deadAnchor) / U;
                g_deadAnchor = onto;
                g_deadFollowVel = g_deathLeadOn ? g_deadLowVel : VrVector3 { };   // 06/12 b: moving on with the body
                g_deadJumped = true;
                g_deadReAt = now;
                g_deadReCount++;
                g_deadHiddenFor = 0.0f;
                g_deadFrac = 1.0f;
                cutNow = true;
                Logger::info(str::format("VR: Death view: RE-ANCHORED behind a blink (", g_deadReWhy, "): the view's place moved ", moved, " m onto the body, which moves ",
                  vrLength(g_deadLowVel) / U, " m/s; ", t, " s dead, re-anchor ", g_deadReCount, " (d3d9.vrDeathCamFollow)"));
              }

              vrFsrSetBlink(g_deadBlinkT < 0.15f ? g_deadBlinkT / 0.15f : std::max(0.0f, 1.0f - (g_deadBlinkT - 0.15f) / 0.25f));

              if (g_deadBlinkT >= 0.4f)
                g_deadBlinkT = -1.0f;
            } else if (t < 0.3f) {
              vrFsrSetBlink(1.0f - (t - 0.1f) / 0.2f);
            }

            // the view behind and over the anchor, pulled in off walls (in fast, out over 0.5 s); in a vehicle farther
            float back = g_deadInRide ? std::max(g_deathBackM, 4.0f) : g_deathBackM;
            float over = g_deadInRide ? std::max(g_deathOverM, 2.5f) : g_deathOverM;
            VrVector3 from = g_deadAnchor + VrVector3 { 0.0f, 0.0f, 0.6f * U };
            VrVector3 want = g_deadAnchor - g_deadFwd * (back * U) + VrVector3 { 0.0f, 0.0f, over * U };
            float frac = 1.0f, len = vrLength(want - from);
            bool hit = vrOwnCarCameraRay(from, want, frac) && !vrDrivablesOwnHull(from + (want - from) * frac);
            float target = hit && len > 1e-3f ? std::max(0.0f, frac - 0.3f * U / len) : 1.0f;
            g_deadFrac = target < g_deadFrac || cutNow ? target : g_deadFrac + (target - g_deadFrac) * (1.0f - std::exp(-dt / 0.5f));
            pose.position = from + (want - from) * g_deadFrac;
            g_deadViewPos = pose.position;
            g_deadViewHave = true;
          }

          // 06/12: the jitter measured after the cut (the cut onto the calm view and each re-anchor are left out)
          if (cutNow) {
            g_jitView.reset();
            g_jitView.add(pose.position, U);
            g_jitView.reset();
          }
        }

        g_jitView.add(pose.position, U);

        if (now - g_deadLogAt >= 1.0f) {
          g_deadLogAt = now;
          Logger::info(str::format("VR: Death view: ", t, " s dead: the view's jitter ", g_jitView.rms(), " cm a frame rms (peak ", g_jitView.peak,
            "), the corpse's head ", g_jitHead.rms(), " (peak ", g_jitHead.peak, "); the corpse ", vrLength(raw - g_deadAnchor) / U * 100.0f,
            " cm from the followed place, ", g_deadRejected, " pops ignored",
            g_deathFollowOn ? str::format(" | follow: the body low-passed ", vrLength(g_deadLow - g_deadAnchor) / U, " m from the view's place, moving ", vrLength(g_deadLowVel) / U,
              " m/s; the place moving ", vrLength(g_deadFollowVel) / U, " m/s (at most ", g_deadCapNow, g_deathLeadOn ? ", the body led 0.4 s" : "", "); the view ", vrLength(g_deadViewPos - g_deadLow) / U,
              " m from the body, pulled in to ", g_deadFrac * 100.0f, " % (walls); out of sight ", g_deadHiddenFor, " s; re-anchors ", g_deadReCount,
              g_deadInRide ? "; died in a vehicle" : "", " (d3d9.vrDeathCamFollow)") : std::string()));
          g_jitView.window();
          g_jitHead.window();
        }

        return;
      }

      if (g_deadState != 0) {
        Logger::info(str::format("VR: Death view: ended after ", now - g_deadAt, " s (alive again): the eyes on the game's camera (cut)"));
        g_deadState = 0;
        g_deadLastT = -1.0f;
      }
    }

    // 04/12 h: the camera jump measured only between calls out of a ride (a ride's chase camera is not compared with the one on foot)
    if (!g_on || g_kind != 0)
      g_fallPrevCamHave = false;

    if (g_on && g_fallViewOn && g_kind == 0) {
      float now = clockNow();
      float dt = g_fallLastT >= 0.0f ? std::clamp(now - g_fallLastT, 0.0f, 0.1f) : 0.0f;
      g_fallLastT = now;
      float since = now - g_leftAt;
      VrVector3 head;
      bool have = since >= 0.0f && since < 12.0f && headWorld(head);
      VrVector3 target = have ? head + VrVector3 { 0.0f, 0.0f, g_eyeOverHead * 0.01f * U } : pose.position;
      float gap = have ? vrLength(target - pose.position) : 0.0f;
      float drop = have ? (pose.position.z - target.z) / U : 0.0f;
      int knock = have ? knockStateNow() : -1;
      have = have && gap < 6.0f * U;

      // 04/12 h (the 2045 log: the player died riding (L19408), the fall view on his corpse's head, the game reloaded (L19537 'loading', L19551
      // 'in game'), then 'the eyes 20305.4 cm from the head's eye point' (L19554) and 'Culling: ... 202.829 m from the game's camera': the
      // view still eased from the corpse's old place 203 m away, because vrDrivablesLoading never runs at a death's reload (no 'Drivables: a
      // load' line though the body was held back; the renderer's load block is not reached while loading, as vr_own_car.cpp found on 30/11)):
      // the game's camera jumping 25 m in one call, or the eyes 6 m from the head they follow, is a load or a teleport: the fall view, the
      // seat's glide and the exit hold end AT ONCE (no easing), as a load does
      {
        float camJump = g_fallPrevCamHave && now - g_fallPrevCamAt < 0.2f ? vrLength(pose.position - g_fallPrevCam) : 0.0f;
        bool lost = g_fallState == 1 && have && vrLength(target - g_fallEye) > 6.0f * U;
        g_fallPrevCam = pose.position;
        g_fallPrevCamHave = true;
        g_fallPrevCamAt = now;

        if ((camJump > 25.0f * U || lost) && (g_fallState != 0 || g_lastSeatEyeHave || since < 12.5f)) {
          Logger::info(str::format("VR: Drivables fall view: a load or a teleport ", since, " s after leaving (the game's camera moved ", camJump / U,
            " m in one frame, the eyes ", vrLength(target - g_fallEye) / U, " m from the head's eye point, fall view state ", g_fallState,
            "): the fall view, the seat's glide and the exit hold ended at once, the eyes on the game's camera"));
          g_fallState = 0;
          g_fallDownFor = 0.0f;
          g_lastSeatEyeHave = false;
          g_leftAt = -100.0f;
          return;
        }
      }

      if (g_fallState == 0) {
        g_fallDownFor = have && drop > 0.80f ? g_fallDownFor + dt : 0.0f;

        if (have && ((knock > 0 && gap > 0.30f * U) || g_fallDownFor >= 0.4f)) {
          g_fallState = 1;
          g_fallStartAt = now;
          g_fallUpFor = 0.0f;
          g_fallMostDrop = drop;
          g_fallKnockMost = knock;
          g_fallEpisodes++;
          // from where the eyes are now (the seat's glide, if still running)
          float t = (now - g_leftAt) / 0.5f;
          g_fallEye = g_lastSeatEyeHave && t >= 0.0f && t < 1.0f ? g_lastSeatEye + (pose.position - g_lastSeatEye) * (t * t * (3.0f - 2.0f * t)) : pose.position;
          g_lastSeatEyeHave = false;
          g_fallLogAt = now;
          g_fallStartGap = vrLength(target - g_fallEye);
          g_fallGapMin = 1e9f;
          g_fallGapMax = 0.0f;
          g_fallLagMost = 0.0f;
          g_fallLagClamped = 0;
          g_fallEyeVel = VrVector3 { };   // 04/12 l
          g_fallRawHave = false;
          g_fallRejectRun = 0;
          g_fallRejected = 0;
          g_fallSoftCapped = 0;
          g_jitView.reset();
          g_jitHead.reset();
          Logger::info(str::format("VR: Drivables fall view: the character is DOWN ", since, " s after leaving (knock state ", knock, ", its head ", drop * 100.0f,
            " cm under the game's camera, ", gap / U * 100.0f, " cm from it): the eyes follow its head's place, the body held back (d3d9.vrDrivablesFallView)"));
        }
      }

      if (g_fallState == 1) {
        if (!have) {
          g_fallState = 2;
          g_fallEndAt = now;
          Logger::info(str::format("VR: Drivables fall view: ended after ", now - g_fallStartAt, " s (", since >= 12.0f ? "12 s after leaving" : "the head not readable or over 6 m away",
            "): the eyes eased back onto the game's camera"));
        } else {
          if (g_fallSmoothOn) {
            // 04/12 l (d3d9.vrFallViewSmooth): the head's eye point followed critically damped over d3d9.vrFallViewSmoothS; a ragdoll's pop (over
            // 30 cm off the point its recent velocity predicts, in one frame) taken as that prediction, 3 frames at most in a row; past 60 cm
            // behind it the excess pulled in smoothly (a 0.05 s exponential), never snapped
            VrVector3 raw = target;

            if (g_fallRawHave) {
              VrVector3 pred = g_fallRawPrev + g_fallRawVel * dt;

              if (vrLength(raw - pred) > 0.30f * U && g_fallRejectRun < 3) {
                raw = pred;
                g_fallRejectRun++;
                g_fallRejected++;
              } else {
                g_fallRejectRun = 0;
              }

              if (dt > 1e-4f)
                g_fallRawVel = g_fallRawVel + ((raw - g_fallRawPrev) * (1.0f / dt) - g_fallRawVel) * std::min(1.0f, dt / 0.1f);
            }

            g_fallRawPrev = raw;
            g_fallRawHave = true;
            smoothDamp(g_fallEye, g_fallEyeVel, raw, g_fallSmoothS, dt);
            float l = vrLength(g_fallEye - raw);
            g_fallLagMost = std::max(g_fallLagMost, l);
            const float cap = 0.60f * U;

            if (l > cap) {
              float keep = std::exp(-dt / 0.05f);
              g_fallEye = raw + (g_fallEye - raw) * ((cap + (l - cap) * keep) / l);
              g_fallSoftCapped++;
            }

            g_jitView.add(g_fallEye, U);
            g_jitHead.add(target, U);
          } else {
            g_fallEye = g_fallEye + (target - g_fallEye) * std::min(1.0f, dt / 0.15f);

            // 04/12 h (the 2045 log: the eyes 136-141 cm from the head's eye point 0.5-1 s after the motorcycle threw him (L18161, L18178), 61-82 cm
            // behind his sliding corpse for 3 s after the death at 21 m/s (L24261-L24329), 57-142 cm while getting up (L20683-L20705): the 0.15 s
            // easing trails a head moving at v by v x 0.15 s (11 m/s: 1.6 m), the eyes in the ground or in the air behind it): the easing kept
            // for the ragdoll's jitter, but never more than 15 cm behind the head (from the start's gap down to 15 cm over the first 0.3 s)
            {
              float maxLag = 0.15f * U + g_fallStartGap * std::max(0.0f, 1.0f - (now - g_fallStartAt) / 0.3f);
              VrVector3 lag = g_fallEye - target;
              float l = vrLength(lag);
              g_fallLagMost = std::max(g_fallLagMost, l);

              if (l > maxLag && l > 1e-4f) {
                g_fallEye = target + lag * (maxLag / l);
                g_fallLagClamped++;
              }
            }

          }

          g_fallMostDrop = std::max(g_fallMostDrop, drop);
          g_fallKnockMost = std::max(g_fallKnockMost, knock);
          g_fallGapMin = std::min(g_fallGapMin, gap);
          g_fallGapMax = std::max(g_fallGapMax, gap);
          // 04/12 h (the 2045 log: after the motorcycle's crash (L18126) knock state 0 from 5.09 s (L18250) to the 12 s limit (L18328) with its
          // head only 2-35 cm under the game's camera but 17-62 cm from it, so 'STANDING' never came, the eyes rode the standing head's animation
          // and the body stayed hidden 12.5 s (L18330); a normal exit's standing head is 30-43 cm from the eyes (L11676 38, L14910 29.6, L17379 33,
          // L18815 36, L21567 43, L22580 38)): standing = knock 0 and the head's eye point within 60 cm of the game's camera for 0.3 s
          g_fallUpFor = knock <= 0 && gap < 0.60f * U ? g_fallUpFor + dt : 0.0f;

          if (now - g_fallLogAt >= 0.5f) {
            g_fallLogAt = now;
            Logger::info(str::format("VR: Drivables fall view: ", now - g_fallStartAt, " s down: knock state ", knock, ", its head ", drop * 100.0f, " cm under the game's camera (",
              gap / U * 100.0f, " cm from it; in the last 0.5 s ", g_fallGapMin / U * 100.0f, " to ", g_fallGapMax / U * 100.0f, " cm), the eyes ",
              vrLength(g_fallEye - target) / U * 100.0f, " cm from the head's eye point (the easing's most ", g_fallLagMost / U * 100.0f, " cm, ",
              g_fallSmoothOn ? str::format("smooth ", g_fallSmoothS, " s: the view's jitter ", g_jitView.rms(), " cm a frame rms (peak ", g_jitView.peak,
                "), the head's ", g_jitHead.rms(), " (peak ", g_jitHead.peak, "), ", g_fallRejected, " pops taken as predicted, the soft cap in ", g_fallSoftCapped,
                " frames)") : str::format("held to 15 cm in ", g_fallLagClamped, " frames)")));
            g_jitView.window();
            g_jitHead.window();
            g_fallRejected = 0;
            g_fallSoftCapped = 0;
            g_fallGapMin = 1e9f;
            g_fallGapMax = 0.0f;
            g_fallLagMost = 0.0f;
            g_fallLagClamped = 0;
          }

          if (g_fallUpFor >= 0.3f) {
            g_fallState = 2;
            g_fallEndAt = now;
            Logger::info(str::format("VR: Drivables fall view: STANDING again after ", now - g_fallStartAt, " s down (the head ", gap / U * 100.0f,
              " cm from the game's camera, knock state ", knock, "; the most: ", g_fallMostDrop * 100.0f, " cm under it, knock ", g_fallKnockMost,
              "): the eyes eased back onto the game's camera over 0.5 s, the body shown"));
          } else {
            pose.position = g_fallEye;
            return;
          }
        }
      }

      if (g_fallState == 2) {
        float t = (now - g_fallEndAt) / 0.5f;

        if (t >= 1.0f || t < 0.0f) {
          g_fallState = 0;
          g_fallDownFor = 0.0f;
        } else {
          pose.position = g_fallEye + (pose.position - g_fallEye) * (t * t * (3.0f - 2.0f * t));
          return;
        }
      }
    }

    if (!g_on || !g_glideOn || g_kind != 0 || !g_lastSeatEyeHave)
      return;

    float t = (clockNow() - g_leftAt) / 0.5f;

    if (t < 0.0f || t >= 1.0f || vrLength(pose.position - g_lastSeatEye) > 6.0f * U) {
      if (t >= 1.0f)
        g_lastSeatEyeHave = false;

      return;
    }

    float s = t * t * (3.0f - 2.0f * t);
    pose.position = g_lastSeatEye + (pose.position - g_lastSeatEye) * s;
  }


  bool vrDrivablesRightTriggerToGame() {
    return g_on && g_triggersOn && g_kind != 0 && g_rtToGame;
  }


  bool vrDrivablesLeftTriggerToGame() {
    return g_on && g_triggersOn && g_kind != 0 && g_ltToGame;
  }


  void vrDrivablesConfigureH(bool triggers) {
    g_triggersOn = triggers;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesTriggers ", triggers ? "on" : "off", " (in a ride the right trigger is the throttle (the game's RT), the left one the",
      " brake / reverse (the game's LT); the boost on the right stick's click; the handbrake on B in cars)"));
  }


  void vrDrivablesConfigureI(bool noCockpitThird, bool turretStick) {
    g_noCockpitOn = noCockpitThird;
    g_turretOn = turretStick;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesNoCockpitThird ", noCockpitThird ? "on" : "off", " (tanks / tracked: our third person, no body), TurretStick ",
      turretStick ? "on" : "off", " (a turret ride: the right stick to the game, the right grip fires)"));
  }


  void vrDrivablesConfigureK(bool airPad, bool chaseFromSeat) {
    g_airPadOn = airPad;
    g_chaseSeatOn = chaseFromSeat;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesAirPad ", airPad ? "on" : "off", " (in an aircraft our buttons on the mod's own pad layout: a plane's"
      " RT / LT throttle, LB / RB rudder, X guns; a VTOL's RB climb / LB descend, RT gun; the balloon's RB burner / LB vent; B the payload (Y)), d3d9.vrDrivablesChaseFromSeat ", chaseFromSeat ? "on" : "off"));
  }


  // 03/12 h (PROVED in the 8aa3 log: each 'Drivables view: the switch to third person refused' came in the same 0.5 s as a 'Drivables input'
  // line with the pad's Back (0x20): 4661/4660, 4968/4969, 5081/5082, 5091/5092, 6794/6795, 6814/6815; the mod's help: 'on every ride, tap
  // Back to change camera, hold Back 0.7 s to recover'; FNVVR's Y tap is the game's Wait = the pad's Back): in a ride the pad's Back is
  // never handed to the game (our view is ours; the recover is X + B) (d3d9.vrDrivablesNoPadBack)
  bool vrDrivablesNoTouch(uintptr_t actor) {
    if (!g_on || !actor || !VrGameMemory::readable(actor + VrGame::FormId, 4))
      return false;

    uint32_t id = rd<uint32_t>(actor, VrGame::FormId);
    return (g_kind != 0 && id == g_refId) || (g_kind == 0 && id == g_lastRideId && id != 0 && clockNow() - g_leftAt < 3.0f);
  }


  // 03/12 k (user on the alien craft: "when moving the sticks my BODY leaves the seat"; the 5cee log: the follow moved the body in every frame
  // (180-237 of 180-237), the neck stayed 30 cm behind the eyes (MARK #1-#9: head -30 3 -6) but the pelvis swung 46-48 cm and the root 88-92
  // cm to the side (MARK #2, #9) while the ride's root was level ('the root's Z up 0 deg off vertical' in every summary): the mod banks the
  // drawn ride and its rider by its 'RotControl' node (alien craft, Vertibird, hoverbike NIFs: HoverSeat under RotControl under Base), our eyes
  // stay level on the root): the rider turned back upright about its neck
  bool vrDrivablesRiderBank(VrGameRotation& undo, float& degrees) {
    if (!g_on || !g_airBodyOn || g_kind == 0 || !g_copyOn || !g_seatHave || !rideValid())
      return false;

    uintptr_t root = reference3D(g_ref);

    if (!root)
      return false;

    if (root != g_rcRoot) {
      g_rcRoot = root;
      g_rcNode = vrFindGameObject(root, "RotControl", 20);
      g_rcFresh = true;
      Logger::info(str::format("VR: Drivables pose: '", g_profile ? g_profile->cls : std::string("?"), "' ", g_rcNode ? "has" : "has no",
        " 'RotControl' (the mod's bank of the drawn ride)", !g_rcNode ? ""
          : g_bankAirOnlyOn && g_kind == 1 && !(g_profile && g_profile->route == "hover") ? ": a ground ride, its rider NOT turned back with it (d3d9.vrDrivablesBankAirOnly)"
          : ": its rider kept upright under our level eyes (d3d9.vrDrivablesAirBodyFollow)"));
    }

    if (!g_rcNode || !VrGameMemory::readable(g_rcNode + VrGame::ObjectWorldRotation, 36))
      return false;

    VrGameRotation r, c;
    std::memcpy(r.m, reinterpret_cast<const void*>(root + VrGame::ObjectWorldRotation), sizeof(r.m));
    std::memcpy(c.m, reinterpret_cast<const void*>(g_rcNode + VrGame::ObjectWorldRotation), sizeof(c.m));
    // its turn in the root's frame against the one it had when boarded (parked, no bank: its own base turn taken out), made a world turn back
    VrGameRotation q = vrTranspose(r) * c;

    if (g_rcFresh) {
      g_rcFresh = false;
      g_rcRest = q;
    }

    undo = r * vrTranspose(q * vrTranspose(g_rcRest)) * vrTranspose(r);
    float tr = std::clamp((undo.m[0][0] + undo.m[1][1] + undo.m[2][2] - 1.0f) * 0.5f, -1.0f, 1.0f);
    degrees = std::acos(tr) * 57.2957795f;

    if (!std::isfinite(degrees))
      return false;

    static float saidAt = -100.0f;
    float now = clockNow();

    // 04/12 (user on the skateboard: "my HEAD doesn't stay on the body"; the d6f0 log: 'the mod's bank (RotControl) 102 / 154 deg off the
    // ride's level root' on the skateboard, whose NIF has the deck and wheels under RotControl (its kickflip / manual / spin) but not the rider:
    // at MARK #13 our body's root was 29 cm ABOVE the eyes and 69 cm aside (turned over about the neck) while the mod's own camera on its
    // rider's head stood 118 cm over the feet (upright), and 6 s into the 3rd ride, with RotControl 102-154 deg off, the rider's pelvis stood
    // 57 cm over its feet in the ride's frame): on a ground ride the rider is NOT turned back with it; the hover rides and the aircraft keep it
    // (the 5cee proof) (d3d9.vrDrivablesBankAirOnly)
    if (g_bankAirOnlyOn && g_kind == 1 && !(g_profile && g_profile->route == "hover")) {
      if (degrees > 3.0f && now - g_groundBankSaidAt >= 5.0f) {
        g_groundBankSaidAt = now;
        Logger::info(str::format("VR: Drivables pose: the mod's RotControl ", degrees, " deg off the ride's root on a ground ride ('",
          g_profile ? g_profile->cls : std::string("?"), "'): its rider left as the mod posed it (d3d9.vrDrivablesBankAirOnly)"));
      }

      return false;
    }

    if (degrees > 3.0f && now - saidAt >= 5.0f) {
      saidAt = now;
      Logger::info(str::format("VR: Drivables pose: the mod's bank (RotControl) ", degrees, " deg off the ride's level root: the rider turned back upright about its neck"));
    }

    return degrees > 0.2f;
  }


  void vrDrivablesConfigureN(bool vtolAimStick) {
    g_vtolAimOn = vtolAimStick;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesVtolAimStick ", vtolAimStick ? "on" : "off", " (in the Vertibird and the alien craft the right stick",
      " goes to the game: the mod's crosshair, where its guns aim; the reticle follows it)"));
  }


  void vrDrivablesConfigureO(bool headUnderEyes, bool bankAirOnly, bool bothGripsNoBrake) {
    g_headUnderOn = headUnderEyes;
    g_bankAirOnlyOn = bankAirOnly;
    g_gripsNoBrakeOn = bothGripsNoBrake;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesHeadUnderEyes ", headUnderEyes ? "on" : "off", " (a standing rider (the skateboard, the pogo, the",
      " chariot, the unicycle): the copied body's neck kept under our eyes, the legs bend or straighten with the feet left on the ride), BankAirOnly ",
      bankAirOnly ? "on" : "off", " (the mod's RotControl turned back on the rider only in hover rides and aircraft), BothGripsNoBrake ",
      bothGripsNoBrake ? "on" : "off", " (a bike / skateboard / mount: no handbrake while both grips are held, the MARK's chord)"));
  }


  void vrDrivablesConfigureP(bool fallView, bool mountOnSaddle, float mountBehindCm, bool hoverSeatNode) {
    g_fallViewOn = fallView;
    g_mountSaddleOn = mountOnSaddle;
    g_mountBehindCm = std::clamp(mountBehindCm, -20.0f, 60.0f);
    g_hoverSeatOn = hoverSeatNode;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesFallView ", fallView ? "on" : "off", " (down after leaving a ride: the eyes on the character's head's place,",
      " the body held back until it stands), MountOnSaddle ", mountOnSaddle ? "on" : "off", " (a mount: the body on the mod's rider's place on the saddle, ",
      g_mountBehindCm, " cm back: d3d9.vrDrivablesMountBehindCm), HoverSeatNode ", hoverSeatNode ? "on" : "off", " (a hover ride: the eyes over its HoverSeat, the body",
      " carried without a standing-still sample)"));
  }


  // 04/12 (user on the skateboard: "my HEAD doesn't stay fixed on the body, it goes UP and DOWN, out of it"): a standing rider whose eyes stay
  // on the seat point (not a bike's, which follow the mod's head; not a hover ride / aircraft / mount, whose body is carried whole): vr_body
  // keeps the copied body's neck under our eyes and bends the legs for it (d3d9.vrDrivablesHeadUnderEyes)
  bool vrDrivablesStandingFit() {
    // (our chase view: the mod's own pose, as before)
    if (!g_on || !g_headUnderOn || !g_copyOn || g_kind != 1 || !g_standing || !g_seatHave || (g_thirdOn && g_third) || !rideValid())
      return false;

    if (g_profile && (g_profile->route == "motorcycle" || g_profile->route == "bicycle" || g_profile->route == "hover" || g_profile->route == "horse"))
      return false;

    return true;
  }


  void vrDrivablesConfigureQ(bool skateStable) {
    g_skateStableOn = skateStable;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesSkateStable ", skateStable ? "on" : "off", " (a standing rider: the pelvis and the spine",
      " kept to the stance on the board's heading, the clip's turns clamped; the feet held on the deck in the air, back over 0.2 s on landing)"));
  }


  void vrDrivablesConfigureR(bool thirdModPose) {
    g_thirdModPoseOn = thirdModPose;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesThirdModPose ", thirdModPose ? "on" : "off", " (in our third-person chase of a ride the",
      " mod's rider drawn as the mod poses it: none of our body fitting, its own arms, the head shown)"));
  }


  void vrDrivablesConfigureS(bool skateModArms) {
    g_skateModArmsOn = skateModArms;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesSkateModArms ", skateModArms ? "on" : "off", " (a standing rider in our first person: the mod's",
      " whole rider drawn as it poses it, its own arms and hands, only moved so its head sits under our eyes; our first-person arms hidden)"));
  }


  // 04/12 e (user after 5dc7: "the skateboard is still not good in FIRST person, let's also keep the mod's REAL hand and arm"; the 5dc7 log,
  // first person: MARK #5 / #6 / #12-#15 the drawn head only 10-35 cm over the pelvis (#6, #15 under it; in the third person, the mod's own
  // pose, 62-63 cm: MARK #10 / #11), the root 58 cm aside at #15, 'the legs short of it' in 38-261 of 241-267 frames of the 'stand fit' lines
  // and the head 18-42 cm under the eyes on average there: our leg / torso re-solve keeps breaking the mod's coherent pose): a standing rider
  // in our first person keeps the mod's whole pose, arms and hands too, moved whole so its head sits under our eyes (vr_body); said at each
  // switch (d3d9.vrDrivablesSkateModArms)
  bool vrDrivablesSkateModArms() {
    bool riding = g_on && g_kind != 0 && g_copyOn && g_seatHave;
    bool on = riding && g_skateModArmsOn && vrDrivablesStandingFit();

    if (riding && int(on) != g_skateArmsSaid) {
      // 04/12 g (the 1919 log L17329: said on the motorcycle, which never was a standing ride): the 'no longer' only after it was on
      bool was = g_skateArmsSaid == 1;
      g_skateArmsSaid = int(on);

      if (on || was)
        Logger::info(on ? "VR: Drivables body: first person on a standing ride: the MOD's whole rider (its arms and hands too) moved under our eyes, our arms hidden (d3d9.vrDrivablesSkateModArms)"
                        : "VR: Drivables body: the skateboard's whole mod rider no longer used in the first person (d3d9.vrDrivablesSkateModArms)");
    } else if (!riding) {
      g_skateArmsSaid = -1;
    }

    return on;
  }


  void vrDrivablesConfigureT(bool bikeModRider, float bikeLeftBarCm, bool bikeFireLmb) {
    g_bikeRiderOn = bikeModRider;
    g_bikeLeftBarCm = std::clamp(bikeLeftBarCm, 0.0f, 200.0f);
    g_bikeFireLmbOn = bikeFireLmb;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesBikeModRider ", bikeModRider ? "on" : "off", " (a motorcycle / bicycle in our first person: the mod's",
      " whole rider, its hands on the handlebar, moved so its head sits under our eyes, our first-person arms hidden; a weapon out shows our arms",
      " again: the right one with the weapon at its controller, the left one kept on its grip), d3d9.vrDrivablesBikeLeftBarCm ", g_bikeLeftBarCm,
      " (with a weapon out the left hand stays on the bar while its controller is within this; 0 = the usual 15 cm), d3d9.vrDrivablesBikeFireLmb ",
      bikeFireLmb ? "on" : "off", " (with a weapon out on a bike the right trigger also holds the mod's {Fire}, the left mouse button: its own drive-by shot)"));
  }


  // 04/12 j (user: "I want to SHOOT while riding motorcycles, and cars")
  void vrDrivablesWheelPickedWeapon(const std::string& name) {
    if (!g_on || !g_wheelDrawOn || g_kind == 0)
      return;

    g_wheelPicked = true;
    g_wheelPickAt = -1.0f;
    g_wheelPickName = name;
  }


  bool vrDrivablesWheelChordRefused(int hand) {
    if (!g_on || g_kind == 0 || !g_triggersOn || g_wheelStopMs <= 0.0f || g_measuredSpeed <= g_wheelStopMs)
      return false;

    if (g_wheelRefusedSaid++ < 20)
      Logger::info(str::format("VR: Drivables: the quick wheel NOT opened by the ", hand ? "right" : "left", " grip + trigger: the ride moves ", g_measuredSpeed,
        " m/s (the trigger is its ", hand ? "throttle" : "brake / reverse", "); it opens under ", g_wheelStopMs,
        " m/s, or by X + the right grip (the mod's WeaponToggle) for the weapon (d3d9.vrDrivablesWheelStopSpeed)"));

    return true;
  }


  void vrDrivablesConfigureX(bool deathCalm, float deathBackM, float deathOverM, float deathDriftS, bool fallSmooth, float fallSmoothS,
                             bool wheelDraw, float wheelStopMs, bool boardHeading, bool seatGlide, bool rideFireFresh) {
    g_deathCalmOn = deathCalm;
    g_rideFireFreshOn = rideFireFresh;
    g_deathBackM = std::clamp(deathBackM, 0.0f, 5.0f);
    g_deathOverM = std::clamp(deathOverM, 0.3f, 5.0f);
    g_deathDriftS = std::clamp(deathDriftS, 0.3f, 10.0f);
    g_fallSmoothOn = fallSmooth;
    g_fallSmoothS = std::clamp(fallSmoothS, 0.05f, 2.0f);
    g_wheelDrawOn = wheelDraw;
    g_wheelStopMs = std::max(0.0f, wheelStopMs);
    g_boardHeadOn = boardHeading;
    g_seatGlideOn = seatGlide;
    Logger::info(str::format("VR: Drivables: d3d9.vrDeathCamCalm ", deathCalm ? "on" : "off", " (dead: a calm view fixed ", g_deathBackM, " m behind and ", g_deathOverM,
      " m over the corpse, followed over ", g_deathDriftS, " s; on foot too), d3d9.vrFallViewSmooth ", fallSmooth ? "on" : "off", " (down after a ride: the head followed",
      " critically damped over ", g_fallSmoothS, " s, pops rejected, no hard clamp), d3d9.vrDrivablesWheelDraw ", wheelDraw ? "on" : "off",
      " (a weapon chosen on the quick wheel in a ride: G tapped), d3d9.vrDrivablesWheelStopSpeed ", g_wheelStopMs, " m/s (the wheel's grip + trigger refused faster),",
      " d3d9.vrDrivablesBoardHeadingHold ", boardHeading ? "on" : "off", ", d3d9.vrDrivablesSeatGlide ", seatGlide ? "on" : "off",
      ", d3d9.vrDrivablesRideFireFresh ", rideFireFresh ? "on" : "off", " (the right trigger fires a ride's weapon only after a release, never near A)"));
  }


  void vrDrivablesConfigureW(bool rideFire) {
    g_rideFireOn = rideFire;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesRideFire ", rideFire ? "on" : "off", " (a weapon OUT in a ride that takes one - cars, bikes,",
      " the bicycle, unicycle, wheelchair, Hopper, pogo stick, hover bike, horses: the right trigger holds the mod's {Fire} (its drive-by; the shot put on",
      " our hand's muzzle), the left trigger is the throttle (the pad's RT), the left stick back the game's MoveBack (brake / reverse; a horse slows /",
      " stops); the mod's WeaponToggle (G) tapped when FNVVR draws or holsters so the mod agrees; tanks and aircraft unchanged)",
      rideFire ? "" : "; off: d3d9.vrDrivablesBikeFireLmb as before"));
  }


  // 04/12 h (the 1959 log, the saddle horse: "too close to its head; jumping, its head goes INTO my camera")
  void vrDrivablesConfigureMountBoarding(bool holdView, bool neckFromSeat) {
    g_moHoldOn = holdView;
    g_moNeckSeatOn = neckFromSeat;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesMountHoldView ", holdView ? "on" : "off", " (mounting: the eyes held where they were on foot, the body",
      " and arms hidden, until the rider sits; then placed on the seat over 0.4 s), d3d9.vrDrivablesMountNeckFromSeat ", neckFromSeat ? "on" : "off",
      " (a mount with no rest sample of its rider's neck: taken from the seat point, so the body is carried onto the saddle)"));
  }


  // 07/12 (the 1905 log, the saddle horse: "my body keeps going forward and back with the terrain's height")
  void vrDrivablesConfigureSaddle(bool carry, bool eyes, float eyeSec) {
    g_sdOn = carry;
    g_sdEyesOn = eyes;
    g_sdEyeSec = std::isfinite(eyeSec) ? std::clamp(eyeSec, 0.0f, 3.0f) : 0.4f;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesMountSaddleCarry ", carry ? "on" : "off", " (a mount: the rider's neck at rest, where our body is held, and",
      " the seat's eye point carried by its saddle node DrvHorseSaddle's move since they were taken: its pitch to the slope, its lift; off = both fixed in the",
      " level root's frame as before), d3d9.vrDrivablesMountSaddleEyes ", eyes ? "on" : "off", " (the eyes carried too), d3d9.vrDrivablesMountSaddleEyeSec ",
      g_sdEyeSec, " (the eyes' carry eased over it: the gait's bob left out; 0 = at once); measured every 2 s riding: 'VR: Drivables mount saddle:'"));
  }


  void vrDrivablesConfigureU(bool mountSeatAtRest, float mountHeadHideCm) {
    g_mountSeatRestOn = mountSeatAtRest;
    g_mountHeadHideCm = std::clamp(mountHeadHideCm, 0.0f, 100.0f);
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesMountSeatAtRest ", mountSeatAtRest ? "on" : "off", " (a mount's eyes fixed 2.5 s after boarding at the",
      " earliest, and fixed again on the mod's rider's head once it sits still on the standing mount), d3d9.vrDrivablesMountHeadHideCm ", g_mountHeadHideCm,
      " (in our first person the mount's head, and its neck from Neck2 up, drawn shrunk while nearer the eyes than this; 0 = never, still measured)"));
  }


  // 04/12 i: d3d9.vrDrivablesTransitionHands / TransitionReachCm, d3d9.vrDrivablesBoardingEase
  void vrDrivablesConfigureV(bool transitionHands, float reachCm, bool boardingEase) {
    g_transHandsOn = transitionHands;
    g_transReachCm = std::clamp(reachCm, 30.0f, 120.0f);
    g_boardEaseOn = boardingEase;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesTransitionHands ", transitionHands ? "on" : "off", " (5 s from boarding, 3 s after leaving: a hand whose controller",
      " is past d3d9.vrDrivablesTransitionReachCm ", g_transReachCm, " cm from the character's shoulder drawn at that reach towards it), d3d9.vrDrivablesBoardingEase ",
      boardingEase ? "on" : "off", " (3 s from boarding: the eyes' place eased 0.15 s, their heading at most 180 deg/s)"));
  }


  // 04/12 i (the 2134 log: 'The player was moved 6-7 m ... the eyes ride there in 2 s' after each exit from FNVVR's chase, L6749, L8426,
  // L11610, L15884): the renderer's Titan teleport ride not started in a ride nor in the 1.5 s after leaving one
  bool vrDrivablesBlocksTeleportRide() {
    if (!g_on)
      return false;

    float since = clockNow() - g_leftAt;
    return g_kind != 0 || (since >= 0.0f && since < 1.5f);
  }


  // 04/12 f (user: "on motorcycles and bicycles keep the MOD's body in third person, and in first person also the mod's rider holding the
  // handlebar, but I want the RIGHT hand to be able to shoot"): a two-wheeler (bikeRoute) in our first person keeps the mod's whole rider as
  // on the skateboard (vr_body moves it whole under our eyes; its arms and hands on the bars, our first-person arms hidden); said at each
  // switch (d3d9.vrDrivablesBikeModRider). Our chase view: the mod's pose as it is (vrDrivablesModPoseView, any ride)
  bool vrDrivablesBikeModRider() {
    bool riding = g_on && g_copyOn && g_seatHave && bikeRoute() && rideValid();
    bool on = riding && g_bikeRiderOn && !(g_thirdOn && g_third);

    if (riding && int(on) != g_bikeRiderSaid) {
      g_bikeRiderSaid = int(on);
      Logger::info(on ? str::format("VR: Drivables body: first person on a bike ('", g_profile->cls, "', route '", g_profile->route, "'", g_profile->standing ? ", a standing rider" : "",
                                    "): the MOD's whole rider (its hands on the handlebar) moved under our eyes, our arms hidden; a weapon drawn frees the right arm",
                                    " (d3d9.vrDrivablesBikeModRider)")
                      : std::string(g_bikeRiderOn ? "VR: Drivables body: the bike's mod rider not used now (our third person: the mod's own pose)"
                                                  : "VR: Drivables body: the bike's mod rider NOT used: d3d9.vrDrivablesBikeModRider off (our fitted body and arms)"));
    } else if (!riding) {
      g_bikeRiderSaid = -1;
    }

    return on;
  }


  // 04/12 f: on a bike in our first person with a weapon in the hand (out, a real weapon: not bare fists): our first-person arms drawn (the
  // right one with the weapon, aimed by its controller as on foot; the left one on its grip: vrDrivablesHandsFrame), the mod's rider's own
  // arms shrunk (vr_body's usual arms); holstered, the mod's rider's hands on the bars again. Said at each switch
  bool vrDrivablesBikeGunArm() {
    bool rider = vrDrivablesBikeModRider();
    int32_t type = -1;
    bool gun = rider && VrWeaponDrawn::weaponOut() && VrWeaponDrawn::equippedWeapon(type) != nullptr;

    if (rider && int(gun) != g_bikeGunSaid) {
      g_bikeGunSaid = int(gun);
      Logger::info(gun ? str::format("VR: Drivables body: bike: a weapon out (animation type ", type, "): the RIGHT arm off the bar, our first-person arms drawn (the weapon",
                                     " at the right controller, fired by the right trigger = the game's pad RT, also the throttle), the left hand kept on ",
                                     g_gripName[0] ? g_gripName[0] : "its grip (NONE found in this ride's 3D: the left hand stays free)", " within ", g_bikeLeftBarCm,
                                     " cm of the controller (d3d9.vrDrivablesBikeModRider / BikeLeftBarCm)")
                       : std::string("VR: Drivables body: bike: no weapon in the hand: the mod's rider's own arms on the handlebar again, our first-person arms hidden"));
    } else if (!rider) {
      g_bikeGunSaid = -1;
    }

    return gun;
  }


  // 04/12 f: our first-person arms hidden for the mod's rider's own (the skateboard; a bike with no weapon in the hand)
  bool vrDrivablesModArmsFirstPerson() {
    bool skate = vrDrivablesSkateModArms();
    bool bike = vrDrivablesBikeModRider() && !vrDrivablesBikeGunArm();
    return skate || bike;
  }


  // 04/12 g: a ride's grip node (BicycleGripL / R ...) where it is now, pinned or not (vr_body's bike arms)
  bool vrDrivablesGripAt(uint32_t hand, VrVector3& at) {
    if (hand > 1 || !g_on || g_kind == 0 || !g_gripNode[hand] || !rideValid() || !VrGameMemory::readable(g_gripNode[hand] + VrGame::ObjectWorldTranslation, 12))
      return false;

    at = rd<VrVector3>(g_gripNode[hand], VrGame::ObjectWorldTranslation);
    return std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z);
  }


  // 06/12 b: d3d9.vrDeathCamLead
  void vrDrivablesConfigureDeathLead(bool on) {
    g_deathLeadOn = on;
    Logger::info(str::format("VR: Drivables: d3d9.vrDeathCamLead ", on ? "on" : "off", " (the death view follows the body led by its velocity x 0.4 s,",
      " the low-pass's lag; the place's cap 20 m/s)"));
  }


  // 06/12: d3d9.vrDeathCamFollowFast
  void vrDrivablesConfigureDeathFollowFast(bool on) {
    g_deathFollowFast = on;
    Logger::info(str::format("VR: Drivables: d3d9.vrDeathCamFollowFast ", on ? "on" : "off", " (the death view's place follows the body at its own low-passed speed",
      " + 0.5 m/s, at most 12, eased at 5 m/s2; off: at most 1.2 m/s)"));
  }


  // 06/12: d3d9.vrDeathCamFollow
  void vrDrivablesConfigureDeathFollow(bool on) {
    g_deathFollowOn = on;
    Logger::info(str::format("VR: Drivables: d3d9.vrDeathCamFollow ", on ? "on" : "off", " (dead: the body low-passed 0.4 s, the view's place following it at most",
      " 1.2 m/s, re-anchored behind a blink past 4 m or out of sight, kept off walls by a ray; dead in a vehicle at least 4 m behind and 2.5 m over;",
      " the jitter measured after the cut)"));
  }


  // 05/12: d3d9.vrDrivablesBikeTurnAssist and the VR menu's choice (-1 = not chosen); applied on the main loop
  void vrDrivablesConfigureBikeTurnAssist(int keyLevel) {
    g_bikeAssistKey = std::clamp(keyLevel, 0, 2);
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesBikeTurnAssist ", g_bikeAssistKey,
      " (0 the mod's own two-wheeler steering, 1 its yaw feedback gain and cap x2.5, 2 x4; the VR menu's 'Motos do Drivables: ajuda na curva' wins once chosen)"));
  }


  void vrDrivablesSetBikeTurnAssistMenu(int menuLevel) {
    g_bikeAssistMenu = menuLevel < 0 ? -1 : std::min(menuLevel, 2);
  }


  int vrDrivablesBikeTurnAssistLevel() {
    return bikeAssistWanted();
  }


  // 05/12: the hand on a bike's grip with the mod's turn there (before our spine lean)
  bool vrDrivablesBikeHandFromBike() {
    return g_bikeHandFromBikeOn;
  }


  void vrDrivablesConfigureBikeHands(bool fromBike) {
    g_bikeHandFromBikeOn = fromBike;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesBikeHandFromBike ", fromBike ? "on" : "off",
      " (on a bike in our first person, the mod's hands put back on the grips with the turn the mod gave them there, not the one our spine lean turned them to)"));
  }


  void vrDrivablesBikeHandsNote(float tiltDeg, const float leanTurn[2], const float wristOff[2], const float need[2], const float elbowPre[2],
                                const float elbowNow[2], const float preGrip[2]) {
    g_bikeTiltNote = tiltDeg;

    for (int h = 0; h < 2; h++) {
      g_bikeHandNote[h][0] = leanTurn[h];
      g_bikeHandNote[h][1] = wristOff[h];
      g_bikeHandNote[h][2] = need[h];
      g_bikeHandNote[h][3] = elbowPre[h];
      g_bikeHandNote[h][4] = elbowNow[h];
      g_bikeHandNote[h][5] = preGrip[h];
    }
  }


  // 04/12 g: vr_body's bike lean and arms, kept for the MARK (cm; -1 = not measured)
  void vrDrivablesBikeArmsNote(float leanCm, float headGapCm, const float before[2], const float after[2]) {
    g_bikeLeanCm = leanCm;
    g_bikeHeadGapCm = headGapCm;

    for (int h = 0; h < 2; h++) {
      g_bikeHandGap[h][0] = before[h];
      g_bikeHandGap[h][1] = after[h];
    }
  }


  // 04/12 d (user: "check the skateboard: the body is still bugged; when in THIRD PERSON, keep the MOD's body, not my VR body"): in FNVVR's
  // chase view of a ride (any) with the mod's pose copied, vr_body leaves the skeleton exactly as the mod posed it (no move onto our neck,
  // no mount / hover / standing fit, no bank undo, no arms to the controllers); the first person keeps our fitted body. Said in the log at
  // each switch (d3d9.vrDrivablesThirdModPose)
  bool vrDrivablesModPoseView() {
    bool riding = g_on && g_kind != 0 && g_copyOn && g_seatHave && rideValid();
    bool modPose = riding && g_thirdModPoseOn && g_thirdOn && g_third;

    if (riding && int(modPose) != g_modPoseSaid) {
      g_modPoseSaid = int(modPose);
      Logger::info(modPose ? "VR: Drivables body: our VR body fitting OFF in the third person: the mod's own rider pose and animation drawn (d3d9.vrDrivablesThirdModPose)"
                           : "VR: Drivables body: our VR body fitting ON in the first person (the body fitted under our eyes)");
    } else if (!riding) {
      g_modPoseSaid = -1;
    }

    return modPose;
  }


  // 04/12 c (user: "on the skateboard the body gets all TWISTED depending on the tricks"): the board's level frame for vr_body's stable stance:
  // the ride's root, its heading (no roll, no flip: the mod flips the deck under 'RotControl', the root stays level) and whether it is in the
  // air (DrvState's airborne) (d3d9.vrDrivablesSkateStable, with the standing fit)
  bool vrDrivablesSkateFrame(VrVector3& origin, VrVector3& forward, bool& air, float& rideStamp) {
    if (!g_skateStableOn || !vrDrivablesStandingFit())
      return false;

    uintptr_t root = reference3D(g_ref);

    if (!root)
      return false;

    Frame f = frameOf(root);
    VrVector3 fw = f.x * g_fwdLocal.x + f.y * g_fwdLocal.y;
    VrVector3 flat = { fw.x, fw.y, 0.0f };
    float l = std::hypot(flat.x, flat.y);

    if (l < 1e-3f || !std::isfinite(l))
      return false;

    origin = f.t;
    forward = flat * (1.0f / l);
    air = g_airborne != 0;
    rideStamp = g_enteredAt;   // a new ride: its stance taken again
    return true;
  }


  void vrDrivablesGameCameraForward(const VrVector3& forward) {
    float l = vrLength(forward);
    g_camFwdHave = l > 1e-4f && std::isfinite(l);

    if (g_camFwdHave)
      g_camFwd = forward * (1.0f / l);
  }


  void vrDrivablesConfigureM(bool reticle) {
    g_reticleOn = reticle;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesReticle ", reticle ? "on" : "off", " (an armed ride's red dot where its weapon points: a ray along its",
      " barrel from its ProjectileNode; the bomber: its bomb's drop point); the ride never taken by the hands (NPC touch)"));
  }


  // 03/12 i (user: "put AIMING RETICLES in third and first person in these tanks and vehicles, so I know where I'm aiming"; the mod's NIFs: the
  // tanks' 'Gun' -> 'ProjectileNode' (the Battle tank 67.8 -> 321.5 cm along +X, the Pershing 127.8 -> 394.1), a 'ProjectileNode' on the
  // Vertibird's body (318.9 75.6 67.2), the fighter (365 0 104) and the alien craft (405 0 150); the B-29 none, its payload the bombs): the red dot
  // on the first thing a ray along the weapon meets (300 m at most), sized with its distance, in both views (a world object)
  bool vrDrivablesReticle(VrVector3& at, float& radius) {
    if (!g_on || !g_reticleOn || g_kind == 0 || !rideValid())
      return false;

    uintptr_t root = reference3D(g_ref);

    if (!root)
      return false;

    if (root != g_retRoot) {
      g_retRoot = root;
      g_retProj = vrFindGameObject(root, "ProjectileNode", 30);
      g_retGun  = g_retProj ? vrFindGameObject(root, "Gun", 30) : 0;
      std::string lower = g_profile ? g_profile->cls : std::string();

      for (char& ch : lower)
        ch = char(std::tolower(static_cast<unsigned char>(ch)));

      g_retBomber = !g_retProj && g_kind == 2 && lower.find("bomber") != std::string::npos;
      g_retSaid = false;
    }

    if (!g_retProj && !g_retBomber)
      return false;

    Frame f = frameOf(root);
    VrVector3 fw = f.x * g_fwdLocal.x + f.y * g_fwdLocal.y;
    float fl = vrLength(fw);

    if (fl < 1e-4f)
      return false;

    fw = fw * (1.0f / fl);
    VrVector3 from, dir;
    const char* how;

    if (g_retProj) {
      if (!VrGameMemory::readable(g_retProj + VrGame::ObjectWorldTranslation, 12))
        return false;

      from = rd<VrVector3>(g_retProj, VrGame::ObjectWorldTranslation);
      dir = fw;
      how = "its ProjectileNode along the ride's forward";

      if (g_retGun && VrGameMemory::readable(g_retGun + VrGame::ObjectWorldTranslation, 12)) {
        VrVector3 barrel = from - rd<VrVector3>(g_retGun, VrGame::ObjectWorldTranslation);

        if (vrLength(barrel) > 0.3f * U) {
          dir = barrel * (1.0f / vrLength(barrel));
          how = "its barrel ('Gun' -> 'ProjectileNode')";
        }
      }

      // 03/12 j: a VTOL's guns follow the mod's crosshair (its camera) within 60 degrees of the nose
      if (g_vtolAimOn && g_airClass == 2 && g_camFwdHave) {
        float c = vrDot(g_camFwd, fw);

        if (c > 0.5f) {
          dir = g_camFwd;
          how = "its ProjectileNode along the mod's crosshair (the game's camera; the right stick turns it)";
        }
      }

      // 03/12 j (user: "the cameras got WORSE"; the reticle's 300 m ray was cast every frame): the ray at most every 0.1 s, its answer reused
      // 03/12 l (PROVED in the 339d log: 'VR: Own car: a ray REFUSED (... over 150 m)' 10 times and every 'Drivables reticle' line '300 m
      // away': vr_own_car casts at most 150 m, our 300 m ray was never cast, the dot always at its far end = in the sky): two rays of 140 m
      VrVector3 start = from + dir * (1.5f * U), end = from + dir * (281.5f * U);
      float nowRay = clockNow();

      if (nowRay >= g_retNextRay) {
        g_retNextRay = nowRay + 0.1f;
        VrVector3 mid = from + dir * (141.5f * U);
        float frac = 1.0f;

        if (vrOwnCarCameraRay(start, mid, frac))
          frac *= 0.5f;
        else if (vrOwnCarCameraRay(mid, end, frac))
          frac = 0.5f + 0.5f * frac;
        else
          frac = 1.0f;

        g_retFrac = frac;
      }

      at = start + (end - start) * g_retFrac;
    } else {
      // the bomb: from the ride's root with its velocity, falling for the time its height gives (no drag), down onto what is under that point
      from = f.t;
      dir = { 0.0f, 0.0f, -1.0f };
      how = "the bomb's drop (no drag) from the ride's root";
      float frac = g_retFrac;
      VrVector3 down = from - VrVector3 { 0.0f, 0.0f, 140.0f * U };   // 03/12 l: vr_own_car refuses rays over 150 m
      float nowRay = clockNow();

      if (nowRay >= g_retNextRay) {
        g_retNextRay = nowRay + 0.1f;
        frac = 1.0f;
        vrOwnCarCameraRay(from, down, frac);
        g_retFrac = frac;
      }

      float h = (from.z - down.z) * frac / U;
      float t = std::sqrt(std::max(0.0f, 2.0f * h / 9.81f));
      VrVector3 over = from + VrVector3 { g_rootVel.x, g_rootVel.y, 0.0f } * t;
      VrVector3 top = { over.x, over.y, from.z }, bottom = { over.x, over.y, from.z - 2000.0f * U };
      // the ground under the drop point taken as level with the one under the ride (one ray less a frame)
      at = { top.x, top.y, from.z - (from.z - down.z) * frac };
      (void)bottom;
    }

    float dist = vrLength(at - from) / U;
    radius = std::max(0.08f, dist * (g_retBomber ? 0.012f : 0.006f)) * U;
    g_retFromNow = from;
    g_retFromHave = !g_retBomber;

    if (!g_retSaid) {
      g_retSaid = true;
      Logger::info(str::format("VR: Drivables reticle: '", g_profile ? g_profile->cls : std::string("?"), "': the dot from ", how,
        " (d3d9.vrDrivablesReticle)"));
    }

    float now = clockNow();

    if (now - g_retLogAt >= 5.0f) {
      g_retLogAt = now;
      float hd = std::remainder((std::atan2(dir.x, dir.y) - std::atan2(fw.x, fw.y)) * 57.2957795f, 360.0f);
      Logger::info(str::format("VR: Drivables reticle: ", dist, " m away (", g_retFrac < 0.999f ? "it meets something" : "nothing met within 280 m",
        "); the weapon's line ", hd, " deg off the ride's heading, pitch ", std::atan2(dir.z, std::hypot(dir.x, dir.y)) * 57.2957795f, " deg"));
    }

    return std::isfinite(at.x) && std::isfinite(at.y) && std::isfinite(at.z);
  }


  void vrDrivablesPadFilter(VrPadState& pad) {
    if (!g_on || !g_noBackOn || g_kind == 0 || !(pad.buttons & 0x0020))
      return;

    pad.buttons = uint16_t(pad.buttons & ~0x0020);

    if (g_backStripped++ < 3)
      Logger::info(str::format("VR: Drivables pad: the pad's Back kept from the game in the ride (the mod's camera switch / recover; ", g_backStripped,
        " so far; d3d9.vrDrivablesNoPadBack)"));
  }


  // 06/12 (the 060446 session, the saddle horse: no 'neck taken standing still' line in its 53 s (the rider was put to a walk 2 s after
  // boarding, the sample wants it still), so neither MountOnSaddle nor the body's carry acted: 'our neck's place 11-54 cm from the mod's rider's
  // neck (the spine leaned at most 30 cm)' in all 8 lines, 'the head bone 8-39 cm from the seat's eyes' riding at 5.4-5.8 m/s): a mount's
  // rider's neck at rest is also taken from its seat point by the mod's own measure (the 88c8 and 339d rest samples: the neck 6 cm behind and
  // 16 cm under the seat's eye point, 0 10 211 against 0 16 227 and -1 5 211 against -4 11 227) once the seat is fixed (d3d9.vrDrivablesMountNeckFromSeat)
  static bool mountRestLocal(VrVector3& local, bool& fromSeat) {
    fromSeat = false;

    if (g_neckRestHave) {
      local = g_neckRestLocal;
      return true;
    }

    if (!g_moNeckSeatOn || g_kind != 4 || !g_seatFixed || !g_seatHave)
      return false;

    VrVector3 fw = { g_fwdLocal.x, g_fwdLocal.y, 0.0f };
    float l = std::hypot(fw.x, fw.y);
    fw = l > 1e-3f ? fw * (1.0f / l) : VrVector3 { 0.0f, 1.0f, 0.0f };
    local = seatUsedLocal() - fw * (0.06f * U) - VrVector3 { 0.0f, 0.0f, 0.16f * U };
    fromSeat = true;
    static float saidAt = -100.0f;

    if (clockNow() - saidAt > 30.0f) {
      saidAt = clockNow();
      Logger::info(str::format("VR: Drivables mount: no rest sample of the mod's rider's neck: taken from the seat point (", cm(local),
        " cm in the ride's frame: 6 cm behind and 16 cm under the eyes' point, the mod's own measure) (d3d9.vrDrivablesMountNeckFromSeat)"));
    }

    return true;
  }


  // 06/12 (the next log's proof for the mount: "the camera goes inside the body"): vr_body, after our body is placed on a mount in our first
  // person: the eyes against the drawn head, its neck (Neck1) and chest (Spine2); for the first 5 s after boarding a line every 0.5 s (and
  // whether the seat point moved), then a line every 5 s with the frames the eyes were inside the body (within 10 cm of the neck or 20 cm
  // of the chest: the near plane and the torso's half width); the Stats keys mount_fp_frames / mount_eyes_inside
  void vrDrivablesMountBodyNote(const VrVector3& eyes, const VrVector3& head, const VrVector3& neck, const VrVector3& chest, const VrVector3& pelvis, float dt) {
    if (!g_on || g_kind != 4 || (g_thirdOn && g_third))
      return;

    // 07/12 (user: "my body keeps going forward and back with the terrain's height"): every 2 s on a mount in our first person, the eyes and
    // our body against the mount's saddle node along the ride's level heading, the saddle's pitch from its rest and the slope ridden; the
    // neck's forward from the saddle should hold (within the gait) whatever the slope (d3d9.vrDrivablesMountSaddleCarry)
    if (uintptr_t sdRoot = rideValid() ? reference3D(g_ref) : 0) {
      Frame fr = unitFrame(frameOf(sdRoot));
      Frame sd;

      if (saddleInRoot(sdRoot, fr, sd)) {
        VrVector3 fwW = fr.x * g_fwdLocal.x + fr.y * g_fwdLocal.y;
        VrVector3 flat = { fwW.x, fwW.y, 0.0f };
        float fl = std::hypot(flat.x, flat.y);

        if (fl > 1e-3f) {
          flat = flat * (1.0f / fl);
          const VrVector3 right = { flat.y, -flat.x, 0.0f };
          const VrVector3 saddleW = toWorld(fr, sd.t);
          auto rel = [&] (const VrVector3& p) {
            VrVector3 d = (p - saddleW) * (100.0f / U);
            return VrVector3 { vrDot(d, flat), vrDot(d, right), d.z };
          };
          auto txt = [] (const VrVector3& v) { return str::format(int(v.x), " ", int(v.y), " ", int(v.z)); };
          // the saddle's pitch: from its rest (the reference) when taken, else its axis nearest the ride's forward
          bool fromRest = g_sdSeatRefHave || g_sdNeckRefHave;
          const Frame& ref = g_sdNeckRefHave ? g_sdNeckRef : g_sdSeatRef;
          VrVector3 fwL = g_fwdLocal;
          float pitch = 0.0f;

          if (fromRest) {
            VrVector3 q = { vrDot(fwL, ref.x), vrDot(fwL, ref.y), vrDot(fwL, ref.z) };
            VrVector3 w = sd.x * q.x + sd.y * q.y + sd.z * q.z;
            pitch = std::asin(std::clamp(w.z, -1.0f, 1.0f)) * 57.2957795f;
          } else {
            const VrVector3* axes[3] = { &sd.x, &sd.y, &sd.z };
            const VrVector3* best = axes[0];

            for (const VrVector3* a : axes)
              if (std::fabs(vrDot(*a, fwL)) > std::fabs(vrDot(*best, fwL)))
                best = a;

            pitch = std::asin(std::clamp(best->z * (vrDot(*best, fwL) < 0.0f ? -1.0f : 1.0f), -1.0f, 1.0f)) * 57.2957795f;
          }

          float slope = g_measuredSpeed > 0.5f ? std::atan2(g_vertSpeed, g_measuredSpeed) * 57.2957795f : 0.0f;
          VrVector3 eR = rel(eyes), nR = rel(neck);
          g_sdNeckFwdMin = std::min(g_sdNeckFwdMin, nR.x);
          g_sdNeckFwdMax = std::max(g_sdNeckFwdMax, nR.x);
          g_sdEyeFwdMin = std::min(g_sdEyeFwdMin, eR.x);
          g_sdEyeFwdMax = std::max(g_sdEyeFwdMax, eR.x);
          g_sdPitchMin = std::min(g_sdPitchMin, pitch);
          g_sdPitchMax = std::max(g_sdPitchMax, pitch);
          g_sdSlopeMin = std::min(g_sdSlopeMin, slope);
          g_sdSlopeMax = std::max(g_sdSlopeMax, slope);
          g_sdDiagFrames++;
          g_sdDiagClock += std::clamp(dt, 0.0f, 0.1f);

          if (g_sdDiagClock - g_sdDiagSaidAt >= 2.0f) {
            Logger::info(str::format("VR: Drivables mount saddle: over ", g_sdDiagClock - g_sdDiagSaidAt, " s (", g_sdDiagFrames, " frames; ", clockNow() - g_enteredAt,
              " s riding; ", g_measuredSpeed, " m/s, vertical ", g_vertSpeed, " m/s, the slope ", slope, " deg, ", g_sdSlopeMin, " to ", g_sdSlopeMax,
              "): the saddle's pitch ", fromRest ? "from its rest " : "(its axis) ", pitch, " deg (", g_sdPitchMin, " to ", g_sdPitchMax, "), its node at ", cm(sd.t),
              " cm in the ride's frame", fromRest ? str::format(" (", vrLength(sd.t - ref.t) / U * 100.0f, " cm from its rest)") : std::string(" (no rest taken yet)"),
              " | cm from the saddle node (forward right up, the ride's level heading): the eyes ", txt(eR), ", our neck ", txt(nR), ", pelvis ", txt(rel(pelvis)),
              ", head ", txt(rel(head)), "; over the window the neck's forward ", g_sdNeckFwdMin, " to ", g_sdNeckFwdMax, ", the eyes' ", g_sdEyeFwdMin, " to ", g_sdEyeFwdMax,
              " | the carry now: the neck ", g_sdNeckOffHave ? cm(g_sdNeckOff) : std::string("-"), ", the eyes ", cm(g_sdEyeOff), " cm (the ride's X Y Z; at most ",
              g_sdCarryMost, " cm; ", g_sdCarryFrames, " frames carried, ", g_sdLostFrames, " without the saddle) (d3d9.vrDrivablesMountSaddleCarry ", g_sdOn ? "on" : "off",
              ", MountSaddleEyes ", g_sdEyesOn ? "on" : "off", ", MountSaddleEyeSec ", g_sdEyeSec, ")"));
            g_sdDiagSaidAt = g_sdDiagClock;
            g_sdDiagFrames = g_sdCarryFrames = g_sdLostFrames = 0;
            g_sdCarryMost = 0.0f;
            g_sdNeckFwdMin = g_sdEyeFwdMin = g_sdPitchMin = g_sdSlopeMin = 1e9f;
            g_sdNeckFwdMax = g_sdEyeFwdMax = g_sdPitchMax = g_sdSlopeMax = -1e9f;
          }
        }
      }
    }

    float now = clockNow();
    float since = now - g_enteredAt;
    float dHead = vrLength(eyes - head), dNeck = vrLength(eyes - neck), dChest = vrLength(eyes - chest);

    if (!std::isfinite(dHead) || !std::isfinite(dNeck) || !std::isfinite(dChest))
      return;

    bool inside = dNeck < 0.10f * U || dChest < 0.20f * U;
    vrStatsAdd(VrStatK::MountFpFrames);

    if (inside)
      vrStatsAdd(VrStatK::MountEyesInside);

    g_moFrames++;
    g_moInside += inside ? 1 : 0;
    g_moNearMost = std::min(g_moNearMost, std::min(dNeck, dChest));
    g_moClock += std::clamp(dt, 0.0f, 0.1f);

    if (since >= 0.0f && since < 5.0f && now >= g_moDiagNext) {
      g_moDiagNext = now + 0.5f;
      VrVector3 seatNow = seatUsedLocal();
      float moved = g_moDiagSeatHave ? vrLength(seatNow - g_moDiagSeat) : 0.0f;
      g_moDiagSeat = seatNow;
      g_moDiagSeatHave = true;
      Logger::info(str::format("VR: Drivables mount body: ", since, " s after boarding (", g_moState == 1 ? "eyes held" : g_moState == 2 ? "eyes being placed" : "seated",
        "): the eyes ", dHead / U * 100.0f, " cm from the drawn head, ", dNeck / U * 100.0f, " from its neck, ", dChest / U * 100.0f, " from its chest",
        inside ? " (INSIDE the body)" : "", "; the seat point ", cm(seatNow), " cm (", g_seatFixed ? "fixed" : "live", ", from ", g_seatFrom, "), moved ",
        moved / U * 100.0f, " cm since the last line"));
    }

    if (g_moClock - g_moSaidAt >= 5.0f) {
      Logger::info(str::format("VR: Drivables mount body over ", g_moClock - g_moSaidAt, " s (", g_moFrames, " first-person frames): the eyes inside the body in ", g_moInside,
        " (within 10 cm of its neck or 20 cm of its chest), at the nearest ", g_moNearMost / U * 100.0f, " cm"));
      g_moSaidAt = g_moClock;
      g_moFrames = g_moInside = 0;
      g_moNearMost = 1e9f;
    }
  }


  bool vrDrivablesRiderNeck(VrVector3& world) {
    // 03/12 i (the 3e0f log, the saddle horse: MARK #79 the mod's rider's head 48 cm AHEAD of our eyes at 4.8 m/s, #73 184 cm under them):
    // the mounts too
    // 03/12 k: and the hover rides (the hoverbike: the mod's rider banked out from under our eyes when steering, 44-79 cm)
    bool hover = g_profile && g_profile->route == "hover";

    // 04/12 b (the 88c8 log, the hoverbike: it never stood still in its 28 s, no 'neck taken standing still' line, so the body was never
    // carried: 'our neck's place 58-112 cm from the mod's rider's neck (the spine leaned 30 cm toward it)' in all 6 lines and at MARK #20 / #21
    // the drawn head 30-39 cm AHEAD of our eyes, the view inside the body): a hover ride's body is carried onto our neck's place without that
    // sample (vr_body moves it onto our neck's place; the sample only said 'ready') (d3d9.vrDrivablesHoverSeatNode)
    VrVector3 mountRest;
    bool mountFromSeat = false;
    bool mountOk = g_kind == 4 && mountRestLocal(mountRest, mountFromSeat);   // 06/12
    bool restOk = g_neckRestHave || (hover && g_hoverSeatOn && g_seatHave) || mountOk;

    if (!g_on || !g_airBodyOn || (g_kind != 2 && g_kind != 4 && !hover) || !restOk || !g_copyOn || !rideValid())
      return false;

    uintptr_t root = reference3D(g_ref);

    if (!root)
      return false;

    world = toWorld(frameOf(root), g_neckRestHave ? g_neckRestLocal : mountOk ? mountRest : seatUsedLocal());
    return std::isfinite(world.x) && std::isfinite(world.y) && std::isfinite(world.z);
  }


  // 04/12 b (user: "on the HORSE my body must be adjusted more FORWARD, correctly on the saddle"; the 88c8 log, the saddle horse: the mod's
  // rider (cm in the ride's frame, +Y ahead) pelvis 0 8 155, neck taken standing still 0 10 211, the seat's eye point 0 16 227 = its neck 6 cm
  // behind and 16 cm under it; ours carried onto OUR neck's place, the on-foot rule (EyesForward 8 + the menu's body-behind + 6 cm back, 8 cm
  // down): MARK #11 / #12 the drawn head 36 cm behind the eyes = our pelvis about 30 cm behind the mod's on the saddle and 8 cm over it;
  // 'the mod's rider 31-48 cm off its standing place: our body moved onto it' in every line): on a mount the body is carried onto the mod's
  // own rider's neck taken standing still on the saddle, moved back only d3d9.vrDrivablesMountBehindCm (10) along the mount's forward, so
  // the pelvis sits on the saddle where the mod seats its rider and the legs straddle as it poses them; the eyes kept at least 12 cm ahead
  // of that neck and 8 cm over it (EyesUp, as on foot; the real eyes rode 15 cm under the seat's eye point in MARK #11 / #12, so about 7 cm
  // down there) (the place goes back / down with a real head that leans back or sinks) (d3d9.vrDrivablesMountOnSaddle)
  bool vrDrivablesMountNeck(const VrVector3& eyes, VrVector3& place) {
    VrVector3 restLocal;
    bool restFromSeat = false;

    // 06/12: the rest sample, or (none taken) the seat point's own measure (mountRestLocal, d3d9.vrDrivablesMountNeckFromSeat)
    if (!g_on || !g_mountSaddleOn || g_kind != 4 || !g_copyOn || !g_seatHave || !rideValid() || !mountRestLocal(restLocal, restFromSeat))
      return false;

    uintptr_t root = reference3D(g_ref);

    if (!root)
      return false;

    Frame f = frameOf(root);
    float xl = vrLength(f.x), yl = vrLength(f.y), zl = vrLength(f.z);

    if (!(xl > 0.5f && xl < 2.0f && yl > 0.5f && yl < 2.0f && zl > 0.5f && zl < 2.0f))
      return false;

    // 07/12: the neck at rest and the seat's eye point carried by the saddle's move since they were taken (the slope's pitch: the body stays
    // on the saddle, the gait's bob included; d3d9.vrDrivablesMountSaddleCarry)
    VrVector3 seatLocalNow = seatUsedLocal();

    if (g_sdOn) {
      const bool neckRef = !restFromSeat && g_sdNeckRefHave;
      const bool seatRef = g_sdSeatRefHave;
      VrVector3 carried;

      if ((neckRef || (restFromSeat && seatRef)) && saddleCarry(root, f, neckRef ? g_sdNeckRef : g_sdSeatRef, restLocal, carried)) {
        g_sdNeckOff = carried - restLocal;
        g_sdNeckOffHave = true;
        g_sdCarryMost = std::max(g_sdCarryMost, vrLength(g_sdNeckOff) / U * 100.0f);
        g_sdCarryFrames++;
        restLocal = carried;

        if (seatRef && saddleCarry(root, f, g_sdSeatRef, seatLocalNow, carried))
          seatLocalNow = carried;
      } else {
        g_sdNeckOffHave = false;

        if (neckRef || seatRef)
          g_sdLostFrames++;
      }
    }

    VrVector3 rest = toWorld(f, restLocal);
    VrVector3 seatEye = toWorld(f, seatLocalNow);

    // a rest sample far from the seat's eye point (taken mid-mount) is not used: the old place then
    if (!(vrLength(rest - seatEye) < 0.40f * U))
      return false;

    VrVector3 fw = f.x * (g_fwdLocal.x / xl) + f.y * (g_fwdLocal.y / yl);
    VrVector3 flat = { fw.x, fw.y, 0.0f };
    float fl = std::hypot(flat.x, flat.y);

    if (fl < 1e-3f)
      return false;

    flat = flat * (1.0f / fl);
    place = rest - flat * (g_mountBehindCm * 0.01f * U);
    float behindWas = 0.0f, downWas = 0.0f;

    if (std::isfinite(eyes.x) && std::isfinite(eyes.y) && std::isfinite(eyes.z) && vrLength(eyes - seatEye) < 0.8f * U) {
      float ahead = vrDot(eyes - place, flat);

      if (ahead < 0.12f * U) {
        behindWas = 0.12f * U - ahead;
        place = place - flat * behindWas;
      }

      float over = eyes.z - place.z;

      if (over < 0.08f * U) {
        downWas = 0.08f * U - over;
        place.z -= downWas;
      }
    }

    float now = clockNow();

    if (now - g_mountSaidAt >= 5.0f) {
      g_mountSaidAt = now;
      Logger::info(str::format("VR: Drivables mount: our body's neck on the mod's rider's own place on the saddle (", cm(toLocal(f, rest)),
        " cm in the ride's frame) less ", g_mountBehindCm, " cm back (d3d9.vrDrivablesMountBehindCm); the eyes ", vrDot(eyes - place, flat) / U * 100.0f,
        " cm ahead of it and ", (eyes.z - place.z) / U * 100.0f, " cm over it", behindWas > 0.0f || downWas > 0.0f
          ? str::format(" (moved ", behindWas / U * 100.0f, " cm back / ", downWas / U * 100.0f, " cm down for the real head)") : std::string(),
        " (d3d9.vrDrivablesMountOnSaddle)", g_sdNeckOffHave ? str::format("; carried by the saddle ", cm(g_sdNeckOff), " cm now (the ride's X Y Z), the eyes ",
          cm(g_sdEyeOff), " (eased)") : std::string(g_sdOn ? "; not carried by the saddle (no reference or no saddle node)" : "; not carried by the saddle (d3d9.vrDrivablesMountSaddleCarry off)")));
    }

    return std::isfinite(place.x) && std::isfinite(place.y) && std::isfinite(place.z);
  }


  // 04/12 h (user: "riding the HORSE I'm too close to its head; jumping, its head goes INTO my camera"; the 1959 log has no measure of the
  // mount's head against the eyes): each frame on a mount the eyes' distance to its 'Bip01 Head' (and the bones under it: ears, jaw, the
  // reins' head bones) and its 'Bip01 Neck2' is measured; in our first person, nearer than d3d9.vrDrivablesMountHeadHideCm (25) the head
  // (and with the neck that near, the neck from Neck2 up) is drawn shrunk to nothing for this frame: only the world scale of those bones
  // (the skin follows them), the game's own update makes them again from their local transforms; a node still shrunk at our next frame is
  // given its scale back. Logged every 5 s, at the MARK, and at the eye's pass (still shrunk when drawn?)
  void vrDrivablesMountHeadFrame(const VrVector3& eyes) {
    float now = clockNow();
    bool mount = g_on && g_kind == 4 && rideValid();
    uintptr_t root = mount ? reference3D(g_ref) : 0;

    // last frame's shrink: given back where the game did not make the bone again (only on the same 3D: another one's nodes may be gone)
    if (g_mhHiddenCount) {
      if (root && root == g_mhRoot) {
        for (uint32_t i = 0; i < g_mhHiddenCount; i++) {
          uintptr_t nd = g_mhHidden[i].node;

          if (!VrGameMemory::readable(nd + VrGame::ObjectWorldScale, 4))
            continue;

          if (rd<float>(nd, VrGame::ObjectWorldScale) == MountHiddenScale) {
            *reinterpret_cast<float*>(nd + VrGame::ObjectWorldScale) = g_mhHidden[i].scale;
            g_mhKept++;
          } else {
            g_mhRedone++;
          }
        }
      }

      g_mhHiddenCount = 0;
    }

    if (!root || !std::isfinite(eyes.x) || !std::isfinite(eyes.y) || !std::isfinite(eyes.z)) {
      g_mhLastHead = g_mhLastNeck = -1.0f;
      return;
    }

    if (root != g_mhRoot || now - g_mhFoundAt > 2.0f) {
      if (root != g_mhRoot) {
        g_mhMinHead = g_mhMinNeck = 1e9f;
        g_mhSumHead = 0.0f;
        g_mhFrames = g_mhHidHead = g_mhHidNeck = g_mhRedone = g_mhKept = 0;
        g_mhSaidAt = now;
      }

      g_mhRoot = root;
      g_mhFoundAt = now;
      g_mhHead = vrFindGameObject(root, "Bip01 Head", 40);
      g_mhNeck = vrFindGameObject(root, "Bip01 Neck2", 40);

      // never the rider's own head (were the player's 3D hung under the mount's)
      uintptr_t own = playerRoot3rd(player());
      uintptr_t ownHead = own ? vrFindGameObject(own, "Bip01 Head", 40) : 0;

      if (g_mhHead && g_mhHead == ownHead) {
        g_mhHead = g_mhNeck = 0;
        static bool told = false;

        if (!told) {
          told = true;
          Logger::warn("VR: Drivables mount head: the 'Bip01 Head' under the mount is the rider's own: not measured, never hidden");
        }
      }
    }

    if (!g_mhHead || !VrGameMemory::readable(g_mhHead + VrGame::ObjectWorldScale, 4))
      return;

    // the head's nearest bone (its ears, jaw, the reins' head bones under it)
    float dHead = vrLength(rd<VrVector3>(g_mhHead, VrGame::ObjectWorldTranslation) - eyes);
    vrVisitGameObjects(g_mhHead, 6, [&] (uintptr_t nd, uint32_t) {
      if (VrGameMemory::readable(nd + VrGame::ObjectWorldScale, 4))
        dHead = std::min(dHead, vrLength(rd<VrVector3>(nd, VrGame::ObjectWorldTranslation) - eyes));
    });
    float dNeck = g_mhNeck && VrGameMemory::readable(g_mhNeck + VrGame::ObjectWorldScale, 4)
      ? vrLength(rd<VrVector3>(g_mhNeck, VrGame::ObjectWorldTranslation) - eyes) : 1e9f;
    float headCm = dHead / U * 100.0f, neckCm = dNeck / U * 100.0f;
    bool first = !(g_thirdOn && g_third);

    g_mhLastHead = headCm;
    g_mhLastNeck = g_mhNeck ? neckCm : -1.0f;

    if (first) {
      g_mhFrames++;
      g_mhSumHead += headCm;
      g_mhMinHead = std::min(g_mhMinHead, headCm);
      g_mhMinNeck = std::min(g_mhMinNeck, neckCm);
    }

    float nearCm = g_mountHeadHideCm;
    bool hideNeck = first && nearCm > 0.0f && g_mhNeck && neckCm < nearCm;
    bool hideHead = first && nearCm > 0.0f && (headCm < nearCm || hideNeck);

    if (hideHead) {
      uintptr_t top = hideNeck ? g_mhNeck : g_mhHead;
      vrVisitGameObjects(top, 8, [&] (uintptr_t nd, uint32_t) {
        if (g_mhHiddenCount >= 40 || !VrGameMemory::readable(nd + VrGame::ObjectWorldScale, 4))
          return;

        float s = rd<float>(nd, VrGame::ObjectWorldScale);

        if (s == MountHiddenScale)
          return;

        g_mhHidden[g_mhHiddenCount++] = { nd, s };
        *reinterpret_cast<float*>(nd + VrGame::ObjectWorldScale) = MountHiddenScale;
      });

      (hideNeck ? g_mhHidNeck : g_mhHidHead)++;
    }

    if (now - g_mhSaidAt >= 5.0f && g_mhLines < 200) {
      g_mhSaidAt = now;

      if (g_mhFrames) {
        g_mhLines++;
        Logger::info(str::format("VR: Drivables mount head: over 5 s in our first person (", g_mhFrames, " frames; airborne ", g_airborne ? 1 : 0,
          ", ", g_measuredSpeed, " m/s) the mount's head (its nearest bone) came at least ", g_mhMinHead, " cm from the eyes (", g_mhSumHead / float(g_mhFrames),
          " on average), its Bip01 Neck2 ", g_mhNeck ? str::format(g_mhMinNeck, " cm") : std::string("NOT found"), "; drawn shrunk: the head ", g_mhHidHead,
          " frame(s), the neck and head ", g_mhHidNeck, " frame(s) (nearer than ", nearCm, " cm: d3d9.vrDrivablesMountHeadHideCm); our shrink at the next frame: ",
          g_mhRedone, " bone(s) made again by the game, ", g_mhKept, " still shrunk (given back by us); the seat point ", cm(g_seatLocal), " cm (", g_seatFrom, ")"));
      }

      g_mhMinHead = g_mhMinNeck = 1e9f;
      g_mhSumHead = 0.0f;
      g_mhFrames = g_mhHidHead = g_mhHidNeck = g_mhRedone = g_mhKept = 0;
    }
  }


  // 04/12 h: at the eye's first-person pass (after its world pass, where the mount is drawn): the head we shrank still shrunk? (the first
  // 20 frames that shrink, then every 300th)
  void vrDrivablesMountHeadAtPass() {
    static uint32_t passes = 0, said = 0;

    if (!g_mhHiddenCount)
      return;

    passes++;

    if (said >= 30 || (passes > 20 && passes % 300))
      return;

    uint32_t still = 0;

    for (uint32_t i = 0; i < g_mhHiddenCount; i++) {
      uintptr_t nd = g_mhHidden[i].node;

      if (VrGameMemory::readable(nd + VrGame::ObjectWorldScale, 4) && rd<float>(nd, VrGame::ObjectWorldScale) == MountHiddenScale)
        still++;
    }

    said++;
    Logger::info(str::format("VR: Drivables mount head: at the eye's pass ", still, " of ", g_mhHiddenCount, " shrunk bone(s) still shrunk",
      still == g_mhHiddenCount ? " (drawn hidden)" : " (the game made them again BEFORE the draw: the hide did NOT show)", " (pass ", passes, ")"));
  }


  // 03/12 h (user: "getting out, my HAND does not come with the body, a strange STRETCH"; not proved yet): three automatic MARK blocks just
  // after leaving a ride (0.3, 0.9 and 1.6 s), the hands and the body then in the log (d3d9.vrDrivablesExitMarks)
  bool vrDrivablesExitMarkDue() {
    if (!g_on || !g_exitMarksOn || g_kind != 0 || g_exitMarksDone >= 3)
      return false;

    static const float at[3] = { 0.3f, 0.9f, 1.6f };
    float since = clockNow() - g_leftAt;

    if (since > 3.0f) {
      g_exitMarksDone = 3;
      return false;
    }

    if (since < at[g_exitMarksDone])
      return false;

    g_exitMarksDone++;
    return true;
  }


  void vrDrivablesConfigureL(bool airBodyFollow, bool noPadBack, bool exitMarks) {
    g_airBodyOn = airBodyFollow;
    g_noBackOn = noPadBack;
    g_exitMarksOn = exitMarks;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesAirBodyFollow ", airBodyFollow ? "on" : "off", " (in an aircraft our copied body held on the mod's rider's",
      " standing place in the ride), NoPadBack ", noPadBack ? "on" : "off", " (no pad Back in a ride: the mod's camera switch), ExitMarks ", exitMarks ? "on" : "off",
      " (3 automatic MARKs after leaving a ride)"));
  }


  void vrDrivablesAirPadApply(VrPadState& pad) {
    if (!g_on || !g_airPadLive || g_kind != 2)
      return;

    float now = clockNow();
    uint16_t bits = g_padHeld;

    for (int i = 0; i < 16; i++)
      bits |= now < g_padTapUntil[i] ? uint16_t(1u << i) : 0;

    // the pad buttons the layouts use are the layout's alone (the game's own binds of ours on them, the Y of Jump, the L3 of Sneak, out)
    const uint16_t mine = 0x0001 | 0x0002 | 0x0040 | 0x0080 | 0x0100 | 0x0200 | 0x4000 | 0x8000;
    pad.buttons = uint16_t((pad.buttons & ~mine) | bits);
    pad.rightTrigger = g_padRT ? 0xFF : 0;
    pad.leftTrigger = g_padLT || now < g_ltTapUntil ? 0xFF : 0;
    pad.thumbRightX = 0;
    pad.thumbRightY = 0;
  }


  void vrDrivablesConfigureJ(bool airKeys, bool autoIgnition, bool bikeFollowHead, bool noBulletTime, bool turnVignette) {
    g_airKeysOn = airKeys;
    g_autoIgniteOn = autoIgnition;
    g_bikeHeadOn = bikeFollowHead;
    g_noBulletOn = noBulletTime;
    g_vignetteOn = turnVignette;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesAirKeys ", airKeys ? "on" : "off", ", AutoIgnition ", autoIgnition ? "on" : "off", ", BikeFollowHead ",
      bikeFollowHead ? "on" : "off", ", NoBulletTime ", noBulletTime ? "on" : "off", ", TurnVignette ", turnVignette ? "on" : "off"));
  }


  // 03/12 f (user: "entering the aircraft it went into SLOW MOTION"; the 9ff4 log: 'Bullet time: ... 2.85714 times faster' 6.7 s after leaving
  // the gunship, with no ride: the right stick's click is the boost in a ride and FNVVR's bullet time on foot): no bullet time in a ride nor
  // for 4 s after leaving one
  bool vrDrivablesBlocksBulletTime() {
    return g_on && g_noBulletOn && (g_kind != 0 || clockNow() - g_leftAt < 4.0f);
  }


  float vrDrivablesTurnVignette() {
    return g_on && g_kind != 0 ? g_vignette : 0.0f;
  }


  bool vrDrivablesSticksToGame() {
    return g_on && g_sticksOn && g_kind != 0;
  }


  bool vrDrivablesRightStickToGame() {
    // 02/12 d (the 9736 log: in the sedan the right stick sent to the game turned the player's heading 221 -> 350 -> 36 -> 257 degrees with
    // the car's at -133, the seated body twisted round): only on a mount (its view steering) with d3d9.vrDrivablesRightStickMountOnly
    // 03/12 j (user on the alien craft: "I can't aim its reticle DOWNWARD"; the mod's help: the Vertibird's chin gun 'slews toward your
    // crosshair', 'put the gun crosshair on the small circle': its guns follow its camera, which FNVVR never turned in a VTOL): a VTOL too
    // (d3d9.vrDrivablesVtolAimStick)
    return vrDrivablesSticksToGame() && (!g_stickMountOnly || g_kind == 4 || g_turretRide || (g_vtolAimOn && g_kind == 2 && g_airClass == 2));
  }


  void vrDrivablesConfigureD(bool seatFromIni, bool rightStickMountOnly) {
    g_iniSeatOn = seatFromIni;
    g_stickMountOnly = rightStickMountOnly;
    Logger::info(str::format("VR: Drivables: d3d9.vrDrivablesSeatFromIni ", seatFromIni ? "on" : "off", " (the eyes' height from the mod's fSeat1stZ, their side from",
      " fDriverSeatSide, not mounts), d3d9.vrDrivablesRightStickMountOnly ", rightStickMountOnly ? "on" : "off", " (the right stick goes to the game only on a horse)"));
  }


  bool vrDrivablesRiding() {
    return g_on && g_kind != 0;
  }


  // 06/12 round 12 (perf-0512): New Vegas Drivables' ride kind (1 ground, 2 air, 3 water, 4 mount), 0 none
  int32_t vrDrivablesKindNow() {
    return g_on ? int32_t(g_kind) : 0;
  }


  bool vrDrivablesJustLeft() {
    return g_on && g_kind == 0 && clockNow() - g_leftAt < 2.0f;
  }


  bool vrDrivablesRefuseThirdPerson() {
    if (!g_on || !g_firstOn || g_kind == 0)
      return false;

    if (g_refused++ < 8)
      Logger::info(str::format("VR: Drivables view: the switch to third person refused (in the ride ", std::hex, g_refId, std::dec, "; ", g_refused,
        " so far; d3d9.vrDrivablesFirstPerson)"));

    return true;
  }


  bool vrDrivablesStraddle() {
    if (!g_on || !g_straddleOn || g_kind == 0 || (g_copyOn && g_seatHave))   // 03/12 a: the mod's own legs instead
      return false;

    if (g_kind == 4)
      return true;

    if (!g_profile)
      return false;

    const std::string& r = g_profile->route;
    return r == "horse" || r == "bicycle" || r == "motorcycle" || r == "hover";   // 02/12 c: the hoverbike's seated rider astride
  }


  bool vrDrivablesSeat(VrGameCameraPose& eye, bool& third) {
    third = false;

    if (!g_on || !g_seatEyesOn || g_kind == 0 || !g_seatHave || !rideValid())
      return false;

    uintptr_t root = reference3D(g_ref);

    if (!root)
      return false;

    Frame f = frameOf(root);
    float xl = vrLength(f.x), yl = vrLength(f.y), zl = vrLength(f.z);

    if (!(xl > 0.5f && xl < 2.0f && yl > 0.5f && yl < 2.0f && zl > 0.5f && zl < 2.0f))
      return false;

    f.x = f.x * (1.0f / xl);
    f.y = f.y * (1.0f / yl);
    f.z = f.z * (1.0f / zl);
    // 02/12 b: the ride's own forward (its nodes / motion: the 52ba log proved its root's +Y is not it), the eye's 'ahead' along it
    VrVector3 fw = f.x * g_fwdLocal.x + f.y * g_fwdLocal.y;
    // 03/12 f (the 9e16 MARK #1 on the pre-war motorcycle: our neck 45 cm behind the eyes, the pelvis 60 behind: the eyes fixed at
    // boarding while the mod's rider leans onto the bars; user: "the body behind me", "on a WHEELIE my body goes forward"): on a bike the
    // eyes follow the mod's rider's head in the ride's frame, eased over 0.25 s (its lean, a wheelie's pitch), so the copied body is under
    // them (d3d9.vrDrivablesBikeFollowHead; the head is the game's pose, our body is posed later in the frame)
    VrVector3 seatL = seatUsedLocal();

    if (g_bikeHeadOn && g_seatFixed && g_profile && (g_profile->route == "motorcycle" || g_profile->route == "bicycle")) {
      VrVector3 head;

      if (headWorld(head)) {
        VrVector3 hl = toLocal(f, head) + VrVector3 { 0.0f, 0.0f, g_eyeOverHead * 0.01f * U };
        float nowF = clockNow();
        float dtF = std::clamp(nowF - g_followAt, 0.0f, 0.1f);
        g_followAt = nowF;

        if (!g_followHave || vrLength(hl - g_followLocal) > 1.5f * U) {
          g_followLocal = hl;
          g_followHave = true;
        } else {
          g_followLocal = g_followLocal + (hl - g_followLocal) * std::min(1.0f, dtF / 0.25f);
        }

        seatL = g_followLocal;
      }
    }

    // 04/12 l: the seat point's jumps glided over 0.3 s in the ride's frame (d3d9.vrDrivablesSeatGlide)
    if (g_seatGlideOn) {
      float nowG = clockNow();
      float jump = g_sgHave ? vrLength(seatL - g_sgTarget) : 0.0f;

      if (!g_sgHave || jump >= 3.0f * U) {
        g_sgShown = seatL;
        g_sgHave = true;
        g_sgAt = -100.0f;
      } else if (jump > 0.05f * U) {
        g_sgFrom = g_sgShown;
        g_sgAt = nowG;
        g_sgGlides++;
        g_sgJumpMost = std::max(g_sgJumpMost, jump);
      }

      g_sgTarget = seatL;
      float s = (nowG - g_sgAt) / 0.3f;

      if (s >= 0.0f && s < 1.0f)
        g_sgShown = g_sgFrom + (seatL - g_sgFrom) * (s * s * (3.0f - 2.0f * s));
      else
        g_sgShown = seatL;

      seatL = g_sgShown;
    }

    // 07/12: a mount's eyes carried by its saddle's move since the seat point was taken (the slope's pitch, its lift), eased over
    // d3d9.vrDrivablesMountSaddleEyeSec so the gait's bob stays out (d3d9.vrDrivablesMountSaddleCarry / MountSaddleEyes)
    if (g_kind == 4) {
      float nowS = clockNow();
      float dtS = g_sdEyeAt >= 0.0f ? std::clamp(nowS - g_sdEyeAt, 0.0f, 0.1f) : 0.0f;
      g_sdEyeAt = nowS;
      VrVector3 want = { };
      VrVector3 carried;

      if (g_sdOn && g_sdEyesOn && g_seatFixed && g_sdSeatRefHave && saddleCarry(root, f, g_sdSeatRef, seatL, carried))
        want = carried - seatL;

      g_sdEyeOff = g_sdEyeSec > 0.001f ? g_sdEyeOff + (want - g_sdEyeOff) * std::min(1.0f, dtS / g_sdEyeSec) : want;

      if (!std::isfinite(g_sdEyeOff.x) || !std::isfinite(g_sdEyeOff.y) || !std::isfinite(g_sdEyeOff.z))
        g_sdEyeOff = { };

      seatL = seatL + g_sdEyeOff;
    }

    eye.position = toWorld(f, seatL) + fw * (g_eyeAhead * 0.01f * U);

    if (g_tiltOn || (g_airTiltOn && g_kind == 2)) {
      // turned with the ride (FNVVR's own aircraft cockpits: their roll node's full turn)
      VrVector3 up = f.z - fw * vrDot(f.z, fw);
      float ul = vrLength(up);
      up = ul > 1e-3f ? up * (1.0f / ul) : f.z;
      eye.forward = fw;
      eye.up      = up;
      eye.right   = { fw.y * up.z - fw.z * up.y, fw.z * up.x - fw.x * up.z, fw.x * up.y - fw.y * up.x };
    } else {
      // level: the ride's heading only (nose straight up or down: from its up axis, as the helicopters' chase)
      VrVector3 flat = { fw.x, fw.y, 0.0f };

      if (std::hypot(flat.x, flat.y) < 0.2f)
        flat = { f.z.x * (fw.z > 0.0f ? -1.0f : 1.0f), f.z.y * (fw.z > 0.0f ? -1.0f : 1.0f), 0.0f };

      float l = std::hypot(flat.x, flat.y);

      if (l < 1e-3f)
        return false;

      flat = flat * (1.0f / l);
      eye.forward = flat;
      eye.up      = { 0.0f, 0.0f, 1.0f };
      eye.right   = { flat.y, -flat.x, 0.0f };

      // 04/12 l: the first seconds' heading held (d3d9.vrDrivablesBoardHeadingHold), and its per-call diagnosis
      {
        constexpr float D2R = 0.0174532925f, Tau = 6.2831853f;
        float nowH = clockNow();
        float dtH = g_bhAt >= 0.0f ? std::clamp(nowH - g_bhAt, 0.0f, 0.1f) : 0.0f;
        g_bhAt = nowH;
        float raw = std::atan2(flat.x, flat.y);
        float since = nowH - g_enteredAt;

        if (root != g_bhRoot) {
          if (g_bhRoot)
            g_bhRootChanges++;

          g_bhRoot = root;
        }

        if (since < 5.0f) {
          g_bhCalls++;

          if (dtH < 0.002f)
            g_bhFastCalls++;

          if (g_bhHave) {
            float st = std::fabs(std::remainder(raw - g_bhPrevRaw, Tau)) / D2R;

            if (st > g_bhRawStepMost) {
              g_bhRawStepMost = st;
              g_bhRawStepAt = since;
            }

            if (st > 20.0f)
              g_bhRawBig++;
          }
        }

        g_bhPrevRaw = raw;
        float diff = g_bhHave ? std::remainder(raw - g_bhYaw, Tau) : 0.0f;
        bool hold = g_boardHeadOn && g_bhHave && since >= 0.0f && g_measuredSpeed < 1.0f
          && (since < 3.0f || (g_bhHolding && std::fabs(diff) > 2.0f * D2R && since < 6.0f));

        if (!hold) {
          g_bhYaw = raw;
          g_bhSpikeFor = 0.0f;
        } else {
          float d = diff;

          if (std::fabs(d) > 20.0f * D2R && g_bhSpikeFor < 0.2f) {
            g_bhSpikeFor += dtH;
            g_bhSpikes++;
            d = 0.0f;
          } else {
            if (std::fabs(d) <= 20.0f * D2R)
              g_bhSpikeFor = 0.0f;

            float most = 90.0f * D2R * dtH;

            if (std::fabs(d) > most) {
              d = d > 0.0f ? most : -most;
              g_bhLimited++;
            }
          }

          g_bhYaw = std::remainder(g_bhYaw + d, Tau);
          VrVector3 hf = { std::sin(g_bhYaw), std::cos(g_bhYaw), 0.0f };
          eye.forward = hf;
          eye.right   = { hf.y, -hf.x, 0.0f };
        }

        g_bhHolding = hold;
        float shown = std::atan2(eye.forward.x, eye.forward.y);

        if (g_bhHave && since < 5.0f)
          g_bhShownStepMost = std::max(g_bhShownStepMost, std::fabs(std::remainder(shown - g_bhPrevShown, Tau)) / D2R);

        g_bhPrevShown = shown;
        g_bhHave = true;

        if (!g_bhSaid && since >= 5.0f) {
          g_bhSaid = true;
          Logger::info(str::format("VR: Drivables boarding heading diag (first 5 s, ", g_bhCalls, " calls, ", g_bhFastCalls, " under 2 ms apart): the seat's heading from",
            " the ride's root turned at most ", g_bhRawStepMost, " deg in one call (at ", g_bhRawStepAt, " s), ", g_bhRawBig, " calls over 20 deg; the root node changed ",
            g_bhRootChanges, " times; shown at most ", g_bhShownStepMost, " deg in a call (", g_boardHeadOn ? "held: " : "not held (d3d9.vrDrivablesBoardHeadingHold off): ",
            g_bhSpikes, " calls a swing held, ", g_bhLimited, " at 90 deg/s) | the seat point's jumps: ", g_sgGlides, " glided over 0.3 s, the most ",
            g_sgJumpMost / U * 100.0f, " cm (", g_seatGlideOn ? "d3d9.vrDrivablesSeatGlide" : "not glided: d3d9.vrDrivablesSeatGlide off", ")"));
        }
      }
    }

    // 04/12 i: boarding, the eyes eased (see g_boardEaseOn)
    {
      float now = clockNow();
      float dtB = g_boardEaseAt >= 0.0f ? std::clamp(now - g_boardEaseAt, 0.0f, 0.1f) : 0.0f;
      g_boardEaseAt = now;
      bool boarding = g_boardEaseOn && !g_seatFromCache && !(g_thirdOn && g_third) && now - g_enteredAt >= 0.0f && now - g_enteredAt < 3.0f;
      bool level = !(g_tiltOn || (g_airTiltOn && g_kind == 2));
      float yawNow = std::atan2(eye.forward.x, eye.forward.y);

      if (!boarding || !g_boardEaseHave || vrLength(eye.position - g_boardEasePos) > 3.0f * U) {
        if (boarding && g_boardEaseHave)
          Logger::info(str::format("VR: Drivables boarding ease: the eyes ", vrLength(eye.position - g_boardEasePos) / U, " m from the eased place: taken at once"));

        g_boardEasePos = eye.position;
        g_boardEaseYaw = yawNow;
        g_boardEaseHave = boarding;
      } else {
        g_boardEasePos = g_boardEasePos + (eye.position - g_boardEasePos) * std::min(1.0f, dtB / 0.15f);
        g_boardGapMost = std::max(g_boardGapMost, vrLength(eye.position - g_boardEasePos));
        eye.position = g_boardEasePos;
        g_boardFrames++;

        if (level) {
          float d = std::remainder(yawNow - g_boardEaseYaw, 6.2831853f);
          float most = 3.14159265f * dtB;

          if (std::fabs(d) > most) {
            g_boardYawHeld++;
            g_boardYawHeldMost = std::max(g_boardYawHeldMost, (std::fabs(d) - most) * 57.2957795f);
            d = d > 0.0f ? most : -most;
          }

          g_boardEaseYaw = g_boardEaseYaw + d;
          VrVector3 flat = { std::sin(g_boardEaseYaw), std::cos(g_boardEaseYaw), 0.0f };
          eye.forward = flat;
          eye.up      = { 0.0f, 0.0f, 1.0f };
          eye.right   = { flat.y, -flat.x, 0.0f };
        }
      }

      if (!boarding && !g_boardSaid && now - g_enteredAt >= 3.0f) {
        g_boardSaid = true;
        Logger::info(str::format("VR: Drivables boarding ease: over the first 3 s ", g_boardFrames, " frames eased; the eyes at most ", g_boardGapMost / U * 100.0f,
          " cm behind the seat point, the heading held back in ", g_boardYawHeld, " frames (at most ", g_boardYawHeldMost, " deg past the 180 deg/s) (d3d9.vrDrivablesBoardingEase)"));
      }
    }

    // 03/12 b (code review: the eyes jumped from the on-foot camera to the seat as the provider started): glided in over 0.5 s
    {
      float now = clockNow();

      if (g_seatStartAt < 0.0f)
        g_seatStartAt = now;

      float t = (now - g_seatStartAt) / 0.5f;

      if (g_entryGlide && t < 1.0f && vrLength(g_entryFrom - eye.position) < 6.0f * U) {
        float s = t * t * (3.0f - 2.0f * t);
        eye.position = g_entryFrom + (eye.position - g_entryFrom) * s;
      } else if (g_entryGlide && t >= 1.0f) {
        g_entryGlide = false;
      }

      // 06/12 (user: "mounting the horse: the camera moves, goes inside the body"; the 060446 session, the saddle horse, L25692-L25838: the eyes
      // rode up 2.55 m from the mount's lift, then sat on the mod's rider's LIVE head through its climbing clip ('seat live from head' in the
      // riding lines at 0.01 / 0.5 / 2.0 s, the head 7.6-23 cm from the seat's eyes), the seat point jumping 13 times up to 53 cm (glided 0.3 s
      // each), fixed only 4.05 s after boarding (L25825), while our copied body was drawn round them (the 'Body seat diag' root 107 cm ahead
      // and 20 down, then 2.1 m up)): on a mount the eyes are HELD where they were on foot (kept in the mount's frame: it may turn or walk)
      // with our body and first-person arms hidden, until the seat is fixed (or the mount goes over 1 m/s, or 6.5 s), then placed on the seat
      // once, eased over 0.4 s (d3d9.vrDrivablesMountHoldView)
      {
        float nowM = clockNow();
        float sinceM = nowM - g_enteredAt;
        bool firstPerson = !(g_thirdOn && g_third);

        if (!g_moTried && g_kind == 4 && g_moHoldOn && sinceM >= 0.0f && sinceM < 1.0f && firstPerson) {
          g_moTried = true;
          VrVector3 from = g_lastFootEyeHave && vrLength(g_lastFootEye - eye.position) < 6.0f * U ? g_lastFootEye : eye.position;
          g_moLocal = toLocal(f, from);
          g_moState = 1;
          g_moStartAt = nowM;
          g_entryGlide = false;
          Logger::info(str::format("VR: Drivables mount: boarding: the eyes HELD where they were on foot (", vrLength(from - eye.position) / U * 100.0f,
            " cm from the seat's eyes now, ", (eye.position.z - from.z) / U * 100.0f, " cm under them), the body and the arms hidden until the rider sits",
            " (d3d9.vrDrivablesMountHoldView)"));
        }

        if (g_moState == 1) {
          bool fixed = g_seatFixed && sinceM >= 0.3f;
          bool moving = g_measuredSpeed > 1.0f;

          if (fixed || moving || sinceM > 6.5f || !firstPerson || g_kind != 4) {
            g_moState = 2;
            g_moEndAt = nowM;
            Logger::info(str::format("VR: Drivables mount: the eyes PLACED on the seat after ", sinceM, " s (", fixed ? "the seat fixed" : moving ? "the mount over 1 m/s"
              : !firstPerson ? "our third person" : "6.5 s", "): ", vrLength(toWorld(f, g_moLocal) - eye.position) / U * 100.0f, " cm, eased over 0.4 s; the seat point ",
              cm(g_seatLocal), " (", g_seatFrom, ")"));
          } else {
            eye.position = toWorld(f, g_moLocal);

            // the boarding's proof: the mod's rider's head (climbing) against the held eyes, every 0.5 s
            if (nowM >= g_moDiagNext) {
              g_moDiagNext = nowM + 0.5f;
              VrVector3 headNow;
              VrVector3 seatNow = seatUsedLocal();
              float moved = g_moDiagSeatHave ? vrLength(seatNow - g_moDiagSeat) / U * 100.0f : 0.0f;
              g_moDiagSeat = seatNow;
              g_moDiagSeatHave = true;
              Logger::info(str::format("VR: Drivables mount body: ", sinceM, " s after boarding (eyes held, our body hidden): the mod's rider's head ",
                headWorld(headNow) ? str::format(vrLength(headNow - eye.position) / U * 100.0f, " cm from the eyes") : std::string("not found"),
                "; the seat point ", cm(seatNow), " cm (", g_seatFixed ? "fixed" : "live", ", from ", g_seatFrom, "), moved ", moved, " cm since the last line"));
            }
          }
        }

        if (g_moState == 2) {
          float t = (nowM - g_moEndAt) / 0.4f;

          if (t >= 1.0f || t < 0.0f || !firstPerson) {
            g_moState = 0;
          } else {
            VrVector3 held = toWorld(f, g_moLocal);
            eye.position = held + (eye.position - held) * (t * t * (3.0f - 2.0f * t));
          }
        }
      }

      g_lastSeatEye = eye.position;
      g_lastSeatEyeHave = true;
    }

    third = g_thirdOn && g_third;

    // 03/12 d: in a turret ride seen from behind, the chase follows where the turret points (the mod lays it through its camera)
    if (third && g_turretRide) {
      VrVector3 tf;
      float yaw = 0.0f;

      if (turretYaw(root, f, tf, yaw)) {
        VrVector3 flat = { tf.x, tf.y, 0.0f };
        float l = std::hypot(flat.x, flat.y);

        if (l > 1e-3f) {
          flat = flat * (1.0f / l);
          eye.forward = flat;
          eye.up = { 0.0f, 0.0f, 1.0f };
          eye.right = { flat.y, -flat.x, 0.0f };
        }
      }
    }
    return true;
  }


  // 03/12 (user: comfort in vehicles; vr_ride_comfort.cpp's horizon lock): the ride's own full frame (its forward with pitch, its up with
  // roll), whether it flies, and what the old keys ask: d3d9.vrDrivablesTilt True = 0 % level for ground rides, d3d9.vrDrivablesAirTilt
  // False = 100 % level for aircraft (-1: neither, the horizon's own setting rules)
  bool vrDrivablesRideFrame(VrVector3& forward, VrVector3& up, bool& air, int& legacyLevel) {
    legacyLevel = -1;
    air = false;

    if (!g_on || !g_seatEyesOn || g_kind == 0 || !g_seatHave || !rideValid())
      return false;

    uintptr_t root = reference3D(g_ref);

    if (!root)
      return false;

    Frame f = frameOf(root);
    float xl = vrLength(f.x), yl = vrLength(f.y), zl = vrLength(f.z);

    if (!(xl > 0.5f && xl < 2.0f && yl > 0.5f && yl < 2.0f && zl > 0.5f && zl < 2.0f))
      return false;

    f.x = f.x * (1.0f / xl);
    f.y = f.y * (1.0f / yl);
    f.z = f.z * (1.0f / zl);
    VrVector3 fw = f.x * g_fwdLocal.x + f.y * g_fwdLocal.y;
    float fl = vrLength(fw);

    if (fl < 1e-3f)
      return false;

    fw = fw * (1.0f / fl);
    VrVector3 u = f.z - fw * vrDot(f.z, fw);
    float ul = vrLength(u);
    forward = fw;
    up = ul > 1e-3f ? u * (1.0f / ul) : f.z;
    air = g_kind == 2;

    if (!air && g_tiltOn)
      legacyLevel = 0;
    else if (air && !g_airTiltOn)
      legacyLevel = 100;

    return true;
  }


  bool vrDrivablesFlying() {
    return g_on && g_kind == 2;
  }


  // 03/12 (user: "a MARK button: when I see something wrong I press it and the log gets a block with everything"): this ride's
  // state as one-line entries for the renderer's MARK block (only reads; the globals are the main loop's, read as they are now)
  void vrDrivablesLogState(const char* prefix) {
    const float now = clockNow();
    auto v3 = [] (const VrVector3& v) { return str::format(int(v.x), " ", int(v.y), " ", int(v.z)); };

    if (!g_on) {
      Logger::info(str::format(prefix, "Drivables: off (d3d9.vrDrivables)"));
      return;
    }

    if (g_kind == 0) {
      Logger::info(str::format(prefix, "Drivables: no ride (mod ", g_boot == Boot::Waiting ? "not looked for yet" : g_boot == Boot::Absent ? "not loaded" : "loaded",
        "), left one ", now - g_leftAt < 1000.0f ? str::format(now - g_leftAt, " s ago") : std::string("never"), g_exitHolding ? ", the body held back (exit clip)" : ""));
      return;
    }

    Logger::info(str::format(prefix, "Drivables: ride ", std::hex, g_refId, " base ", g_baseId, std::dec, " kind ", g_kind, " (", kindName(g_kind), "), airborne ", g_airborne,
      ", speed ", g_speed, " (DrvState) / ", g_measuredSpeed, " m/s measured, in it ", now - g_enteredAt, " s; profile ",
      g_profile ? str::format("[", g_profile->section, "] class '", g_profile->cls, "' route '", g_profile->route, "'", g_profile->standing ? " standing" : "")
                : std::string("none (not in the mod's INI)")));
    Logger::info(str::format(prefix, "Drivables seat: ", g_seatHave ? "have" : "NONE", g_seatFixed ? " fixed" : " live", g_seatFromCache ? " (from the cache)" : "",
      " at ", v3(g_seatLocal), " (ride's frame, units) from ", g_seatFrom, "; drifts ", g_driftCount, ", standing ", g_standing ? 1 : 0,
      g_feetHave ? str::format(" feet ", v3(g_feetLocal)) : std::string(), "; forward ", g_fwdLocal.x, " ", g_fwdLocal.y, " ", g_fwdLocal.z, " (", g_fwdKnown ? "known" : "NOT known",
      ", ", g_fwdFrom, "), yaw rate ", g_yawRate, "; chase ", g_third ? "ON" : "off", " (back ", g_chaseBack, " m, over ", g_chaseOver, " m), hull ", g_hullRadius / U, " m"));

    std::string grips;

    for (int h = 0; h < 2; h++)
      grips += str::format(h ? "; R " : "L ", g_gripName[h] ? g_gripName[h] : "-", g_gripPinned[h] ? " PINNED " : " free ", int(g_gripDist[h] * 100.0f / U), " cm");

    std::string keys;

    for (int i = 0; i < int(Key::Count); i++)
      if (g_keyDown[i])
        keys += str::format(keys.empty() ? "" : ", ", g_keyActions[i].name, " (", g_keyActions[i].code, ")");

    for (int c = 0; c < 2; c++)
      if (g_moveDown[c])
        keys += str::format(keys.empty() ? "" : ", ", c == 0 ? "MoveForward (" : "MoveBack (", g_moveKey[c], ")");

    Logger::info(str::format(prefix, "Drivables hands: ", grips, " (grip root ", std::hex, g_gripRoot, std::dec, "); keys held by FNVVR: ", keys.empty() ? std::string("none") : keys,
      "; X ", g_xWas ? "held" : "up", g_exitHolding ? "; the body held back (exit clip)" : ""));

    // 04/12 f: the bike's mod rider (d3d9.vrDrivablesBikeModRider)
    if (bikeRoute()) {
      int32_t type = -1;
      bool weapon = VrWeaponDrawn::equippedWeapon(type) != nullptr;
      Logger::info(str::format(prefix, "Drivables bike: the mod's rider in our first person ", g_bikeRiderSaid == 1 ? "YES" : "no", " (key ", g_bikeRiderOn ? "on" : "off",
        ", chase ", g_third ? "ON" : "off", "), the right arm ", g_bikeGunSaid == 1 ? "FREE (a weapon out)" : "on the bar", "; weapon out ", VrWeaponDrawn::weaponOut() ? 1 : 0,
        ", equipped ", weapon ? str::format("yes (animation type ", type, ")") : std::string("none"), "; the left hand kept on the bar within ", g_bikeLeftBarCm,
        " cm with a weapon out; the mod's {Fire} with the trigger ", g_bikeFireLmbOn ? "on" : "off", "; fire lines so far ", g_fireLines));
      Logger::info(str::format(prefix, "Drivables bike body (last frame, vr_body): the spine leaned ", g_bikeLeanCm, " cm, the head then ", g_bikeHeadGapCm,
        " cm from its place under the eyes; the mod's hands from their grips before our reach L ", g_bikeHandGap[0][0], " R ", g_bikeHandGap[1][0], " cm, after L ",
        g_bikeHandGap[0][1], " R ", g_bikeHandGap[1][1], " cm (-1 = not reached: a weapon out, our arms)"));
      // 05/12: the hands' turn and the arms (last frame)
      auto handNote = [&] (int h) {
        return str::format(h ? "R" : "L", ": from its grip before the lean ", g_bikeHandNote[h][5], " cm, the lean turned the hand ", g_bikeHandNote[h][0],
          " deg, the wrist off the mod's ", g_bikeHandNote[h][1], " deg, the arm's need ", g_bikeHandNote[h][2], " x its length, the elbow the mod's ",
          g_bikeHandNote[h][3], " -> ours ", g_bikeHandNote[h][4], " deg");
      };
      Logger::info(str::format(prefix, "Drivables bike hands (last frame, vr_body): the spine's lean tilt ", g_bikeTiltNote, " deg; the hand's turn ",
        g_bikeHandFromBikeOn ? "the mod's on the grip" : "the leaned one", " (d3d9.vrDrivablesBikeHandFromBike) | ", handNote(0), " | ", handNote(1)));
    }

    // 04/12 h: a mount's head against the eyes (d3d9.vrDrivablesMountHeadHideCm / MountSeatAtRest)
    if (g_kind == 4) {
      Logger::info(str::format(prefix, "Drivables mount head (last frame): the mount's head ", g_mhLastHead, " cm from the eyes, its Bip01 Neck2 ", g_mhLastNeck,
        " cm (-1 = not measured); ", g_mhHiddenCount, " bone(s) drawn shrunk now (nearer than ", g_mountHeadHideCm, " cm); the seat point ", cm(g_seatLocal),
        " cm from ", g_seatFrom, "; the rider's neck at rest ", g_neckRestHave ? cm(g_neckRestLocal) : std::string("not taken yet"), " (SeatAtRest ",
        g_mountSeatRestOn ? "on" : "off", ")"));
    }
  }

}
