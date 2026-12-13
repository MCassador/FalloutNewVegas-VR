// 06/12 (user: "the original mod" of his pictures 57-59, the power-armour helmet add-on of MODWVR): the inside of a power armour helmet
// around the eyes. Its behaviour reimplemented in our code (study: C:\src\fnv-re\pahelmet-analise.md); its meshes / textures are his own
// local files, never ours to ship. See vr_pa_helmet.h.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_aircraft.h"
#include "vr_creature_ride.h"
#include "vr_drivables.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_nvse.h"
#include "vr_own_car.h"
#include "vr_pa_helmet.h"
#include "vr_power_armor.h"
#include "vr_warthog_diag.h"
#include "vr_weapon_hand.h"

namespace dxvk {

  namespace {

    using LoadModelFn   = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using CloneModelFn  = void* (__thiscall*)(void* object, void* process);
    using CloningInitFn = void (__thiscall*)(void* process, float scale);
    using CloningFreeFn = void (__thiscall*)(void* process);
    using AttachFn      = void (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using DetachFn      = void (__thiscall*)(void* node, void* child);
    using UpdateFn      = void (__fastcall*)(void* object, void* unused, void* updateData);
    using FormByIdFn    = void* (__cdecl*)(uint32_t id);

    constexpr float     Pi = 3.14159265f;
    constexpr float     Deg = Pi / 180.0f;
    constexpr uintptr_t ArmorPartMask   = 0x74;
    constexpr uintptr_t ArmorBipedFlags = 0x78;
    constexpr uintptr_t ArmorHealth     = 0x6C;   // TESHealthForm's value (vr_power_armor.cpp)
    constexpr uintptr_t RefHeading      = 0x2C;
    // the compass strip: 12 segments 0.174 wide (KbCmpBg0..11, in KbCompass's space)
    constexpr float     StripSegment = 0.174f;
    constexpr float     StripHalf    = 6.0f * StripSegment;

    // ---- the settings (the add-on's [Placement] / [Gauges] / [Compass] defaults)
    struct Settings {
      bool  on = true, glass = true, limits = true, inertia = true, followHead = true, enclaveClean = true;
      float scale = 2.0f, right = 0.0f, forward = -8.0f, up = 1.5f, pitch = -7.0f, yaw = 0.0f, roll = 0.0f;
      float down = 40.0f, lookUp = 40.0f, side = 60.0f, lag = 0.06f, lagMost = 3.0f, compassHalf = 60.0f;
      int   force = 0;
    };

    Settings             g_key;
    // 06/12: the menu's model (0 by the helmet .. 7 overboss; -1 not chosen)
    std::atomic<int32_t> g_modelMenu { -1 };
    const char* const    ModelFiles[8] = { "", "t51b", "t45d", "enclave", "enclave_clean", "t60", "raider", "overboss" };
    const char* const    ModelNames[8] = { "by the helmet", "T-51b", "T-45d", "Enclave (X-01, rusted)", "Enclave (X-01, clean)", "T-60", "Raider", "Overboss" };
    std::atomic<int32_t> g_menu[7] = { { -1 }, { -1 }, { -1 }, { -1 }, { -1 }, { -1 }, { -1 } };
    bool                 g_files = false;
    uint32_t             g_logs = 0;

    constexpr float SizeSteps[5]    = { 1.6f, 1.8f, 2.0f, 2.2f, 2.4f };
    constexpr float ForwardSteps[5] = { -4.0f, -2.0f, 0.0f, 2.0f, 4.0f };
    constexpr float UpSteps[5]      = { -3.0f, -1.5f, 0.0f, 1.5f, 3.0f };

    void log(const std::string& text) {
      if (g_logs++ < 400)
        Logger::info(str::format("VR: PA helmet: ", text));
    }

    bool flagOf(uint32_t i, bool key) {
      int32_t m = g_menu[i].load();
      return m >= 0 ? m != 0 : key;
    }

    uint32_t stepOf(uint32_t i) {
      int32_t m = g_menu[i].load();
      return m >= 0 ? uint32_t(std::min(m, 4)) : 2u;
    }

    Settings effective() {
      Settings s = g_key;
      s.on = flagOf(0, g_key.on);
      s.glass = flagOf(1, g_key.glass);
      s.scale = g_menu[2].load() >= 0 ? SizeSteps[stepOf(2)] : g_key.scale;
      s.forward = g_key.forward + ForwardSteps[stepOf(3)];
      s.up = g_key.up + UpSteps[stepOf(4)];
      s.limits = flagOf(5, g_key.limits);
      s.inertia = flagOf(6, g_key.inertia);
      return s;
    }

    template<typename T>
    T rd(uintptr_t base, uintptr_t offset) {
      T value = { };

      if (base && VrGameMemory::readable(base + offset, sizeof(T)))
        std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(T));

      return value;
    }

    uintptr_t player() {
      return rd<uintptr_t>(VrGame::Player, 0);
    }

    std::string lower(std::string s) {
      std::transform(s.begin(), s.end(), s.begin(), [] (unsigned char c) { return char(std::tolower(c)); });
      return s;
    }

    // ---- the helmet worn and the gauges' data (the main loop), read by the frame under g_mutex
    struct Data {
      bool      worn = false;
      uint32_t  form = 0;
      std::string model;      // the helmet's biped model path
      std::string name;
      float     condition = 1.0f;   // the helmet's (0..1)
      float     hp = 1.0f, ap = 1.0f, rads = 0.0f;   // shares 0..1
      float     limb[6] = { 100.0f, 100.0f, 100.0f, 100.0f, 100.0f, 100.0f };
      bool      known = false;
    };

