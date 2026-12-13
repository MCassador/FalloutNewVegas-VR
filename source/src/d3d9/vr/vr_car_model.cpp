// 29/11 (user: "importa esse carro igual fez para os avioes, porem e um carro"): see vr_car_model.h. The same runtime swap as the
// airplanes on the P-51 (vr_aircraft.cpp stearmanDress): our NIF copied once, hung on a node of the vehicle, the vehicle's own geometry
// culled, its nodes and collision left alone.
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string>
#include <unordered_set>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_car_model.h"
#include "vr_own_car.h"
#include "vr_crash_log.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "vr_options_menu.h"
#include "vr_nvse.h"

namespace dxvk {

  // vr_warthog_diag.cpp: the wheel as the hands turn it (degrees, anticlockwise as the driver sees it; 0 not held) and its full lock
  bool vrWarthogWheelTurn(float& degrees, float& fullLock);

  namespace {

    using ObjectUpdateFn = void  (__fastcall*)(uintptr_t object, void* unused, void* updateData);
    using LoadFn   = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using CloneFn  = void* (__thiscall*)(void* object, void* process);
    using InitFn   = void  (__thiscall*)(void* process, float scale);
    using FreeFn   = void  (__thiscall*)(void* process);
    using AttachFn = void  (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using DetachFn = void  (__thiscall*)(void* node, void* child);

    constexpr uint32_t  Depth = 40;
    constexpr uintptr_t CodeFirst = 0x00401000, CodeEnd = 0x00FE0000;
    // Skeleton.nif of the Halo Warthog: WHBodyLift 7.5 units over Body (the car's ground), identity rotation; ours hung 7.5 down
    constexpr float     BodyLiftRest = 7.5f;
    constexpr float     WheelRadiusUnits = 0.336f * 70.0f;   // barbie_exportar.py: the wheels' radius 0.336 m
    constexpr float     FrontSteerMost = 30.0f;              // degrees of the front wheels at full lock

    bool        g_on = true;            // d3d9.vrCarModel

    // 30/11: one row per model of the VR menu's 'Warthog: modelo' (1 the Barbie car, 2 the buggy): its nodes' prefix, its wheels' radii
    // (front, rear; from barbie_exportar.py / buggy_exportar.py), the top of its glass / roll cage (m, for the eye-height log), its size
    // and its seat point's offsets (keys)
    struct CarKind {
      const char* name;
      const char* prefix;
      float       radiusFront, radiusRear;
      float       topM;
      float       scale, seatForward, seatUp;
      float       floorM;                       // 30/11: the floor under the driver's feet (m, unscaled)
      float       thighDeg, shinDeg, reclineDeg; // 30/11: the seated legs (thighs up, shins forward) and the back leaned
      // engine loops (paths as the SOUN keeps them, under Data\Sound\): idle, low revs, high revs
      const char* sound[3];
    };
    CarKind g_kinds[3] = {
      { "Warthog", "", 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, { nullptr, nullptr, nullptr } },
      // the Barbie car: its floor 0.205 m (barbie_exportar.py profile), seat cushion 0.498 m
      { "Barbie car", "Barbie", 0.336f, 0.336f, 1.215f, 1.25f, -0.10f, 0.10f, 0.205f, 10.0f, 50.0f, 12.0f,
        { "fx\\obj\\generator\\obj_generator_02_lp.wav", "fx\\codex\\p51flight\\engine_run.wav", "fx\\codex\\p51flight\\engine_run.wav" } },
      // the buggy: its floor 0.27 m by the seat's front (buggy_piso.py), cushion 0.384 m, the wheel 0.345 m ahead of the hip: 1.3 x and 22 cm
      // back (30/11, the 3dc7 test) put the wheel 0.67 m ahead of the hip as in the Barbie car; the legs out under the dash
      // 30/11 etapa 6 (patch_car_model_6.py): 1.15 x, the pelvis 10 cm ahead of the bucket's back and 9 cm over its bottom, a chair's pose
      { "buggy", "Buggy", 0.386f, 0.408f, 1.432f, 1.15f, -0.056f, 0.09f, 0.27f, 15.0f, 45.0f, 28.0f,
        { "fx\\wpn\\chainsaw\\wpn_chainsaw_idle_lp.wav", "fx\\wpn\\chainsaw\\wpn_chainsaw_loop_lpm_mono.wav", "fx\\wpn\\chainsaw\\wpn_chainsaw_loop_lpm_mono.wav" } },
    };
    uint32_t    g_kind = 1;             // the model worn (its row)
    float       g_spinRear = 0.0f;
    bool        g_soundsOn = true;      // d3d9.vrCarModelSounds
    float       g_modelScale = 1.25f;   // d3d9.vrCarModelScale (29/11 user: "muito pequeno, aumenta um pouco"), about its ground origin
    float       g_seatForward = -0.10f; // d3d9.vrCarModelSeatForward (m, the seat point moved along the car)
    // 29/11 stage 18: BarbieDriverSeat is the cushion's TOP (barbie_exportar.py: almofada_z 0.498 m), the pelvis (hip joints) sits ~10 cm
    // over it: +0.10 (was -0.05: the pelvis 5 cm INTO the cushion, the eyes 15 cm low); both offsets in world metres (not scaled)
    float       g_seatUp      = 0.10f;  // d3d9.vrCarModelSeatUp
    constexpr float WindshieldTopM = 1.215f;   // barbie_exportar arrays: the glass ahead of the driver, z 0.903 .. 1.215 m (unscaled)

    const char* g_path = nullptr;       // the model worn (nullptr: the Warthog itself)
    void*       g_node = nullptr;
    void*       g_parentHeld = nullptr; // the WHBodyLift ours hangs on, held by us while ours is on it
    bool        g_failed = false;
    bool        g_active = false;
    uintptr_t   g_root = 0;             // the Warthog's root ours was put on
    uintptr_t   g_liftOf = 0, g_liftNode = 0;   // stage 28 (item 1): WHBodyLift, found once per Warthog 3D (was a function static)
    uintptr_t   g_seat = 0, g_wheel = 0, g_rim = 0, g_tyre[4] = { 0, 0, 0, 0 };
    float       g_seatRest[3] = { }, g_wheelRest[9] = { };
    bool        g_restRead = false;
    std::unordered_set<uintptr_t> g_culled;   // the Warthog's geometry culled by us (not by the game)
    float       g_hideWait = 0.0f;
    float       g_spin = 0.0f;
    bool        g_haveLast = false;
    VrVector3   g_last = { };
    float       g_logIn = 0.0f;
    // stage 2: our car's rotation in WHBodyLift's frame (measured), the ground fit, the travel check
    bool        g_groundOn = true;      // d3d9.vrCarModelGroundFit
    float       g_orient[9] = { 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f };   // Skeleton.nif: under 'Base' +X forward, +Y left
    bool        g_orientMeasured = false;
    float       g_groundFit = 0.0f;     // units added to our height in WHBodyLift's frame
    uintptr_t   g_whWheel[4] = { 0, 0, 0, 0 };
    float       g_travelIn = 0.0f;
    VrVector3   g_travelFrom = { };
    bool        g_travelHave = false;
    constexpr float WarthogWheelRadius = 40.54f;   // Skeleton.nif: WHTreadFL 40.54 units over WheelFL

    template<typename T>
    T readField(uintptr_t base, uintptr_t offset) {
      T value = { };
      if (base && VrGameMemory::readable(base + offset, sizeof(T)))
        std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));
      return value;
    }

    template<typename Fn>
    Fn method(void* object, uintptr_t slot) {
      uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(object);
      return reinterpret_cast<Fn>(*reinterpret_cast<const uintptr_t*>(vtable + slot));
    }

    void* cloneModel(const char* path) {
      void* loader = *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton);
      vrCrashTrace("load model", path);
      void* cached = loader ? reinterpret_cast<LoadFn>(VrGame::ModelLoaderLoadFile)(loader, path, 0, 1, 0, 0, 0) : nullptr;

      if (!cached)
        return nullptr;

      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<InitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = reinterpret_cast<CloneFn>(VrGame::ObjectClone)(cached, process);
      reinterpret_cast<FreeFn>(VrGame::CloningProcessDestruct)(process);
      return copy;
    }

    void update(uintptr_t node) {
      uint8_t data[VrGame::UpdateDataSize + 12] = { };
      reinterpret_cast<ObjectUpdateFn>(VrGame::ObjectUpdate)(node, nullptr, data);
    }

    void setCulled(uintptr_t object, bool culled) {
      uint32_t flags = readField<uint32_t>(object, VrGame::ObjectFlags);
      flags = culled ? (flags | VrGame::ObjectFlagAppCulled) : (flags & ~VrGame::ObjectFlagAppCulled);
      std::memcpy(reinterpret_cast<void*>(object + VrGame::ObjectFlags), &flags, sizeof(flags));
    }

    bool isGeometry(uintptr_t object) {
      uintptr_t table = readField<uintptr_t>(object, 0);
      uintptr_t asGeometry = table && VrGameMemory::readable(table + VrGame::ObjectGetAsGeometrySlot, 4)
        ? readField<uintptr_t>(table, VrGame::ObjectGetAsGeometrySlot) : 0;

      if (asGeometry < CodeFirst || asGeometry >= CodeEnd)
        return false;

      return reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(asGeometry)(object, nullptr) != 0;
    }

    // The Warthog's geometry culled (hide) or the pieces we culled shown again; ours skipped. Returns how many were changed
    uint32_t showWarthog(uintptr_t object, bool hide, uint32_t depth = 0) {
      if (!object || object == reinterpret_cast<uintptr_t>(g_node) || depth > Depth)
        return 0;

      if (isGeometry(object)) {
        bool culled = readField<uint32_t>(object, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled;

        if (hide && !culled) {
          setCulled(object, true);
          g_culled.insert(object);
          return 1;
        }

        if (!hide && culled && g_culled.count(object)) {
          setCulled(object, false);
          return 1;
        }

        return 0;
      }

      uintptr_t node = vrGameAsNode(object);

      if (!node)
        return 0;

      uintptr_t children = readField<uintptr_t>(node, VrGame::NodeChildren);
      uint32_t  count = readField<uint16_t>(node, VrGame::NodeChildCount);

      if (!children || !count || !VrGameMemory::readable(children, count * sizeof(uintptr_t)))
        return 0;

      uint32_t changed = 0;

      for (uint32_t i = 0; i < count; i++)
        changed += showWarthog(reinterpret_cast<const uintptr_t*>(children)[i], hide, depth + 1);

      return changed;
    }

    // Ours off the node it hangs on (if it still does), that node let go
    void takeOff(const char* why) {
      if (g_node && g_parentHeld) {
        auto node = reinterpret_cast<uintptr_t>(g_node);

        if (readField<uintptr_t>(node, VrGame::ObjectParent) == reinterpret_cast<uintptr_t>(g_parentHeld)) {
          vrCrashTrace("detach node", "vr_car_model.cpp");
          method<DetachFn>(g_parentHeld, VrGame::NodeDetachChildSlot)(g_parentHeld, g_node);
        }

        Logger::info(str::format("VR: Car model: ", g_path ? g_path : "(none)", " taken off the Warthog (", why, ")"));
      }

      vrNodeAssign(&g_parentHeld, nullptr);
    }

    // The Warthog's geometry shown again (only what we culled, only on the root we culled it on)
    void showAgain(uintptr_t root, const char* why) {
      if (g_root && g_root == root && !g_culled.empty()) {
        uint32_t n = showWarthog(root, false);
        Logger::info(str::format("VR: Car model: the Warthog's own geometry shown again: ", n, " pieces (", why, ")"));
      }

      g_culled.clear();
      g_root = 0;
    }

    void rotX(float a, float m[9]) {
      float c = std::cos(a), s = std::sin(a);
      const float r[9] = { 1.0f, 0.0f, 0.0f, 0.0f, c, -s, 0.0f, s, c };
      std::memcpy(m, r, sizeof(r));
    }

    void mul(const float a[9], const float b[9], float out[9]) {
      float r[9];

      for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++)
          r[3 * i + j] = a[3 * i] * b[j] + a[3 * i + 1] * b[3 + j] + a[3 * i + 2] * b[6 + j];

      std::memcpy(out, r, sizeof(r));
    }

    void writeRotation(uintptr_t node, const float m[9]) {
      std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), m, 9 * sizeof(float));
    }

    void findParts() {
      auto node = reinterpret_cast<uintptr_t>(g_node);
      const std::string p = g_kinds[g_kind].prefix;
      g_seat  = vrFindGameObject(node, (p + "DriverSeat").c_str(), Depth);
      g_wheel = vrFindGameObject(node, (p + "Steering").c_str(), Depth);
      g_rim   = vrFindGameObject(node, (p + "WheelRim").c_str(), Depth);
      const char* Tyres[4] = { "WheelFL", "WheelFR", "WheelRL", "WheelRR" };
      uint32_t tyres = 0;

      for (int i = 0; i < 4; i++)
        tyres += (g_tyre[i] = vrFindGameObject(node, (p + Tyres[i]).c_str(), Depth)) ? 1 : 0;

      g_restRead = g_seat && g_wheel;

      if (g_seat)
        std::memcpy(g_seatRest, reinterpret_cast<const void*>(g_seat + VrGame::ObjectLocalTranslation), sizeof(g_seatRest));

      if (g_wheel)
        std::memcpy(g_wheelRest, reinterpret_cast<const void*>(g_wheel + VrGame::ObjectLocalRotation), sizeof(g_wheelRest));

      Logger::info(str::format("VR: Car model: ", g_path, " (the ", g_kinds[g_kind].name, ") read and copied: ", p, "DriverSeat ", g_seat ? "found" : "MISSING",
        " (", g_seatRest[0] / 70.0f, " ", g_seatRest[1] / 70.0f, " ", g_seatRest[2] / 70.0f, " m: right, forward, up from the ground under its centre)",
        ", ", p, "Steering ", g_wheel ? "found" : "MISSING", ", ", p, "WheelRim ", g_rim ? "found" : "MISSING", ", wheels ", tyres, " of 4"));
    }

  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 30/11 (user: "mudar o som", each car its engine): the Warthog mod's engine loops are three SOUN forms (H4WWarthog.ini [1] rSoundIdle /
  // rSoundLow / rSoundHigh -> H4WDriveQ.rSoundIdle/Low/High; Drive.gek plays them on the car once at the engine's start and moves their
  // pitch (trait 2) and volume (trait 3) each frame from the RPM). d3d9.vrCarModelSounds: with another car worn their files are swapped
  // by JIP's SetSoundSourceFile (the originals read once with GetSoundSourceFile and given back with the Warthog); a loop already playing
  // on the car is stopped and played again so the new file is heard at once. Polled each second until it takes (the quest's refs are set
  // by the mod's Controller when the Warthog is first driven). Log 'VR: Car model: engine sound'.
  namespace {
    void*       g_soundRead = nullptr;
    bool        g_soundReadTried = false;
    std::string g_soundOriginal[3];
    bool        g_soundHaveOriginal = false;
    void*       g_soundSet[3] = { nullptr, nullptr, nullptr };
    bool        g_soundSetTried[3] = { false, false, false };
    int         g_soundApplied = -1;   // the row whose files are on the forms now (-1 not yet / unknown: the Warthog's own)
    float       g_soundWait = 0.0f;
    bool        g_soundSaidWait = false;

    constexpr const char* SoundRefs =
      "let wqA := H4WDriveQ.rSoundIdle\nlet wqB := H4WDriveQ.rSoundLow\nlet wqC := H4WDriveQ.rSoundHigh\n"
      "if eval (IsFormValid wqA) == 0 || (IsFormValid wqB) == 0 || (IsFormValid wqC) == 0\nlet wqS := \"none\"\nSetFunctionValue wqS\nreturn\nendif\n";
    constexpr const char* SoundReadBack =
      "let wqX := GetSoundSourceFile wqA\nlet wqY := GetSoundSourceFile wqB\nlet wqZ := GetSoundSourceFile wqC\n"
      "let wqS := sv_Construct \"%z|%z|%z\" wqX wqY wqZ\nSetFunctionValue wqS\nEnd\n";
    constexpr const char* SoundHead =
      "ref rWho\nref wqA\nref wqB\nref wqC\nref wqCar\nstring_var wqS\nstring_var wqX\nstring_var wqY\nstring_var wqZ\nBegin Function { rWho }\n";

    bool splitThree(const std::string& text, std::string out[3]) {
      size_t a = text.find('|'), b = a == std::string::npos ? a : text.find('|', a + 1);

      if (b == std::string::npos)
        return false;

      out[0] = text.substr(0, a);
      out[1] = text.substr(a + 1, b - a - 1);
      out[2] = text.substr(b + 1);
      return !out[0].empty() && !out[1].empty() && !out[2].empty();
    }

    // The files the row 'kind' wants on the three forms (the Warthog: its originals)
    bool soundFiles(uint32_t kind, std::string out[3]) {
      for (int i = 0; i < 3; i++) {
        if (kind == 0) {
          out[i] = g_soundOriginal[i];
        } else {
          // the same prefix the originals are kept with (with or without "sound\")
          bool prefixed = g_soundOriginal[0].size() > 6 && _strnicmp(g_soundOriginal[0].c_str(), "sound\\", 6) == 0;
          out[i] = std::string(prefixed ? "sound\\" : "") + g_kinds[kind].sound[i];
        }
      }

      return true;
    }

    void carSoundsTick(float dt, uint32_t want) {
      if (!g_soundsOn && g_soundApplied <= 0)
        return;

      if (!g_soundsOn)
        want = 0;   // turned off by the key: the originals given back once

      if (int(want) == g_soundApplied || (g_soundApplied < 0 && want == 0))
        return;

      g_soundWait -= dt;

      if (g_soundWait > 0.0f)
        return;

      g_soundWait = 1.0f;

      if (!vrNvseAvailable())
        return;

      // the originals, once
      if (!g_soundHaveOriginal) {
        if (!g_soundReadTried) {
          g_soundReadTried = true;
          g_soundRead = vrNvseCompile((std::string(SoundHead) + SoundRefs + SoundReadBack).c_str());

          if (!g_soundRead)
            Logger::warn("VR: Car model: engine sound: the reader did NOT compile (JIP's GetSoundSourceFile?): the Warthog's sound kept");
        }

        std::string text;

        if (!g_soundRead || !vrNvseString(g_soundRead, reinterpret_cast<void*>(readField<uintptr_t>(VrGame::Player, 0)), text))
          return;

        if (!splitThree(text, g_soundOriginal)) {
          if (!g_soundSaidWait) {
            g_soundSaidWait = true;
            Logger::info(str::format("VR: Car model: engine sound: the Warthog's engine sounds not set yet (H4WDriveQ.rSoundIdle/Low/High: '", text,
              "'); tried again each second (they are set when the Warthog is first driven)"));
          }

          return;
        }

        g_soundHaveOriginal = true;
        Logger::info(str::format("VR: Car model: engine sound: the Warthog's own: idle '", g_soundOriginal[0], "', low '", g_soundOriginal[1], "', high '",
          g_soundOriginal[2], "'"));
      }

      std::string files[3];
      soundFiles(want, files);

      if (!g_soundSetTried[want]) {
        g_soundSetTried[want] = true;
        std::string text = std::string(SoundHead) + SoundRefs;
        const char* Refs[3] = { "wqA", "wqB", "wqC" };

        for (int i = 0; i < 3; i++)
          text += str::format("SetSoundSourceFile ", Refs[i], " \"", files[i], "\"\n");

        text += "let wqCar := GetFormFromMod \"Halo4Warthog.esp\" \"801\"\n";

        for (int i = 0; i < 3; i++)
          text += str::format("if eval (IsSoundPlaying ", Refs[i], " wqCar)\nStopSoundAlt ", Refs[i], " wqCar\nwqCar.PlaySound3D ", Refs[i], "\nendif\n");

        text += SoundReadBack;
        g_soundSet[want] = vrNvseCompile(text.c_str());

        if (!g_soundSet[want])
          Logger::warn(str::format("VR: Car model: engine sound: the setter for the ", g_kinds[want].name, " did NOT compile: its sound not changed"));
      }

      std::string now;

      if (!g_soundSet[want] || !vrNvseString(g_soundSet[want], reinterpret_cast<void*>(readField<uintptr_t>(VrGame::Player, 0)), now) || now == "none")
        return;

      g_soundApplied = int(want);
      Logger::info(str::format("VR: Car model: engine sound: the ", g_kinds[want].name, "'s on the Warthog's engine forms: now '", now,
        "' (d3d9.vrCarModelSounds ", g_soundsOn ? "on" : "off", ")"));
    }
  }


  void vrCarModelBuggyConfigure(float scale, float seatForward, float seatUp, bool sounds) {
    g_kinds[2].scale       = std::clamp(scale, 0.5f, 3.0f);
    g_kinds[2].seatForward = std::clamp(seatForward, -0.6f, 0.6f);
    g_kinds[2].seatUp      = std::clamp(seatUp, -0.4f, 0.4f);
    g_soundsOn = sounds;
    Logger::info(str::format("VR: Car model: the buggy: d3d9.vrCarModelBuggyScale ", g_kinds[2].scale, ", its seat point moved ", g_kinds[2].seatForward * 100.0f,
      " cm forward and ", g_kinds[2].seatUp * 100.0f, " cm up (d3d9.vrCarModelBuggySeatForward / SeatUp); d3d9.vrCarModelSounds ", sounds ? "on" : "off",
      " (each car its own engine sound)"));
  }


  void vrCarModelScaleConfigure(float scale) {
    g_modelScale = std::clamp(scale, 0.5f, 3.0f);
    g_kinds[1].scale = g_modelScale;
    Logger::info(str::format("VR: Car model: d3d9.vrCarModelScale ", g_modelScale, " (the car drawn this much larger, its seat, wheel and tyres with it; "
      "its wheels kept on the ground by the ground fit)"));
  }


  void vrCarModelGroundConfigure(bool on) {
    g_groundOn = on;
    Logger::info(str::format("VR: Car model: d3d9.vrCarModelGroundFit ", on ? "on" : "off", " (our wheels' bottoms put where the Warthog's own wheels touch)"));
  }


  void vrCarModelConfigure(bool on, float seatForward, float seatUp) {
    g_on = on;
    g_seatForward = std::clamp(seatForward, -0.6f, 0.6f);
    g_seatUp      = std::clamp(seatUp, -0.4f, 0.4f);
    g_kinds[1].seatForward = g_seatForward;   // 30/11: these keys are the Barbie car's
    g_kinds[1].seatUp      = g_seatUp;
    Logger::info(str::format("VR: Car model: d3d9.vrCarModel ", on ? "on" : "off", " (the VR menu's 'Warthog: modelo' picks the car), the seat point moved ",
      g_seatForward * 100.0f, " cm forward and ", g_seatUp * 100.0f, " cm up (d3d9.vrCarModelSeatForward / SeatUp)"));
  }


  // ------------------------------------------------------------------------------------------------------------------------------
  // 30/11 (user: smoother driving; the c097 log): with the Barbie car worn the game thread's step 'NonRenderSafeAI: ThreadProcessInput'
  // (0x0086F7E0..0x0086F823: Interface::SetPickDistance and ThreadProcessSecondaryInput 0x00703490 -> InterfaceManager::RefreshActivateREFR
  // 0x0070BC20) took 1.80-2.02 ms a frame (the main loop's steps at L3303/L3723) against 0.02-0.04 ms with the Warthog drawn as itself
  // (L4110 on); its spikes stop the frame the model was taken off (L3690). The game's thread sampled in it: FalloutNV 0x00E9A607 =
  // NiCollisionTraversals::FindIntersectionsTriShapeFastPath (a NiPick's ray against every triangle of a shape): the activation's NiPick
  // entering our car's bound from the eye inside it and testing its triangles each frame (the Warthog's own pieces are app-culled and the
  // pick skips those: 0x00E9C4A7). d3d9.vrCarModelNoPick: around that one call our model's world bound (NiBound at +0x20) is moved out of
  // the ray's way (radius 0, far centre) and put back right after (FindIntersections 0x00E9C490 tests it at 0x00EADA70 before going down;
  // the render, the update and the Havok activation pick untouched). The first 3 s after the model is hung run unhidden, for comparison;
  // 'VR: Car model: the activation pick' every 10 s: ms a frame hidden / shown.
  namespace {
    constexpr uintptr_t ActivatePickSite   = 0x0086F7E8;   // Main::UpdateNonRenderSafeAITasks: call ThreadProcessSecondaryInput
    constexpr uintptr_t ActivatePickTarget = 0x00703490;
    constexpr uintptr_t DefaultWorldBound  = 0x011F4288;   // the static NiBound of an object without its own
    bool     g_noPickOn = true;        // d3d9.vrCarModelNoPick
    bool     g_noPickHooked = false;
    double   g_hungAt = -100.0;
    double   g_pickMs[2] = { 0.0, 0.0 }, g_pickMost[2] = { 0.0, 0.0 };   // [0] hidden, [1] shown
    uint32_t g_pickCalls[2] = { 0, 0 };
    double   g_pickLogAt = 0.0;

    double clockSeconds() {
      return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    void activatePickInner();

    // 30/11 (vr_own_car.cpp): our own cars' roots hidden from the activation pick as well (their NIFs' triangles never tested there;
    // we board them by our own ray)
    void __cdecl activatePickHook() {
      uintptr_t own[4] = { };
      uint32_t ownCount = g_noPickOn ? vrOwnCarPickHide(own, 4) : 0;
      uintptr_t ownBound[4] = { };
      float ownKept[4][4] = { };

      for (uint32_t i = 0; i < ownCount; i++) {
        uintptr_t b = VrGameMemory::readable(own[i] + VrGame::ObjectWorldBound, 4) ? readField<uintptr_t>(own[i], VrGame::ObjectWorldBound) : 0;

        if (b && b != DefaultWorldBound && VrGameMemory::readable(b, 16)) {
          static const float away[4] = { 1.0e9f, 1.0e9f, 1.0e9f, 0.0f };
          ownBound[i] = b;
          std::memcpy(ownKept[i], reinterpret_cast<const void*>(b), sizeof(ownKept[i]));
          std::memcpy(reinterpret_cast<void*>(b), away, sizeof(away));
        }
      }

      activatePickInner();

      for (uint32_t i = 0; i < ownCount; i++)
        if (ownBound[i])
          std::memcpy(reinterpret_cast<void*>(ownBound[i]), ownKept[i], sizeof(ownKept[i]));
    }

    void activatePickInner() {
      using Fn = void (__cdecl*)();
      uintptr_t node = reinterpret_cast<uintptr_t>(g_node);
      bool worn = g_active && node;

      if (!worn) {
        reinterpret_cast<Fn>(ActivatePickTarget)();
        return;
      }

      double now = clockSeconds();
      uintptr_t bound = VrGameMemory::readable(node + VrGame::ObjectWorldBound, 4) ? readField<uintptr_t>(node, VrGame::ObjectWorldBound) : 0;
      bool hide = g_noPickOn && now - g_hungAt >= 3.0 && bound && bound != DefaultWorldBound && VrGameMemory::readable(bound, 16);
      float kept[4] = { };

      if (hide) {
        static const float away[4] = { 1.0e9f, 1.0e9f, 1.0e9f, 0.0f };
        std::memcpy(kept, reinterpret_cast<const void*>(bound), sizeof(kept));
        std::memcpy(reinterpret_cast<void*>(bound), away, sizeof(away));
      }

      auto from = std::chrono::steady_clock::now();
      reinterpret_cast<Fn>(ActivatePickTarget)();
      double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();

      if (hide)
        std::memcpy(reinterpret_cast<void*>(bound), kept, sizeof(kept));

      int i = hide ? 0 : 1;
      g_pickMs[i] += ms;
      g_pickMost[i] = std::max(g_pickMost[i], ms);
      g_pickCalls[i]++;

      if (now - g_pickLogAt >= 10.0) {
        g_pickLogAt = now;
        auto avg = [] (int k) { return g_pickCalls[k] ? g_pickMs[k] / g_pickCalls[k] : 0.0; };
        Logger::info(str::format("VR: Car model: the activation pick (ThreadProcessSecondaryInput -> RefreshActivateREFR): ", avg(0), " ms a frame (longest ",
          g_pickMost[0], ") over ", g_pickCalls[0], " frames with the model hidden from it, ", avg(1), " ms (longest ", g_pickMost[1], ") over ", g_pickCalls[1],
          " frames shown (the first 3 s after it is hung; d3d9.vrCarModelNoPick ", g_noPickOn ? "on" : "off", ")"));

        for (int k = 0; k < 2; k++) {
          g_pickMs[k] = g_pickMost[k] = 0.0;
          g_pickCalls[k] = 0;
        }
      }
    }
  }


  void vrCarModelNoPickConfigure(bool on) {
    g_noPickOn = on;

    if (on && !g_noPickHooked) {
      g_noPickHooked = VrGameMemory::redirectCall(ActivatePickSite, ActivatePickTarget, reinterpret_cast<const void*>(&activatePickHook));

      if (!g_noPickHooked) {
        Logger::warn("VR: Car model: the call 0x0086F7E8 -> 0x00703490 (the activation pick) is not the expected code (another plugin?): d3d9.vrCarModelNoPick off");
        return;
      }
    }

    Logger::info(str::format("VR: Car model: d3d9.vrCarModelNoPick ", on ? "on" : "off", " (the car model hidden from the game's activation pick, a NiPick that tested all its triangles each frame)"));
  }


  bool vrCarModelActive() {
    return g_active;
  }


  // stage 18: world heights (game units) of the cushion's top, the windshield's top and the wheel's centre, the car taken as level
  bool vrCarModelHeights(float& cushion, float& screenTop, float& wheelCentre) {
    if (!g_active || !g_seat || !g_wheel || !g_node)
      return false;

    uintptr_t node = reinterpret_cast<uintptr_t>(g_node);
    float ws = readField<float>(node, VrGame::ObjectWorldScale);
    cushion     = readField<VrVector3>(g_seat, VrGame::ObjectWorldTranslation).z - g_kinds[g_kind].seatUp * VrGameUnitsPerMetre;
    screenTop   = readField<VrVector3>(node, VrGame::ObjectWorldTranslation).z + g_kinds[g_kind].topM * 70.0f * ws;
    wheelCentre = readField<VrVector3>(g_wheel, VrGame::ObjectWorldTranslation).z;
    return std::isfinite(cushion) && std::isfinite(screenTop) && std::isfinite(wheelCentre);
  }


  // 30/11: the worn model's seated legs (degrees) and its floor's world height (game units)
  bool vrCarModelSeatPose(float& thighDeg, float& shinDeg, float& reclineDeg, float& floorZ) {
    if (vrOwnCarSeatPose(thighDeg, shinDeg, reclineDeg, floorZ))   // 30/11: our own car's seat (vr_own_car.cpp)
      return true;

    if (!g_active || !g_node || g_kind < 1 || g_kind > 2)
      return false;

    const CarKind& kind = g_kinds[g_kind];
    uintptr_t node = reinterpret_cast<uintptr_t>(g_node);
    thighDeg = kind.thighDeg;
    shinDeg = kind.shinDeg;
    reclineDeg = kind.reclineDeg;
    floorZ = readField<VrVector3>(node, VrGame::ObjectWorldTranslation).z + kind.floorM * 70.0f * readField<float>(node, VrGame::ObjectWorldScale);
    return std::isfinite(floorZ);
  }


  uintptr_t vrCarModelSeatNode() {
    return g_active ? g_seat : 0;
  }


  uintptr_t vrCarModelWheelNode() {
    return g_active ? g_wheel : 0;
  }


  uintptr_t vrCarModelWheelRim() {
    return g_active ? g_rim : 0;
  }


  namespace {
    bool liftUnder(uintptr_t node, uintptr_t root) {
      for (int i = 0; node && i < 24; i++) {
        if (node == root)
          return true;

        if (!VrGameMemory::readable(node + VrGame::ObjectParent, sizeof(uintptr_t)))
          return false;

        node = *reinterpret_cast<const uintptr_t*>(node + VrGame::ObjectParent);
      }

      return false;
    }
  }


  // stage 28 (items 1, 4): a load: no pointer into the old Warthog's 3D kept (ours is taken off its node on the next frame in game)
  void vrCarModelLoading() {
    g_liftOf = g_liftNode = 0;
    g_root = 0;
  }


  void vrCarModelTick(float dt, uintptr_t carRoot) {
    const char* path = g_on ? vrOptionsCarModelPath() : nullptr;
    // 30/11: each model its own engine sound (the Warthog's own given back with the Warthog)
    carSoundsTick(dt, path ? std::min(vrOptionsCarModelIndex(), 2u) : 0u);

    // Another model chosen (or the Warthog itself): the one worn taken off, the Warthog shown again
    if (path != g_path) {
      g_active = false;
      takeOff("another model chosen in the VR menu");
      showAgain(carRoot, "another model chosen");

      if (g_node)
        vrNodeAssign(&g_node, nullptr);

      g_seat = g_wheel = g_rim = 0;
      std::fill(std::begin(g_tyre), std::end(g_tyre), uintptr_t(0));
      Logger::info(str::format("VR: Car model: the Warthog drawn as ", path ? path : "itself (the Warthog)"));
      g_path   = path;
      g_kind   = path ? std::clamp(vrOptionsCarModelIndex(), 1u, 2u) : 1u;
      g_failed = false;
    }

    if (!path)
      return;

    // No Warthog loaded (or another 3D for it): off the old one, put on again when it is there
    if (!carRoot || carRoot != g_root) {
      if (g_active || g_parentHeld) {
        g_active = false;
        takeOff(!carRoot ? "the Warthog has no 3D" : "the Warthog's 3D changed");
      }

      g_culled.clear();
      g_root = 0;

      if (!carRoot) {
        g_liftOf = g_liftNode = 0;   // stage 28 (item 1)
        return;
      }
    }

    if (!g_node && !g_failed) {
      void* copy = cloneModel(path);

      if (!copy) {
        Logger::warn(str::format("VR: Car model: ", path, " was NOT read: the Warthog drawn as itself"));
        g_failed = true;
        return;
      }

      vrNodeAssign(&g_node, copy);
      vrVisitGameObjects(reinterpret_cast<uintptr_t>(g_node), Depth, [] (uintptr_t node, uint32_t) {
        uintptr_t none = 0;
        std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectCollision), &none, sizeof(none));
      });
      findParts();
    }

    if (!g_node)
      return;

    auto node = reinterpret_cast<uintptr_t>(g_node);
    // stage 28 (item 1): found again when the root changed OR the node no longer hangs under it (a 3D rebuilt at the same address)
    if (g_liftOf == carRoot && g_liftNode && !liftUnder(g_liftNode, carRoot)) {
      Logger::info("VR: Car model: WHBodyLift no longer under the Warthog's root (a new 3D at the same address): found again");
      g_liftOf = 0;
    }

    if (g_liftOf != carRoot) {
      g_liftOf   = carRoot;
      g_liftNode = vrFindGameObject(carRoot, "WHBodyLift", Depth);
    }

    uintptr_t lift = g_liftNode;

    if (!lift) {
      if (g_root != carRoot) {
        g_root = carRoot;
        Logger::warn("VR: Car model: the Warthog's WHBodyLift NOT found under its root: the Warthog drawn as itself");
      }

      g_active = false;
      return;
    }

    // Hung on WHBodyLift (once per Warthog 3D)
    if (readField<uintptr_t>(node, VrGame::ObjectParent) != lift) {
      takeOff("moved to the Warthog's current WHBodyLift");

      if (readField<uintptr_t>(node, VrGame::ObjectParent)) {
        uintptr_t none = 0;
        std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectParent), &none, sizeof(none));
      }

      vrCrashTrace("attach node", "vr_car_model.cpp");
      method<AttachFn>(reinterpret_cast<void*>(lift), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(lift), g_node, 1);
      vrNodeAssign(&g_parentHeld, reinterpret_cast<void*>(lift));

      if (readField<uintptr_t>(node, VrGame::ObjectParent) != lift) {
        Logger::warn("VR: Car model: the attach to WHBodyLift did NOT take: the Warthog drawn as itself");
        g_active = false;
        return;
      }

      VrVector3 liftLocal = readField<VrVector3>(lift, VrGame::ObjectLocalTranslation);
      Logger::info(str::format("VR: Car model: ", path, " hung on the Warthog's WHBodyLift (its local ", liftLocal.x, " ", liftLocal.y, " ", liftLocal.z,
        " units, world scale ", readField<float>(lift, VrGame::ObjectWorldScale), "), ", BodyLiftRest, " units down"));
      g_haveLast = false;
      g_logIn = 0.0f;
      g_groundFit = 0.0f;
      g_travelHave = false;
      g_hungAt = clockSeconds();   // 30/11: the activation pick runs unhidden for 3 s (d3d9.vrCarModelNoPick's comparison)

      // stage 2: which way the Warthog faces in WHBodyLift's frame, from its own driver's seat and wheel (the wheel ahead of the seat,
      // the seat on the left), snapped to the nearest axis
      {
        float r[9];
        for (int i = 0; i < 9; i++)
          r[i] = readField<float>(lift, VrGame::ObjectWorldRotation + 4 * i);
        VrVector3 t = readField<VrVector3>(lift, VrGame::ObjectWorldTranslation);
        float ls = readField<float>(lift, VrGame::ObjectWorldScale);
        ls = ls > 0.05f ? ls : 1.0f;
        auto local = [&] (uintptr_t n) {
          VrVector3 d = (readField<VrVector3>(n, VrGame::ObjectWorldTranslation) - t) * (1.0f / ls);
          return VrVector3 { r[0] * d.x + r[3] * d.y + r[6] * d.z, r[1] * d.x + r[4] * d.y + r[7] * d.z, r[2] * d.x + r[5] * d.y + r[8] * d.z };
        };
        uintptr_t whSeat  = vrFindGameObject(carRoot, "WHDriverSeat", Depth);
        uintptr_t whWheel = vrFindGameObject(carRoot, "WHB_b_steering_wheel", Depth);
        const char* WhWheels[4] = { "WheelFL", "WheelFR", "WheelRL", "WheelRR" };

        for (int i = 0; i < 4; i++)
          g_whWheel[i] = vrFindGameObject(carRoot, WhWheels[i], Depth);

        if (whSeat && whWheel) {
          VrVector3 s = local(whSeat), w = local(whWheel);
          VrVector3 f = { w.x - s.x, w.y - s.y, 0.0f };
          VrVector3 fs = std::fabs(f.x) >= std::fabs(f.y) ? VrVector3 { f.x > 0.0f ? 1.0f : -1.0f, 0.0f, 0.0f }
                                                         : VrVector3 { 0.0f, f.y > 0.0f ? 1.0f : -1.0f, 0.0f };
          VrVector3 right = { fs.y, -fs.x, 0.0f };   // forward x up
          float seatSide = s.x * right.x + s.y * right.y;   // < 0: the seat on the left
          // columns: our X (right), our Y (forward), our Z (up), in WHBodyLift's frame; row-major
          const float m[9] = { right.x, fs.x, 0.0f, right.y, fs.y, 0.0f, 0.0f, 0.0f, 1.0f };
          std::memcpy(g_orient, m, sizeof(m));
          g_orientMeasured = true;
          Logger::info(str::format("VR: Car model: axes measured in WHBodyLift's frame: WHDriverSeat ", s.x, " ", s.y, " ", s.z, ", WHB_b_steering_wheel ",
            w.x, " ", w.y, " ", w.z, " units -> seat-to-wheel ", f.x, " ", f.y, " (", std::atan2(f.y, f.x) * 57.2957795f, " degrees from +X); forward taken as ",
            fs.x, " ", fs.y, ", right ", right.x, " ", right.y, "; the seat ", seatSide < 0.0f ? "on the LEFT (as expected)" : "on the RIGHT (unexpected!)",
            " ", std::fabs(seatSide), " units off the middle; the Warthog's wheels ", (g_whWheel[0] && g_whWheel[1] && g_whWheel[2] && g_whWheel[3]) ? "found" : "MISSING"));
        } else {
          Logger::warn(str::format("VR: Car model: WHDriverSeat ", whSeat ? "found" : "MISSING", ", WHB_b_steering_wheel ", whWheel ? "found" : "MISSING",
            ": axes NOT measured, Skeleton.nif's used (forward +X, left +Y under 'Base')"));
        }
      }
    }

    // Placed: its ground at the body's ground, its real size whatever the Warthog's scale
    float scale = readField<float>(lift, VrGame::ObjectWorldScale);
    scale = scale > 0.05f && scale < 20.0f ? scale : 1.0f;
    writeRotation(node, g_orient);   // stage 2: our forward on the Warthog's forward (not identity: 'Base' turns its frame 90 degrees)
    VrVector3 at = { 0.0f, 0.0f, -BodyLiftRest + g_groundFit };
    const CarKind& kind = g_kinds[g_kind];
    float size = kind.scale / scale;   // 29/11: d3d9.vrCarModelScale (the model's origin is its ground); 30/11 per model
    std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalTranslation), &at, sizeof(at));
    std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalScale), &size, sizeof(size));
    setCulled(node, false);

    // The seat point moved by the keys (its own local frame = the car's)
    if (g_seat) {
      const float seat[3] = { g_seatRest[0], g_seatRest[1] + kind.seatForward * 70.0f / kind.scale, g_seatRest[2] + kind.seatUp * 70.0f / kind.scale };
      std::memcpy(reinterpret_cast<void*>(g_seat + VrGame::ObjectLocalTranslation), seat, sizeof(seat));
    }

    // The wheel held: the steering wheel about its column (local Y) and the front wheels about Z
    float turned = 0.0f, lock = 90.0f;
    bool held = vrWarthogWheelTurn(turned, lock);
    float steer = held ? std::clamp(turned / std::max(lock, 1.0f), -1.0f, 1.0f) : 0.0f;   // + = left (anticlockwise)

    if (g_wheel && g_restRead) {
      float a = -turned * 0.0174532925f;   // anticlockwise as the driver looks forward along +Y = a negative turn about +Y
      float c = std::cos(a), s = std::sin(a);
      const float ry[9] = { c, 0.0f, s, 0.0f, 1.0f, 0.0f, -s, 0.0f, c };
      float m[9];
      mul(g_wheelRest, ry, m);
      writeRotation(g_wheel, m);
    }

    // The wheels rolled by the car's way along its heading (a jump of more than 5 m is a teleport, not rolled)
    VrVector3 rootAt = readField<VrVector3>(carRoot, VrGame::ObjectWorldTranslation);
    // stage 2: along our car's own forward (its world Y column), as drawn
    VrVector3 fwd = { readField<float>(node, VrGame::ObjectWorldRotation + 4), readField<float>(node, VrGame::ObjectWorldRotation + 16),
                      readField<float>(node, VrGame::ObjectWorldRotation + 28) };
    float way = 0.0f;

    if (g_haveLast) {
      VrVector3 moved = rootAt - g_last;

      if (vrLength(moved) < 5.0f * VrGameUnitsPerMetre)
        way = vrDot(moved, fwd);
    }

    g_last = rootAt;
    g_haveLast = true;
    // the car is at its real size (world scale 1): a wheel's radius in the world is the modelled one
    g_spin = std::remainder(g_spin - way / (kind.radiusFront * 70.0f * kind.scale), 6.2831853f);
    g_spinRear = std::remainder(g_spinRear - way / (kind.radiusRear * 70.0f * kind.scale), 6.2831853f);
    float spin[9], spinRear[9];
    rotX(g_spin, spin);
    rotX(g_spinRear, spinRear);

    for (int i = 0; i < 4; i++) {
      if (!g_tyre[i])
        continue;

      if (i < 2) {
        float d = steer * FrontSteerMost * 0.0174532925f;
        float c = std::cos(d), s = std::sin(d);
        const float rz[9] = { c, -s, 0.0f, s, c, 0.0f, 0.0f, 0.0f, 1.0f };
        float m[9];
        mul(rz, spin, m);
        writeRotation(g_tyre[i], m);
      } else {
        writeRotation(g_tyre[i], spinRear);
      }
    }

    update(node);

    // stage 2 (d3d9.vrCarModelGroundFit): our wheels' bottoms on the Warthog's own wheels' bottoms (its suspension puts those on the
    // ground); the difference taken out over ~0.15 s, at most 1 m
    float ourBottom = 0.0f, theirBottom = 0.0f;
    bool bottoms = g_tyre[0] && g_tyre[1] && g_tyre[2] && g_tyre[3] && g_whWheel[0] && g_whWheel[1] && g_whWheel[2] && g_whWheel[3];

    if (bottoms) {
      float ls = readField<float>(lift, VrGame::ObjectWorldScale);
      ls = ls > 0.05f ? ls : 1.0f;

      for (int i = 0; i < 4; i++) {
        ourBottom   += (readField<VrVector3>(g_tyre[i], VrGame::ObjectWorldTranslation).z - (i < 2 ? kind.radiusFront : kind.radiusRear) * 70.0f * kind.scale) * 0.25f;
        theirBottom += (readField<VrVector3>(g_whWheel[i], VrGame::ObjectWorldTranslation).z - WarthogWheelRadius * ls) * 0.25f;
      }

      if (g_groundOn) {
        float k = std::min(1.0f, dt / 0.15f);
        g_groundFit = std::clamp(g_groundFit + (theirBottom - ourBottom) / ls * k, -70.0f, 70.0f);
      }
    }

    // The Warthog's own geometry culled (now, and again every 0.5 s in case the game or the mod shows it again)
    g_hideWait -= dt;

    if (g_root != carRoot || g_hideWait <= 0.0f) {
      uint32_t n = showWarthog(carRoot, true);

      if (g_root != carRoot)
        Logger::info(str::format("VR: Car model: the Warthog's own geometry hidden: ", n, " pieces culled (its nodes, collision and driving kept)"));
      else if (n)
        Logger::info(str::format("VR: Car model: ", n, " pieces of the Warthog shown again by the game: culled again"));

      g_root = carRoot;
      g_hideWait = 0.5f;
    }

    g_active = true;

    // Every 5 s while it is worn: where its seat and wheel points are (the warthog code's eyes and hands use these)
    g_logIn -= dt;

    if (g_logIn <= 0.0f) {
      g_logIn = 5.0f;
      VrVector3 seat  = g_seat  ? readField<VrVector3>(g_seat,  VrGame::ObjectWorldTranslation) : VrVector3 { };
      VrVector3 wheel = g_wheel ? readField<VrVector3>(g_wheel, VrGame::ObjectWorldTranslation) : VrVector3 { };
      VrVector3 rim   = g_rim   ? readField<VrVector3>(g_rim,   VrGame::ObjectWorldTranslation) : VrVector3 { };
      auto overGround = [&] (const VrVector3& p) { return (p.z - rootAt.z) / VrGameUnitsPerMetre; };
      Logger::info(str::format("VR: Car model: worn: seat point ", overGround(seat), " m over the Warthog's root, wheel centre ", overGround(wheel),
        " m, the wheel ", vrLength(wheel - seat) / VrGameUnitsPerMetre, " m from the seat point, its rim radius ", vrLength(rim - wheel) / VrGameUnitsPerMetre,
        " m; our world scale ", readField<float>(node, VrGame::ObjectWorldScale), "; steering ", steer, ", the wheels turned ", g_spin * 57.2957795f, " degrees"));
      Logger::info(str::format("VR: Car model: ground: our wheels' bottoms ", bottoms ? (ourBottom - theirBottom) / VrGameUnitsPerMetre * 100.0f : -999.0f,
        " cm over the Warthog's own wheels' bottoms (", bottoms ? "found" : "MISSING", "), the fit ", g_groundFit / VrGameUnitsPerMetre * 100.0f,
        " cm (d3d9.vrCarModelGroundFit ", g_groundOn ? "on" : "off", "); axes ", g_orientMeasured ? "measured" : "from Skeleton.nif"));
    }

    // stage 2: the direction of travel against our car's forward (every 5 s, when it moved more than 3 m)
    g_travelIn -= dt;

    if (!g_travelHave) {
      g_travelFrom = rootAt;
      g_travelHave = true;
      g_travelIn = 5.0f;
    } else if (g_travelIn <= 0.0f) {
      VrVector3 d = rootAt - g_travelFrom;
      d.z = 0.0f;
      float len = vrLength(d);

      if (len > 3.0f * VrGameUnitsPerMetre) {
        VrVector3 rootY = { readField<float>(carRoot, VrGame::ObjectWorldRotation + 4), readField<float>(carRoot, VrGame::ObjectWorldRotation + 16), 0.0f };
        VrVector3 ours  = { fwd.x, fwd.y, 0.0f };
        auto angle = [&] (VrVector3 a) {
          float l = vrLength(a);
          return l > 1e-3f ? std::acos(std::clamp(vrDot(a, d) / (l * len), -1.0f, 1.0f)) * 57.2957795f : -1.0f;
        };
        Logger::info(str::format("VR: Car model: travel: ", len / VrGameUnitsPerMetre, " m in 5 s; its angle to our car's forward ", angle(ours),
          " degrees, to the Warthog root's +Y ", angle(rootY), " degrees (0 forward, 180 reversing, 90 = sideways: WRONG)"));
      }

      g_travelFrom = rootAt;
      g_travelIn = 5.0f;
    }
  }

}