    std::mutex g_mutex;
    Data       g_data;
    void*      g_script = nullptr;
    void*      g_headScript = nullptr;
    bool       g_scriptTried = false;
    ULONGLONG  g_readAt = 0;

    // ---- the model hung in the world
    struct Model {
      std::string file;
      void*     root = nullptr;     // the clone, held
      uintptr_t needle[4] = { };    // HP AP RAD CND
      uintptr_t warn[2] = { }, lampOff[2] = { };
      uintptr_t bar[6][5] = { }, bad[6] = { }, vb[6] = { }, vbx[6] = { }, face[6] = { };
      uintptr_t screenOld = 0, pane = 0, compass = 0;
      uintptr_t strip[12] = { }, letter[8] = { }, tick[16] = { };
      float     shown[4] = { -1.0f, -1.0f, -1.0f, -1.0f };
      bool      failed = false;
    };

    Model       g_model;
    bool        g_visible = false;
    std::string g_hiddenWhy;
    // the helmet's turn (radians, eased) and the clock
    bool        g_turnKnown = false;
    float       g_yaw = 0.0f, g_pitch = 0.0f, g_roll = 0.0f;
    std::chrono::steady_clock::time_point g_frameAt;
    bool        g_frameKnown = false;
    ULONGLONG   g_traceAt = 0;

    bool isPowerHelmet(uintptr_t form) {
      return form && VrGameMemory::readable(form, ArmorBipedFlags + 4) && rd<uint8_t>(form, VrGame::FormType) == VrGame::FormTypeArmor
        && (rd<uint8_t>(form, ArmorBipedFlags) & 0x20) && (rd<uint32_t>(form, ArmorPartMask) & 0x3);
    }

    std::string cstring(uintptr_t p, uint32_t most = 160) {
      std::string s;

      for (uint32_t i = 0; p && i < most && VrGameMemory::readable(p + i, 1); i++) {
        char c = *reinterpret_cast<const char*>(p + i);

        if (!c)
          break;

        s += c;
      }

      return s;
    }

    // The add-on's picker ([General] ForceModel, [Interiors]): T-51b, T-45d (NCR salvaged / Brotherhood / Outcast too) and Enclave
    // (advanced, Remnants, Tesla, Hellfire) their own; anything else the generic one (t51b)
    std::string pickModel(const std::string& modelPath, const char*& rule) {
      static const char* const Forced[7] = { "", "t51b", "t51b", "t45d", "enclave", "t60", "overboss" };
      Settings s = effective();
      std::string enclave = s.enclaveClean ? "enclave_clean" : "enclave";

      int32_t chosen = g_modelMenu.load();

      if (chosen >= 1 && chosen <= 7) {
        rule = "chosen in the VR menu (Capacete: modelo)";
        return ModelFiles[chosen];
      }

      if (s.force >= 1 && s.force <= 6) {
        rule = "forced (d3d9.vrPaHelmetForceModel)";
        return s.force == 4 ? enclave : Forced[s.force];
      }

      std::string m = lower(modelPath);

      if (m.find("t-51") != std::string::npos || m.find("t51") != std::string::npos) {
        rule = "T-51b";
        return "t51b";
      }

      if (m.find("enclave") != std::string::npos || m.find("advancedpowerarmor") != std::string::npos || m.find("teslaek") != std::string::npos
       || m.find("tesla") != std::string::npos || m.find("\\apa\\") != std::string::npos || m.find("remnant") != std::string::npos
       || m.find("hellfire") != std::string::npos) {
        rule = "Enclave (advanced, Remnants, Tesla, Hellfire)";
        return enclave;
      }

      if (m.find("powerarmor\\helmet") != std::string::npos || m.find("ncr_powerarmor") != std::string::npos || m.find("outcast") != std::string::npos
       || m.find("brotherhood") != std::string::npos || m.find("t-45") != std::string::npos || m.find("t45") != std::string::npos
       || m.find("\\powerarmor\\") != std::string::npos || m.find("sierra") != std::string::npos) {
        rule = "T-45d (NCR salvaged, Brotherhood, Outcast)";
        return "t45d";
      }

      rule = "anything else: the generic one";
      return "t51b";
    }

    bool dataFile(const std::string& relative) {
      char exe[MAX_PATH] = { };
      GetModuleFileNameA(nullptr, exe, MAX_PATH);
      std::string dir = exe;
      size_t slash = dir.find_last_of("\\/");
      dir = slash == std::string::npos ? std::string() : dir.substr(0, slash + 1);
      DWORD at = GetFileAttributesA((dir + "Data\\" + relative).c_str());
      return at != INVALID_FILE_ATTRIBUTES && !(at & FILE_ATTRIBUTE_DIRECTORY);
    }

    void setCulled(uintptr_t node, bool culled) {
      if (!node || !VrGameMemory::readable(node + VrGame::ObjectFlags, 4))
        return;

      uint32_t& flags = *reinterpret_cast<uint32_t*>(node + VrGame::ObjectFlags);
      flags = culled ? (flags | VrGame::ObjectFlagAppCulled) : (flags & ~VrGame::ObjectFlagAppCulled);
    }

    // A node's local transform: rotation rows, translation, scale
    void setLocal(uintptr_t node, const float rot[9], const VrVector3* at, float scale) {
      if (!node || !VrGameMemory::readable(node + VrGame::ObjectLocalScale, 4))
        return;

      if (rot)
        std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalRotation), rot, 9 * sizeof(float));

      if (at)
        std::memcpy(reinterpret_cast<void*>(node + VrGame::ObjectLocalTranslation), at, sizeof(VrVector3));

      if (scale > 0.0f)
        *reinterpret_cast<float*>(node + VrGame::ObjectLocalScale) = scale;
    }

    void release() {
      Model& m = g_model;

      if (m.root) {
        uintptr_t parent = rd<uintptr_t>(reinterpret_cast<uintptr_t>(m.root), VrGame::ObjectParent);

        if (parent && VrGameMemory::readable(parent, 4))
          reinterpret_cast<DetachFn>(rd<uintptr_t>(rd<uintptr_t>(parent, 0), VrGame::NodeDetachChildSlot))(reinterpret_cast<void*>(parent), m.root);

        vrNodeAssign(&m.root, nullptr);
      }

      m = Model();
      g_visible = false;
    }

    void* clone(const std::string& path) {
      void* loader = VrGameMemory::readable(VrGame::ModelLoaderSingleton, 4) ? *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton) : nullptr;
      void* cached = loader ? reinterpret_cast<LoadModelFn>(VrGame::ModelLoaderLoadFile)(loader, path.c_str(), 0, 1, 0, 0, 0) : nullptr;

      if (!cached)
        return nullptr;

      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<CloningInitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = reinterpret_cast<CloneModelFn>(VrGame::ObjectClone)(cached, process);
      reinterpret_cast<CloningFreeFn>(VrGame::CloningProcessDestruct)(process);
      return copy;
    }

    // Read and hung (hidden) under the world scene graph; its driven parts found by the add-on's node names
    bool load(const std::string& model) {
      release();
      Model& m = g_model;
      m.file = model;
      std::string used = "Meshes\\MODWVR_PAHelmet\\" + model + ".nif";
      void* copy = clone(used);

      if (!copy) {
        // the add-on's fallback: the mesh without the compass and the visor glass
        used = "Meshes\\MODWVR_PAHelmet\\" + model + "_nog.nif";
        copy = clone(used);
      }

      uintptr_t graph = rd<uintptr_t>(VrGame::WorldSceneGraph, 0);

      if (!copy || !graph) {
        m.failed = true;
        log(str::format("the interior '", model, "' NOT read (", copy ? "no world scene graph" : "Data\\Meshes\\MODWVR_PAHelmet\\" + model + ".nif / _nog.nif", "): not shown"));
        return false;
      }

      vrNodeAssign(&m.root, copy);
      uintptr_t r = reinterpret_cast<uintptr_t>(copy);
      setCulled(r, true);
      reinterpret_cast<AttachFn>(rd<uintptr_t>(rd<uintptr_t>(graph, 0), VrGame::NodeAttachChildSlot))(reinterpret_cast<void*>(graph), copy, 1);

      if (rd<uintptr_t>(r, VrGame::ObjectParent) != graph) {
        m.failed = true;
        vrNodeAssign(&m.root, nullptr);
        log(str::format("the interior '", used, "' could not be hung under the world scene graph: not shown"));
        return false;
      }

      static const char* const Gauge[4] = { "HP", "AP", "RAD", "CND" };
      uint32_t needles = 0, bars = 0, figure = 0, faces = 0, strips = 0, letters = 0, ticks = 0;

      for (uint32_t i = 0; i < 4; i++)
        needles += (m.needle[i] = vrFindGameObject(r, str::format("KbNeedle", Gauge[i]).c_str(), 8)) ? 1 : 0;

      for (uint32_t i = 0; i < 2; i++) {
        m.warn[i] = vrFindGameObject(r, i ? "KbWarnAP" : "KbWarnHP", 8);
        m.lampOff[i] = vrFindGameObject(r, i ? "KbLampOffAP" : "KbLampOffHP", 8);
      }

      for (uint32_t l = 0; l < 6; l++) {
        for (uint32_t s = 0; s < 5; s++)
          bars += (m.bar[l][s] = vrFindGameObject(r, str::format("KbLimb", l, s).c_str(), 8)) ? 1 : 0;

        m.bad[l] = vrFindGameObject(r, str::format("KbLimbBad", l).c_str(), 8);
        figure += (m.vb[l] = vrFindGameObject(r, str::format("KbVb", l).c_str(), 8)) ? 1 : 0;
        m.vbx[l] = vrFindGameObject(r, str::format("KbVbX", l).c_str(), 8);
        faces += (m.face[l] = vrFindGameObject(r, str::format("KbVbFace", l).c_str(), 8)) ? 1 : 0;
      }

      m.screenOld = vrFindGameObject(r, "KbScreenOld", 8);
      m.pane = vrFindGameObject(r, "KbPartPane", 4);
      m.compass = vrFindGameObject(r, "KbCompass", 8);
      static const char* const Points[8] = { "N", "NE", "E", "SE", "S", "SW", "W", "NW" };

      if (m.compass) {
        for (uint32_t i = 0; i < 12; i++)
          strips += (m.strip[i] = vrFindGameObject(m.compass, str::format("KbCmpBg", i).c_str(), 4)) ? 1 : 0;

        for (uint32_t i = 0; i < 8; i++)
          letters += (m.letter[i] = vrFindGameObject(m.compass, str::format("KbCmp", Points[i]).c_str(), 4)) ? 1 : 0;

        for (uint32_t i = 0; i < 16; i++)
          ticks += (m.tick[i] = vrFindGameObject(m.compass, str::format("KbCmpTick", i).c_str(), 4)) ? 1 : 0;
      }

      log(str::format("the interior '", used, "' read and hung under the world scene graph (hidden until shown): needles ", needles, "/4, limb bars ", bars,
        "/30, Vault Boy pieces ", figure, "/6, faces ", faces, "/6, the visor glass ", m.pane ? "found" : "none", ", compass strip ", strips, "/12, letters ",
        letters, "/8, ticks ", ticks, "/16; every shape the add-on's unlit shader (not lit by the world)"));
      return true;
    }

    // The soft limit: as is up to 70 % of the limit, then eased toward it
    float softLimit(float v, float limit) {
      float a = std::abs(v), knee = 0.7f * limit;

      if (a <= knee)
        return v;

      float rest = 0.3f * limit;
      return std::copysign(knee + rest * std::tanh((a - knee) / rest), v);
    }

    void rotY(float a, float m[9]) {
      float c = std::cos(a), s = std::sin(a);
      const float r[9] = { c, 0.0f, s, 0.0f, 1.0f, 0.0f, -s, 0.0f, c };
      std::memcpy(m, r, sizeof(r));
    }

    // The gauges, the limb screen, the compass (the frame; the data from the main loop)
    void drive(const Data& d, float dt, float headingDeg) {
      Model& m = g_model;
      constexpr float WarnShare = 0.25f, NeedleSpeed = 6.0f;
      float target[4] = { d.hp, d.ap, std::clamp(d.rads, 0.0f, 1.0f), d.condition };
      bool blink = (GetTickCount64() / 400) % 2 == 0;

      for (uint32_t i = 0; i < 4; i++) {
        float t = std::clamp(target[i], 0.0f, 1.0f);
        m.shown[i] = m.shown[i] < 0.0f ? t : m.shown[i] + (t - m.shown[i]) * std::min(1.0f, dt * NeedleSpeed);
        float rot[9];
        // the dial: E at -120 degrees, F at +120 degrees from up, about the needle node's own axis toward the eye (its Y)
        rotY((-120.0f + 240.0f * m.shown[i]) * Deg, rot);
        setLocal(m.needle[i], rot, nullptr, 0.0f);
      }

      for (uint32_t i = 0; i < 2; i++) {
        bool low = target[i] < WarnShare;
        setCulled(m.warn[i], !(low && blink));
        setCulled(m.lampOff[i], false);
      }

      // the limb screen: 5 bars a limb (each 20 %), a crippled limb's bad mark blinking, the figure (dashed when crippled), the face by health
      setCulled(m.screenOld, true);

      for (uint32_t l = 0; l < 6; l++) {
        float c = d.limb[l];
        bool crippled = c <= 0.0f;

        for (uint32_t s = 0; s < 5; s++)
          setCulled(m.bar[l][s], crippled || c < float(s) * 20.0f + 1.0f);

        setCulled(m.bad[l], !(crippled && blink));
        setCulled(m.vb[l], crippled);
        setCulled(m.vbx[l], !crippled);
      }

      uint32_t face = d.hp > 0.8f ? 0 : d.hp > 0.6f ? 1 : d.hp > 0.4f ? 2 : d.hp > 0.2f ? 3 : d.hp > 0.05f ? 4 : 5;

      for (uint32_t k = 0; k < 6; k++)
        setCulled(m.face[k], k != face);

      // the compass: the strip flat in its housing, the letters and ticks where their bearings fall (the add-on bends it: not here)
      if (m.compass) {
        Settings s = effective();
        float half = std::max(s.compassHalf, 10.0f);
        float span = StripHalf - 0.08f;

        for (uint32_t i = 0; i < 12; i++) {
          VrVector3 at = { (float(i) - 5.5f) * StripSegment, 0.0f, 0.0f };
          setLocal(m.strip[i], nullptr, &at, 0.0f);
          setCulled(m.strip[i], false);
        }

        auto place = [&] (uintptr_t node, float bearing) {
          float rel = std::remainder(bearing - headingDeg, 360.0f);
          bool in = std::abs(rel) < half;
          VrVector3 at = { rel / half * span, 0.0f, 0.0f };

          if (in)
            setLocal(node, nullptr, &at, 0.0f);

          setCulled(node, !in);
        };

        for (uint32_t i = 0; i < 8; i++)
          place(m.letter[i], float(i) * 45.0f);

        // the ticks at every 15 degrees between the letters (two between each pair), as many as there are tick parts
        uint32_t t = 0;

        for (int b = 15; b < 360 && t < 16; b += 15) {
          if (b % 45 == 0)
            continue;

          float rel = std::remainder(float(b) - headingDeg, 360.0f);

          if (std::abs(rel) >= half)
            continue;

          place(m.tick[t++], float(b));
        }

        for (; t < 16; t++)
          setCulled(m.tick[t], true);
      }

      setCulled(m.pane, !effective().glass);
    }

    void hide(const char* why) {
      if (g_model.root)
        setCulled(reinterpret_cast<uintptr_t>(g_model.root), true);

      if (g_visible || g_hiddenWhy != why) {
        if (g_visible || g_data.worn)
          log(str::format("hidden: ", why));
      }

      g_visible = false;
      g_hiddenWhy = why;
      g_turnKnown = false;
    }

  }


  void vrPaHelmetConfigure(bool on, bool glass, float scale, float offsetRight, float offsetForward, float offsetUp, float pitch, float yaw,
      float roll, bool limits, float downDegrees, float upDegrees, float sideDegrees, bool inertia, float lagSeconds, float inertiaDegrees,
      float compassHalfDegrees, bool compassFollowsHead, int forceModel, bool enclaveClean) {
    Settings& s = g_key;
    s.on = on;
    s.glass = glass;
    s.scale = std::clamp(scale, 0.5f, 4.0f);
    s.right = std::clamp(offsetRight, -20.0f, 20.0f);
    s.forward = std::clamp(offsetForward, -30.0f, 30.0f);
    s.up = std::clamp(offsetUp, -20.0f, 20.0f);
    s.pitch = std::clamp(pitch, -45.0f, 45.0f);
    s.yaw = std::clamp(yaw, -45.0f, 45.0f);
    s.roll = std::clamp(roll, -45.0f, 45.0f);
    s.limits = limits;
    s.down = std::clamp(downDegrees, 10.0f, 89.0f);
    s.lookUp = std::clamp(upDegrees, 10.0f, 89.0f);
    s.side = std::clamp(sideDegrees, 15.0f, 170.0f);
    s.inertia = inertia;
    s.lag = std::clamp(lagSeconds, 0.0f, 1.0f);
    s.lagMost = std::clamp(inertiaDegrees, 0.0f, 30.0f);
    s.compassHalf = std::clamp(compassHalfDegrees, 20.0f, 180.0f);
    s.followHead = compassFollowsHead;
    s.force = std::clamp(forceModel, 0, 6);
    s.enclaveClean = enclaveClean;
    g_files = dataFile("Meshes\\MODWVR_PAHelmet\\t51b.nif") || dataFile("Meshes\\MODWVR_PAHelmet\\t45d.nif") || dataFile("Meshes\\MODWVR_PAHelmet\\enclave.nif");

    if (!g_files) {
      Logger::info("VR: PA helmet: OFF: the power-armour helmet add-on's interiors are not in Data\\Meshes\\MODWVR_PAHelmet (his local files; d3d9.vrPaHelmet has no effect)");
      return;
    }

    Logger::info(str::format("VR: PA helmet: ", on ? "ON" : "OFF", " (d3d9.vrPaHelmet): the helmet's inside around the eyes, in the world with depth (the add-on's ",
      "AttachTo=6, centred between the eyes); scale ", s.scale, ", offset right ", s.right, " forward ", s.forward, " up ", s.up, " u, pitch ", s.pitch, " yaw ", s.yaw,
      " roll ", s.roll, " deg; look limits ", limits ? str::format("down ", s.down, " up ", s.lookUp, " sides ", s.side, " deg") : std::string("off"), ", inertia ",
      inertia ? str::format(s.lag, " s, at most ", s.lagMost, " deg") : std::string("off"), "; visor glass ", glass ? "on" : "off", "; compass ", s.compassHalf,
      " deg each side, ", compassFollowsHead ? "the head's heading" : "the body's", "; model ", forceModel ? str::format("forced ", forceModel) : std::string("by the helmet"),
      ", Enclave ", enclaveClean ? "clean" : "rusted", "; the VR menu's rows win once chosen"));
  }


  void vrPaHelmetMenu(int32_t on, int32_t glass, int32_t sizeStep, int32_t forwardStep, int32_t upStep, int32_t limits, int32_t inertia) {
    int32_t v[7] = { on, glass, sizeStep, forwardStep, upStep, limits, inertia };
    bool changed = false;

    for (uint32_t i = 0; i < 7; i++) {
      int32_t n = v[i] < 0 ? -1 : (i >= 2 && i <= 4 ? std::min(v[i], 4) : int32_t(v[i] != 0));
      changed = g_menu[i].exchange(n) != n || changed;
    }

    if (changed && g_files) {
      Settings s = effective();
      Logger::info(str::format("VR: PA helmet: from vr_options.ini / the VR menu: ", s.on ? "ON" : "off", ", glass ", s.glass ? "on" : "off", ", scale ", s.scale,
        ", forward ", s.forward, " u, up ", s.up, " u, look limits ", s.limits ? "on" : "off", ", inertia ", s.inertia ? "on" : "off"));
    }
  }


  void vrPaHelmetModelMenu(int32_t id) {
    int32_t n = id < 0 ? -1 : std::min(id, 7);
    int32_t was = g_modelMenu.exchange(n);

    if (was != n && g_files && n >= 0)
      log(str::format("model chosen in the menu: ", ModelNames[n], n ? str::format(" (Meshes\\MODWVR_PAHelmet\\", ModelFiles[n], ".nif",
        dataFile(std::string("Meshes\\MODWVR_PAHelmet\\") + ModelFiles[n] + ".nif") ? ", found)" : ", NOT FOUND: the _nog one or nothing)") : std::string(" (the add-on's picker)"),
        "; the next frame hangs it if a power armour helmet is worn"));
  }


  // 06/12 (perf; log 1536-1910 L13317-13325: the first wear of the session read 'Meshes\MODWVR_PAHelmet\t60.nif' in the frame, 'Block hitch (body)'
  // 320.66 ms between 'body diag lines, net own pose' and 'MARK block, others posed', a 347.5 ms frame): on the main menu the model chosen in
  // the VR menu (or forced by the key) read once by the game's model loader and held (one reference), as the Vertibird's; the first wear then
  // clones from the cache. 'By the helmet' (no choice) reads nothing ahead. Memory: the model stays loaded as it already did after a wear
  void vrPaHelmetMenuPreload() {
    static bool  done = false;
    static void* held = nullptr;

    if (done)
      return;

    done = true;
    Settings s = effective();

    if (!s.on || !g_files) {
      Logger::info(str::format("VR: Main menu warm-up: the power armour helmet's inside not read ahead (", !s.on ? "off" : "the add-on's meshes not found", ")"));
      return;
    }

    int32_t chosen = g_modelMenu.load();
    std::string model;

    if (chosen >= 1 && chosen <= 7) {
      model = ModelFiles[chosen];
    } else if (s.force >= 1 && s.force <= 6) {
      const char* rule = nullptr;
      model = pickModel("", rule);
    } else {
      Logger::info("VR: Main menu warm-up: the power armour helmet's inside not read ahead (its model is picked by the helmet worn)");
      return;
    }

    std::string path = "Meshes\\MODWVR_PAHelmet\\" + model + ".nif";

    if (!dataFile(path))
      path = "Meshes\\MODWVR_PAHelmet\\" + model + "_nog.nif";

    void* loader = VrGameMemory::readable(VrGame::ModelLoaderSingleton, 4) ? *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton) : nullptr;
    auto from = std::chrono::steady_clock::now();
    void* cached = loader && dataFile(path) ? reinterpret_cast<LoadModelFn>(VrGame::ModelLoaderLoadFile)(loader, path.c_str(), 0, 1, 0, 0, 0) : nullptr;

    if (cached)
      vrNodeAssign(&held, cached);

    Logger::info(str::format("VR: Main menu warm-up: the power armour helmet's inside '", path, cached ? "' read ahead and held in " : "' NOT read (",
      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count(), cached ? " ms" : " ms)",
      " (in play its first wear read it in the frame: 320 ms on 06/12)"));
  }


  uint32_t vrPaHelmetModelChoices(uint32_t ids[8]) {
    uint32_t n = 0;
    ids[n++] = 0;

    for (uint32_t i = 1; i < 8; i++) {
      if (dataFile(std::string("Meshes\\MODWVR_PAHelmet\\") + ModelFiles[i] + ".nif"))
        ids[n++] = i;
    }

    return n;
  }


  int32_t vrPaHelmetModelChosen() {
    return std::max(g_modelMenu.load(), 0);
  }


  uint32_t vrPaHelmetSetting(uint32_t which) {
    Settings s = effective();

    switch (which) {
      case 0: return s.on ? 1u : 0u;
      case 1: return s.glass ? 1u : 0u;
      case 2: { uint32_t best = 0; for (uint32_t i = 1; i < 5; i++) if (std::abs(SizeSteps[i] - s.scale) < std::abs(SizeSteps[best] - s.scale)) best = i; return best; }
      case 3: return stepOf(3);
      case 4: return stepOf(4);
      case 5: return s.limits ? 1u : 0u;
      case 6: return s.inertia ? 1u : 0u;
      default: return 0u;
    }
  }


  void vrPaHelmetMainLoop() {
    ULONGLONG now = GetTickCount64();

    if (!g_files || !g_key.on || now < g_readAt || !vrNvseAvailable())
      return;

    g_readAt = now + 250;
    uintptr_t pc = player();

    if (!pc)
      return;

    if (!g_scriptTried) {
      g_scriptTried = true;
      g_headScript = vrNvseCompile("ref fvphWho\nbegin function {fvphWho}\nSetFunctionValue (player.GetEquippedObject 0)\nend\n");
      g_script = vrNvseCompile(
        "ref fvphWho\nfloat fvphA\nfloat fvphB\nfloat fvphC\nfloat fvphD\nbegin function {fvphWho, fvphA, fvphB, fvphC, fvphD}\n"
        "if fvphA == 0\nSetFunctionValue (player.GetAV Health)\nelseif fvphA == 1\nSetFunctionValue (player.GetPermanentActorValue Health)\n"
        "elseif fvphA == 2\nSetFunctionValue (player.GetAV ActionPoints)\nelseif fvphA == 3\nSetFunctionValue (player.GetPermanentActorValue ActionPoints)\n"
        "elseif fvphA == 4\nSetFunctionValue (player.GetAV RadiationRads)\nelseif fvphA == 5\nSetFunctionValue (player.GetEquippedCurrentHealth 0)\n"
        "elseif fvphA == 6\nSetFunctionValue (player.GetAV PerceptionCondition)\nelseif fvphA == 7\nSetFunctionValue (player.GetAV EnduranceCondition)\n"
        "elseif fvphA == 8\nSetFunctionValue (player.GetAV LeftAttackCondition)\nelseif fvphA == 9\nSetFunctionValue (player.GetAV RightAttackCondition)\n"
        "elseif fvphA == 10\nSetFunctionValue (player.GetAV LeftMobilityCondition)\nelseif fvphA == 11\nSetFunctionValue (player.GetAV RightMobilityCondition)\n"
        "endif\nend\n");
      log(str::format("its scripts: the helmet worn ", g_headScript ? "compiled" : "did NOT compile", ", the gauges' data ", g_script ? "compiled" : "did NOT compile (needles still)"));
    }

    void* head = nullptr;

    if (g_headScript)
      vrNvseForm(g_headScript, reinterpret_cast<void*>(pc), head);

    uintptr_t h = reinterpret_cast<uintptr_t>(head);
    Data d;
    d.worn = isPowerHelmet(h);

    if (d.worn) {
      d.form = rd<uint32_t>(h, VrGame::FormId);
      d.model = cstring(rd<uintptr_t>(h, VrGame::ArmorBipedModelPath));
      d.name = cstring(rd<uintptr_t>(h, 0x34), 96);

      auto value = [&] (float a) {
        double v = -99999.0;
        return g_script && vrNvseNumberRefNumbers(g_script, reinterpret_cast<void*>(pc), a, 0, 0, 0, v) ? float(v) : -99999.0f;
      };

      float hp = value(0), hpMost = value(1), ap = value(2), apMost = value(3), rads = value(4), cond = value(5);
      int32_t most = rd<int32_t>(h, ArmorHealth);
      d.hp = hpMost > 0.0f && hp > -99990.0f ? hp / hpMost : 1.0f;
      d.ap = apMost > 0.0f && ap > -99990.0f ? ap / apMost : 1.0f;
      d.rads = rads > -99990.0f ? rads / 1000.0f : 0.0f;   // the add-on's RadsFullScale
      d.condition = most > 0 && cond > -99990.0f ? cond / float(most) : 1.0f;

      for (uint32_t l = 0; l < 6; l++) {
        float c = value(float(6 + l));
        d.limb[l] = c > -99990.0f ? c : 100.0f;
      }

      d.known = true;
    }

    std::lock_guard<std::mutex> lock(g_mutex);

    if (d.worn != g_data.worn || d.form != g_data.form)
      log(d.worn ? str::format("a power armour helmet worn: ", str::format(std::hex, d.form), " '", d.name, "' (model '", d.model, "')") : std::string("no power armour helmet worn"));

    g_data = d;
  }


  void vrPaHelmetFrame(VrGameStateKind state, const VrPose& head, bool headKnown, const VrPose& reference, bool referenceKnown,
      const VrGameCameraPose& gameCamera) {
    auto now = std::chrono::steady_clock::now();
    float dt = g_frameKnown ? std::clamp(std::chrono::duration<float>(now - g_frameAt).count(), 0.0f, 0.1f) : 0.0f;
    g_frameAt = now;
    g_frameKnown = true;

    if (!g_files)
      return;

    Data d;

    {
      std::lock_guard<std::mutex> lock(g_mutex);
      d = g_data;
    }

    Settings s = effective();
    uintptr_t pc = player();
    bool third = vrPowerArmorThirdActive() || (pc && rd<uint8_t>(pc, VrGame::PlayerThirdPerson) != 0);
    bool vehicle = vrOwnCarSeated() || vrDrivablesBlocksArmorTap() || vrWarthogSeatActive() || vrTitanModeActive() || vrAircraftPiloting() || vrCreatureRiding();
    bool drawn = state == VrGameStateKind::InGame || state == VrGameStateKind::PipBoy || state == VrGameStateKind::Menu;
    const char* why = !s.on ? "off (d3d9.vrPaHelmet / the VR menu)" : !d.worn ? "no power armour helmet worn" : !drawn ? "loading or the main menu"
      : third ? "the third person" : vehicle ? "in a vehicle" : !headKnown || !referenceKnown ? "no head pose" : !pc ? "no player" : "";

    if (*why) {
      hide(why);
      return;
    }

    // The interior for this helmet
    const char* rule = "";
    std::string model = pickModel(d.model, rule);

    if (model != g_model.file) {
      log(str::format("chosen '", model, "' for '", d.name, "' (", str::format(std::hex, d.form), ", model '", d.model, "'): ", rule));
      load(model);
    }

    if (!g_model.root || g_model.failed) {
      hide("its interior could not be read or hung");
      return;
    }

    // The eyes' middle and the head's turn in the game world
    const float u = VrGameUnitsPerMetre;
    VrGameCameraPose eye = vrComputeEyeCameraPose(gameCamera, vrComputeEyeInReference(reference, head), u);
    VrVector3 f = eye.forward;
    float headYaw = std::atan2(f.x, f.y);
    float headPitch = std::asin(std::clamp(f.z, -1.0f, 1.0f));
    float headRoll = std::asin(std::clamp(eye.right.z, -1.0f, 1.0f));
    float body = rd<float>(pc, RefHeading);
    float rel = std::remainder(headYaw - body, 2.0f * Pi);
    float yaw = headYaw, pitch = headPitch;

    // The look limits from the body (eased in)
    if (s.limits) {
      yaw = body + softLimit(rel, s.side * Deg);

      if (pitch < 0.0f)
        pitch = -softLimit(-pitch, s.down * Deg);
      else
        pitch = softLimit(pitch, s.lookUp * Deg);
    }

    // The inertia: it follows with a lag, never more than lagMost behind
    if (!g_turnKnown || !s.inertia || s.lag <= 0.0f) {
      g_yaw = yaw;
      g_pitch = pitch;
      g_roll = headRoll;
      g_turnKnown = true;
    } else {
      float k = 1.0f - std::exp(-dt / s.lag), most = s.lagMost * Deg;
      float dy = std::remainder(yaw - g_yaw, 2.0f * Pi) * (1.0f - k), dp = (pitch - g_pitch) * (1.0f - k), dr = (headRoll - g_roll) * (1.0f - k);
      dy = std::clamp(dy, -most, most);
      dp = std::clamp(dp, -most, most);
      dr = std::clamp(dr, -most, most);
      g_yaw = yaw - dy;
      g_pitch = pitch - dp;
      g_roll = headRoll - dr;
    }

    // The helmet's axes (X right, Y forward, Z up), then the add-on's Pitch / Yaw / Roll on them
    float cy = std::cos(g_yaw), sy = std::sin(g_yaw), cp = std::cos(g_pitch), sp = std::sin(g_pitch);
    VrVector3 fwd = { sy * cp, cy * cp, sp };
    VrVector3 right0 = { cy, -sy, 0.0f };
    VrVector3 up0 = { right0.y * fwd.z - right0.z * fwd.y, right0.z * fwd.x - right0.x * fwd.z, right0.x * fwd.y - right0.y * fwd.x };
    float cr = std::cos(g_roll), sr = std::sin(g_roll);
    VrVector3 right = right0 * cr + up0 * sr, up = up0 * cr - right0 * sr;
    VrVector3 origin = eye.position + right * s.right + fwd * s.forward + up * s.up;

    auto turn = [] (VrVector3& a, VrVector3& b, float angle) {
      float c = std::cos(angle), si = std::sin(angle);
      VrVector3 na = a * c + b * si, nb = b * c - a * si;
      a = na;
      b = nb;
    };

    VrVector3 X = right, Y = fwd, Z = up;
    turn(Y, Z, s.pitch * Deg);    // nose up for a positive pitch
    turn(Y, X, s.yaw * Deg);      // to the right for a positive yaw
    turn(X, Z, s.roll * Deg);

    // Under the world scene graph: local = R_g^T (world - t_g) / s_g, its rotation R_g^T W (W's columns: the helmet's axes)
    uintptr_t graph = rd<uintptr_t>(VrGame::WorldSceneGraph, 0);
    uintptr_t root = reinterpret_cast<uintptr_t>(g_model.root);

    if (!graph || rd<uintptr_t>(root, VrGame::ObjectParent) != graph) {
      log("its node left the world scene graph (a load?): read again");
      release();
      return;
    }

    float R[9];
    std::memcpy(R, reinterpret_cast<const void*>(graph + VrGame::ObjectWorldRotation), sizeof(R));
    VrVector3 tg = rd<VrVector3>(graph, VrGame::ObjectWorldTranslation);
    float sg = rd<float>(graph, VrGame::ObjectWorldScale);

    if (!(std::abs(sg) > 1e-4f))
      sg = 1.0f;

    VrVector3 dlt = (origin - tg) * (1.0f / sg);
    VrVector3 local = { R[0] * dlt.x + R[3] * dlt.y + R[6] * dlt.z, R[1] * dlt.x + R[4] * dlt.y + R[7] * dlt.z, R[2] * dlt.x + R[5] * dlt.y + R[8] * dlt.z };
    const float W[9] = { X.x, Y.x, Z.x, X.y, Y.y, Z.y, X.z, Y.z, Z.z };
    float L[9];

    for (int i = 0; i < 3; i++)
      for (int j = 0; j < 3; j++)
        L[3 * i + j] = R[i] * W[j] + R[3 + i] * W[3 + j] + R[6 + i] * W[6 + j];

    float headingDeg = (s.followHead ? headYaw : body) * 180.0f / Pi;
    drive(d, dt, std::fmod(headingDeg + 720.0f, 360.0f));
    setLocal(root, L, &local, s.scale / sg);
    setCulled(root, false);
    uint8_t update[VrGame::UpdateDataSize + 12] = { };
    reinterpret_cast<UpdateFn>(VrGame::ObjectUpdate)(reinterpret_cast<void*>(root), nullptr, update);

    if (!g_visible)
      log(str::format("SHOWN: '", g_model.file, "' for '", d.name, "', centred between the eyes in the world (under the world scene graph, drawn with the world's depth), scale ",
        s.scale, ", offset right ", s.right, " forward ", s.forward, " up ", s.up, " u, pitch ", s.pitch, " deg; the head ", rel / Deg, " deg from the body, looking ",
        headPitch / Deg, " deg up; glass ", s.glass ? "on" : "off"));

    g_visible = true;
    g_hiddenWhy.clear();
    ULONGLONG ms = GetTickCount64();

    if (ms >= g_traceAt) {
      g_traceAt = ms + 10000;
      log(str::format("trace: the head ", rel / Deg, " deg from the body (held back ", std::remainder(headYaw - g_yaw, 2.0f * Pi) / Deg, "), looking ", headPitch / Deg,
        " deg up (held back ", (headPitch - g_pitch) / Deg, "); the helmet's origin ", vrLength(origin - eye.position) / u * 100.0f, " cm from the eyes; gauges HP ",
        d.hp, " AP ", d.ap, " RAD ", d.rads, " CND (the helmet) ", d.condition, ", needles shown ", g_model.shown[0], " ", g_model.shown[1], " ", g_model.shown[2], " ",
        g_model.shown[3], "; compass heading ", headingDeg, " deg; limbs ", d.limb[0], " ", d.limb[1], " ", d.limb[2], " ", d.limb[3], " ", d.limb[4], " ", d.limb[5]));
    }
  }

}
