#include <algorithm>
#include <map>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "vr_melee_swing.h"
#include "vr_net.h"
#include "vr_game_file.h"
#include "vr_nvcoop_bridge.h"
#include "vr_nvse.h"
#include "vr_options_menu.h"
#include "vr_pvp_hits.h"
#include "vr_live_pipboy.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  namespace {

    // The game's ActorHitData (as vr_decals reads it): the shooter, the target, the projectile, the part hit, the health
    // it takes, the weapon, the impact's place and way
    constexpr uintptr_t HitDataShooter      = 0x00;
    constexpr uintptr_t HitDataTarget       = 0x04;
    constexpr uintptr_t HitDataProjectile   = 0x08;
    constexpr uintptr_t HitDataPart         = 0x10;
    constexpr uintptr_t HitDataHealthDamage = 0x14;
    constexpr uintptr_t HitDataImpactAt     = 0x38;
    constexpr uintptr_t HitDataImpactWay    = 0x44;

    constexpr uintptr_t RefRenderState  = 0x64;
    constexpr uintptr_t RenderStateRoot = 0x14;
    constexpr uintptr_t RefParentCell   = 0x40;

    // BSTempEffectParticle::Create (as vr_decals): the game's blood spray put on a bone
    using TempEffectFn = void* (__cdecl*)(uintptr_t cell, float lifetime, const char* model, float rx, float ry, float rz,
      float px, float py, float pz, float scale, uint32_t flags, uintptr_t parent);
    constexpr uintptr_t TempEffectCreate = 0x006890B0;
    constexpr uint32_t  TempEffectOnNode = 7;
    constexpr char      SprayModel[]     = "Effects\\ImpactMeleeBloodSpray01.NIF";

    using ObjectUpdateFn = void (__fastcall*)(uintptr_t object, void* unused, void* updateData);
    using ValueFn        = float (__fastcall*)(uintptr_t owner, void* unused, uint32_t index);

    // FalloutNV.esm's sounds: FXBulletImpactFlesh, FXMeleeHandFlesh
    constexpr uint32_t SoundBulletFlesh = 0x014BF6;
    constexpr uint32_t SoundBlowFlesh   = 0x033305;

    constexpr uint8_t  PacketVersion = 1;
    // FNM1: 2 (13/11) carries the tearing hit's way and limb (1 is read too: thrown up)
    constexpr uint8_t  LimbsVersion = 2;
    constexpr uint8_t  FlagOurs      = 1;   // fired by us (or our BT / the Vertibird's gun)
    constexpr uint8_t  FlagTear      = 2;   // the limb asked torn off (its damage)
    constexpr uint8_t  FlagOnDrawn   = 4;   // moved onto the body drawn
    constexpr uint8_t  FlagDownTear  = 8;   // the limb whose hit put him down, asked torn off (no new damage)

#pragma pack(push, 1)
    struct HitPacket {
      uint32_t magic;
      uint8_t  version;
      uint8_t  kind;       // 0 a shot, 1 a blow
      int8_t   limb;       // the game's numbers: 0 the trunk, 1 the head, 3-6 the arms, 7-12 the legs
      uint8_t  flags;
      uint32_t seq;
      uint32_t victimRef;  // his character here (for the logs)
      float    damage;
      float    at[3];      // the world (game units), as drawn here
      float    way[3];
      float    local[3];   // in the bone's frame (its scale taken out)
      float    localWay[3];
      float    from[3];    // the shooter
      char     bone[28];
    };

    struct LimbsPacket {
      uint32_t magic;
      uint8_t  version;
      uint8_t  reason;     // 0 kept, 1 torn, 2 back
      uint16_t mask;       // 1 << limb
      uint32_t seq;
      float    health;
      // version 2 (13/11, the same length): the way of the hit that tore the newest limb (x 127) and that limb, so each
      // game throws its piece the same way (version 1 sent noughts here: thrown up)
      int8_t   way[3];
      uint8_t  torn;
    };
#pragma pack(pop)

    static_assert(sizeof(HitPacket) == 108 && sizeof(LimbsPacket) == 20, "FNH1 / FNM1 (never 64: a state's length, nor 104: a wound's)");

    struct BoneDef {
      const char* name;
      const char* end;     // the capsule's other end (nullptr: along the one before it)
      float       radius;  // m
      int8_t      limb;
    };

    constexpr BoneDef Bones[] = {
      { "Bip01 Pelvis",     "Bip01 Spine",     0.15f, 0 },
      { "Bip01 Spine",      "Bip01 Spine2",    0.15f, 0 },
      { "Bip01 Spine2",     "Bip01 Neck1",     0.16f, 0 },
      { "Bip01 Neck1",      "Bip01 Head",      0.06f, 1 },
      { "Bip01 Head",       nullptr,           0.11f, 1 },
      { "Bip01 L UpperArm", "Bip01 L Forearm", 0.06f, 3 },
      { "Bip01 L Forearm",  "Bip01 L Hand",    0.05f, 4 },
      { "Bip01 L Hand",     nullptr,           0.05f, 4 },
      { "Bip01 R UpperArm", "Bip01 R Forearm", 0.06f, 5 },
      { "Bip01 R Forearm",  "Bip01 R Hand",    0.05f, 6 },
      { "Bip01 R Hand",     nullptr,           0.05f, 6 },
      { "Bip01 L Thigh",    "Bip01 L Calf",    0.08f, 7 },
      { "Bip01 L Calf",     "Bip01 L Foot",    0.06f, 8 },
      { "Bip01 L Foot",     nullptr,           0.06f, 9 },
      { "Bip01 R Thigh",    "Bip01 R Calf",    0.08f, 10 },
      { "Bip01 R Calf",     "Bip01 R Foot",    0.06f, 11 },
      { "Bip01 R Foot",     nullptr,           0.06f, 12 },
    };
    constexpr uint32_t BoneCount = sizeof(Bones) / sizeof(Bones[0]);

    // The node made nought for each limb lost (the game's numbers), and its name for the logs
    const char* const LimbNode[13] = { nullptr, "Bip01 Head", "Bip01 Head", "Bip01 L UpperArm", "Bip01 L Forearm",
      "Bip01 R UpperArm", "Bip01 R Forearm", "Bip01 L Thigh", "Bip01 L Calf", "Bip01 L Foot", "Bip01 R Thigh",
      "Bip01 R Calf", "Bip01 R Foot" };
    const char* const LimbName[13] = { "trunk", "head", "head", "left upper arm", "left forearm", "right upper arm",
      "right forearm", "left thigh", "left calf", "left foot", "right thigh", "right calf", "right foot" };

    struct Frame {
      VrGameRotation r;
      VrVector3      t = { };
      float          s = 1.0f;
    };

    struct Drawn {
      uintptr_t actor = 0;
      uintptr_t root  = 0;
      double    at    = -100.0;
      uintptr_t node[BoneCount] = { };
      Frame     frame[BoneCount];
      bool      has[BoneCount] = { };
    };

    struct Flinch {
      uintptr_t actor = 0;
      int8_t    limb = 0;
      VrVector3 way = { };
      float     strength = 0.0f;
      double    at = -100.0;
    };

    struct Target {
      uintptr_t actor = 0;
      uint32_t  ref = 0;
      float     limbDamage[13] = { };
      double    lastHitAt = -100.0;
      int8_t    lastLimb = 0;
      bool      downAtHit = false;
      bool      downTearDone = false;
      double    askedAt[13] = { };
      VrVector3 lastWay = { };
    };

    struct Outgoing {
      uintptr_t actor = 0;
      HitPacket packet = { };
    };

    struct Incoming {
      HitPacket packet = { };
      uint64_t  peer = 0;
      double    heardAt = 0.0;
      bool      shown = false;
      bool      tearDone = false;
      bool      accounted = false;  // 14/11: its damage already added to g_ownLimbDamage (once)
    };

    struct PeerLimbs {
      uint64_t  peer = 0;
      uint16_t  mask = 0;
      uint16_t  drawnMask = 0;
      uint32_t  seq = 0;
      double    heardAt = -100.0;
      uintptr_t actor = 0;
      VrVector3 way = { };
      uint8_t   torn = 0;
    };

    struct OwnSaved {
      uintptr_t node = 0;
      uintptr_t root = 0;
      float     scale = 1.0f;
    };

    struct Config {
      bool  hits = true;
      bool  dismember = true;
      float tearDamage = 100.0f;
      bool  tearOnDown = true;
      bool  gore = true;
      bool  ownHands = true;
      float limpSpeed = 1.3f;
    } g_cfg;

    // Recursive: a script run from under it (the main loop's queue runs at once there) could make a hit
    std::recursive_mutex    g_lock;
    std::atomic<uint32_t>   g_playerRefs[16] = { };
    Drawn                   g_drawn[4];
    Flinch                  g_flinches[8];
    std::vector<Target>     g_targets;
    std::vector<Outgoing>   g_out;
    std::vector<Incoming>   g_in;
    std::vector<PeerLimbs>  g_peerLimbs;
    uint32_t                g_seq = 0;

    // Ours: the limbs lost, told to everyone
    uint16_t                g_ownMask = 0;
    uint32_t                g_ownSeq = 0;
    double                  g_ownSentAt = -100.0;
    uint32_t                g_ownBackSends = 0;
    double                  g_fullSince = -1.0;
    int                     g_wasDowned = -1;
    std::vector<OwnSaved>   g_ownSaved;
    uint16_t                g_ownSprayed = 0;
    // The newest limb torn off ours and the way of its hit (sent with the mask: each game throws its piece that way)
    uint8_t                 g_ownTornLimb = 0;
    VrVector3               g_ownTornWay = { };
    // 14/11 (co-op PvP: shoot a limb off WITHOUT downing the target): the damage each of OUR limbs has taken, added up
    // from the hits we receive (FNH1's own damage), on the side that owns the limb (the victim). The co-op's friendly
    // fire may not apply health, so this never waits for health to drop: at g_cfg.tearDamage the limb tears.
    float                   g_ownLimbDamage[13] = { };

    // Our health as last seen, the last drop
    float                   g_health = -1.0f;
    float                   g_healthMost = 0.0f;
    float                   g_healthAtTear = 0.0f;
    bool                    g_hpDipped = false;  // 14/11: our health really went down since the last heal-reset
    double                  g_dropAt = -100.0;
    float                   g_drop = 0.0f;

    // The controllers' shake asked
    float                   g_haptic[2] = { };
    int64_t                 g_hapticNs[2] = { };
    bool                    g_hapticWanted = false;

    // Counts for the 10 s line
    uint32_t g_sent = 0, g_heard = 0, g_shown = 0, g_notShown = 0, g_moved = 0, g_tearsAsked = 0, g_tearsDone = 0;
    float    g_movedCm = 0.0f;
    double   g_countsAt = 0.0;
    uint32_t g_logs = 0;
    uint32_t g_accLogs = 0;  // 14/11: the running limb-damage lines (capped so they do not flood)

    double now() {
      using namespace std::chrono;
      static const steady_clock::time_point start = steady_clock::now();
      return duration<double>(steady_clock::now() - start).count();
    }

    template<typename T>
    T rd(uintptr_t at, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(at + offset), sizeof(T));
      return value;
    }

    template<typename T>
    void wr(uintptr_t at, uintptr_t offset, const T& value) {
      std::memcpy(reinterpret_cast<void*>(at + offset), &value, sizeof(T));
    }

    bool readable(uintptr_t at, size_t size) {
      return at >= 0x10000 && VrGameMemory::readable(at, size);
    }

    uintptr_t player() {
      return readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<const uintptr_t*>(VrGame::Player) : 0;
    }

    uintptr_t actorRoot(uintptr_t actor) {
      if (!readable(actor, RefRenderState + sizeof(uintptr_t)))
        return 0;

      uintptr_t state = rd<uintptr_t>(actor, RefRenderState);
      return state && readable(state, RenderStateRoot + sizeof(uintptr_t)) ? rd<uintptr_t>(state, RenderStateRoot) : 0;
    }

    uint32_t formId(uintptr_t form) {
      return form && readable(form, VrGame::FormId + sizeof(uint32_t)) ? rd<uint32_t>(form, VrGame::FormId) : 0;
    }

    bool nodeOk(uintptr_t node) {
      return readable(node, VrGame::ObjectWorldScale + sizeof(float));
    }

    Frame worldOf(uintptr_t node) {
      Frame f;
      f.r = rd<VrGameRotation>(node, VrGame::ObjectWorldRotation);
      f.t = rd<VrVector3>(node, VrGame::ObjectWorldTranslation);
      f.s = rd<float>(node, VrGame::ObjectWorldScale);
      f.s = f.s > 1e-4f && std::isfinite(f.s) ? f.s : 1.0f;
      return f;
    }

    VrVector3 cross(const VrVector3& a, const VrVector3& b) {
      return VrVector3 { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    VrVector3 unit(const VrVector3& v, const VrVector3& fallback) {
      float l = vrLength(v);
      return l > 1e-5f && std::isfinite(l) ? v * (1.0f / l) : fallback;
    }

    bool finite(const VrVector3& v) {
      return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    // A turn about a unit axis (right-handed), in the game's layout (m maps the node's frame to its parent's)
    VrGameRotation axisTurn(const VrVector3& k, float a) {
      float c = std::cos(a), s = std::sin(a), t = 1.0f - c;
      VrGameRotation r;
      r.m[0][0] = c + k.x * k.x * t;       r.m[0][1] = k.x * k.y * t - k.z * s; r.m[0][2] = k.x * k.z * t + k.y * s;
      r.m[1][0] = k.y * k.x * t + k.z * s; r.m[1][1] = c + k.y * k.y * t;       r.m[1][2] = k.y * k.z * t - k.x * s;
      r.m[2][0] = k.z * k.x * t - k.y * s; r.m[2][1] = k.z * k.y * t + k.x * s; r.m[2][2] = c + k.z * k.z * t;
      return r;
    }

    // The closest points of a line (p + d t, d a unit) and a segment (a to b): the line's t, the segment's point
    float lineSegment(const VrVector3& p, const VrVector3& d, const VrVector3& a, const VrVector3& b, float& t, VrVector3& onSeg) {
      VrVector3 u = b - a;
      float uu = vrDot(u, u);

      if (uu < 1e-6f) {
        t = vrDot(a - p, d);
        onSeg = a;
        return vrLength(p + d * t - a);
      }

      VrVector3 w = p - a;
      float du = vrDot(d, u), dw = vrDot(d, w), uw = vrDot(u, w);
      float den = uu - du * du;
      float s = den > 1e-6f ? std::clamp((uw - du * dw) / den, 0.0f, 1.0f) : 0.0f;
      onSeg = a + u * s;
      t = vrDot(onSeg - p, d);
      return vrLength(p + d * t - onSeg);
    }

    Drawn* drawnOf(uintptr_t actor) {
      for (Drawn& d : g_drawn)
        if (d.actor == actor)
          return &d;

      return nullptr;
    }

    // The capsule of a bone (its two ends as drawn or as the game has it now)
    bool capsule(const Drawn& d, uint32_t i, const Frame* frames, VrVector3& a, VrVector3& b) {
      if (!d.has[i])
        return false;

      a = frames[i].t;

      if (Bones[i].end) {
        for (uint32_t j = 0; j < BoneCount; j++) {
          if (d.has[j] && !std::strcmp(Bones[j].name, Bones[i].end)) {
            b = frames[j].t;
            return true;
          }
        }

        b = a;
        return true;
      }

      // The head, a hand, a foot: on along the bone before it, this far
      float along = (i == 4 ? 0.20f : i == 13 || i == 16 ? 0.0f : 0.10f) * VrGameUnitsPerMetre;
      VrVector3 way = i > 0 && d.has[i - 1] ? unit(a - frames[i - 1].t, VrVector3 { 0.0f, 0.0f, 1.0f }) : VrVector3 { 0.0f, 0.0f, 1.0f };
      b = a + way * along;
      return true;
    }

    Target& targetOf(uintptr_t actor) {
      for (Target& t : g_targets)
        if (t.actor == actor)
          return t;

      if (g_targets.size() >= 16)
        g_targets.erase(g_targets.begin());

      g_targets.push_back(Target());
      g_targets.back().actor = actor;
      g_targets.back().ref = formId(actor);
      return g_targets.back();
    }

    bool peerDowned(uint32_t ref) {
      VrNvcoopPlayer players[16] = { };
      uint32_t count = std::min(vrNvcoopPlayers(players, 16), 16u);

      for (uint32_t i = 0; ref && i < count; i++)
        if (players[i].character == ref)
          return players[i].downed;

      return false;
    }

    const PeerLimbs* limbsOfActor(uintptr_t actor) {
      for (const PeerLimbs& p : g_peerLimbs)
        if (p.actor == actor && actor)
          return &p;

      return nullptr;
    }

    float ownHealth(float* base) {
      uintptr_t pc = player();

      if (!readable(pc, VrGame::ActorValueOwnerBase + sizeof(uintptr_t)))
        return -1.0f;

      uintptr_t values = pc + VrGame::ActorValueOwnerBase;
      uintptr_t table = rd<uintptr_t>(values, 0);

      if (table < 0x00400000 || table >= 0x01300000)
        return -1.0f;

      auto get = [&] (uintptr_t slot) {
        return reinterpret_cast<ValueFn>(rd<uintptr_t>(table, slot))(values, nullptr, VrGame::AvHealth);
      };

      if (base)
        *base = get(VrGame::AvOwnerBaseFloatSlot);

      return get(VrGame::AvOwnerFloatSlot);
    }

    void spray(uintptr_t actor, uintptr_t node, const VrVector3& at, float lifetime, float scale) {
      if (!actor || !node || !readable(actor, RefParentCell + sizeof(uintptr_t)))
        return;

      uintptr_t cell = rd<uintptr_t>(actor, RefParentCell);

      if (cell)
        reinterpret_cast<TempEffectFn>(TempEffectCreate)(cell, lifetime, SprayModel, 0.0f, 0.0f, 0.0f, at.x, at.y, at.z,
          scale, TempEffectOnNode, node);
    }

    void* soundScript() {
      static void* script = nullptr;
      static bool tried = false;

      if (!tried) {
        tried = true;
        script = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iI\nref rSound\n"
          "Begin Function { rWho, fA, fB, fC }\nset iI to fA\nset rSound to BuildRef 0 iI\nif rSound\n"
          "rWho.PlaySound3D rSound\nendif\nEnd\n");
        Logger::info(script ? "VR: PvP: the flesh hit's sound is the game's (PlaySound3D)" : "VR: PvP: the sound's script did not compile, no sound");
      }

      return script;
    }

    void* bloodScript() {
      static void* script = nullptr;
      static bool tried = false;

      if (!tried) {
        tried = true;
        script = vrNvseCompile("float fA\nfloat fB\nfloat fC\nint iI\nBegin Function { fA, fB, fC }\nset iI to fA\n"
          "TriggerScreenBlood iI\nEnd\n");
        Logger::info(script ? "VR: PvP: the blood on the screen is the game's (TriggerScreenBlood)" : "VR: PvP: TriggerScreenBlood did not compile, no blood on the screen");
      }

      return script;
    }

    void shake(int side, float amplitude, int64_t ms) {
      for (int h = 0; h < 2; h++) {
        float a = side < 0 || side == h ? amplitude : amplitude * 0.4f;
        g_haptic[h]   = std::max(g_haptic[h], std::clamp(a, 0.0f, 1.0f));
        g_hapticNs[h] = std::max(g_hapticNs[h], ms * 1'000'000);
      }

      g_hapticWanted = true;
    }

    // Left 0, right 1, both -1 (by the bone's name)
    int sideOf(const char* bone) {
      if (!bone)
        return -1;

      if (std::strstr(bone, " L "))
        return 0;

      if (std::strstr(bone, " R "))
        return 1;

      return -1;
    }

    // What a hit did here, shown: blood on the screen, the sound, the hands shaken (the game's thread)
    void showHit(const Incoming& in, float lost) {
      const HitPacket& p = in.packet;
      uintptr_t pc = player();
      bool blood = vrOptionsBloodOnScreen();
      int count = std::clamp(1 + int(p.damage / 12.0f), 1, 6);

      if (blood) {
        if (void* script = bloodScript()) {
          float n = float(count);
          vrNvseRunOnMainLoop([script, n] { vrNvseRunNumbers(script, n, 0.0f, 0.0f); }, "PvP screen blood");
        }
      }

      if (void* script = soundScript()) {
        float sound = float(p.kind == 1 ? SoundBlowFlesh : SoundBulletFlesh);
        vrNvseRunOnMainLoop([script, pc, sound] { if (pc) vrNvseRunRefNumbers(script, reinterpret_cast<void*>(pc), sound, 0.0f, 0.0f); }, "PvP hit sound");
      }

      char bone[sizeof(p.bone) + 1] = { };
      std::memcpy(bone, p.bone, sizeof(p.bone));
      int side = sideOf(bone);
      shake(side, std::clamp(0.45f + p.damage / 60.0f, 0.45f, 1.0f), 90 + int(std::min(p.damage, 60.0f) * 2.0f));

      // His blood on our body (not at the head: it is at our eyes)
      if (p.limb != 1 && p.limb != 2 && bone[0]) {
        uintptr_t root = actorRoot(pc);
        uintptr_t node = root ? vrFindGameObject(root, bone, 64) : 0;

        if (node && nodeOk(node)) {
          Frame f = worldOf(node);
          VrVector3 at = f.t + (f.r * VrVector3 { p.local[0], p.local[1], p.local[2] }) * f.s;

          if (finite(at))
            vrNvseRunOnMainLoop([pc, node, at] { spray(pc, node, at, 1.0f, 0.6f); }, "PvP blood on our body");
        }
      }

      g_shown++;

      if (g_logs++ < 200)
        Logger::info(str::format("VR: PvP: hit #", p.seq, " from player ", std::hex, in.peer, std::dec, " shown: our ", LimbName[std::clamp<int>(p.limb, 0, 12)],
          " ('", bone, "'), his damage ", p.damage, ", our health -", lost, " (New Vegas Co-op's) | ",
          blood ? str::format("blood on the screen x", count) : std::string("no blood on the screen (VR menu: Sangue na tela off)"),
          ", ", p.kind == 1 ? "FXMeleeHandFlesh" : "FXBulletImpactFlesh", ", hands shaken ", side == 0 ? "(left harder)" : side == 1 ? "(right harder)" : "(both)",
          " | ", in.heardAt - g_dropAt >= 0.0 ? "heard after the health went down by " : "heard before it went down by ",
          int(std::fabs(in.heardAt - g_dropAt) * 1000.0), " ms"));
    }

    // Our own limb torn off (the game's thread); \p reason: "accumulated" (its own damage reached the threshold) or
    // "knockdown" (the hit that put us down)
    void tearOwn(const Incoming& in, const char* reason) {
      int limb = in.packet.limb;

      if (limb < 1 || limb > 12 || (g_ownMask & (1u << limb)))
        return;

      g_ownMask |= uint16_t(1u << limb);
      g_ownSeq++;
      g_ownSentAt = -100.0;
      g_ownBackSends = 0;
      g_fullSince = -1.0;
      g_healthAtTear = std::max(g_health, 0.0f);
      g_tearsDone++;
      g_ownTornLimb = uint8_t(limb);
      g_ownTornWay = unit(VrVector3 { in.packet.way[0], in.packet.way[1], in.packet.way[2] }, VrVector3 { 0.0f, 0.0f, 0.0f });

      if (vrOptionsBloodOnScreen()) {
        if (void* script = bloodScript())
          vrNvseRunOnMainLoop([script] { vrNvseRunNumbers(script, 8.0f, 0.0f, 0.0f); }, "PvP limb torn: screen blood");
      }

      shake(sideOf(LimbNode[limb]), 1.0f, 300);
      Logger::info(str::format("VR: PvP: our ", LimbName[limb], " (limb ", limb, ") torn off by player ", std::hex, in.peer, std::dec, "'s hit #",
        in.packet.seq, " (", reason, (limb >= 3 && limb <= 12) ? str::format(": ", g_ownLimbDamage[limb], " of ", g_cfg.tearDamage, " damage taken") : std::string(),
        "): gone from our body, told to everyone (lost 0x", std::hex, g_ownMask, std::dec, "); back when revived, healed to full or out of the session"));
    }

    void sendOwnLimbs(uint8_t reason, float health) {
      LimbsPacket p = { };
      p.magic   = VrPvpLimbsMagic;
      p.version = LimbsVersion;
      p.reason  = reason;
      p.mask    = g_ownMask;
      p.seq     = g_ownSeq;
      p.health  = health;

      if (g_ownMask && g_ownTornLimb) {
        p.way[0] = int8_t(std::clamp(g_ownTornWay.x, -1.0f, 1.0f) * 127.0f);
        p.way[1] = int8_t(std::clamp(g_ownTornWay.y, -1.0f, 1.0f) * 127.0f);
        p.way[2] = int8_t(std::clamp(g_ownTornWay.z, -1.0f, 1.0f) * 127.0f);
        p.torn   = g_ownTornLimb;
      }

      vrNetSendToAllPeers(&p, sizeof(p));
    }

    // Our body's limbs as kept (the game's thread)
    void ownLimbsBack(const char* why) {
      if (!g_ownMask)
        return;

      Logger::info(str::format("VR: PvP: our lost limbs (0x", std::hex, g_ownMask, std::dec, ") back: ", why, "; told to everyone (limb damage reset)"));
      g_ownMask = 0;
      g_ownSeq++;
      g_ownSentAt = -100.0;
      g_ownBackSends = 3;
      g_ownSprayed = 0;
      g_ownTornLimb = 0;

      // 14/11: start counting each limb's damage over again (the body is whole)
      for (float& d : g_ownLimbDamage)
        d = 0.0f;
    }

    // ---- 13/11 (follow-up, "perfect" dismemberment): the piece thrown, the stumps, our lost hands and legs ----

    // BSTempEffectDebris (0x00682B00, its only caller 0x004FA897 news 0x24 bytes): a model's havok pieces put in the
    // cell's world with a velocity and a spin, faded out and taken away after its lifetime; a temporary effect (the
    // game's own gibs): never a reference, never in a save, gone with the cell on a load
    using NewFn    = void* (__cdecl*)(uint32_t size);
    using DebrisFn = void* (__fastcall*)(void* self, void* unused, uintptr_t cell, float lifetime, const char* model,
      uintptr_t actor, const float* at, const float* way, const float* velocity, const float* spin, float scale,
      uint32_t queued, uint32_t counted);
    constexpr uintptr_t DebrisCreate     = 0x00682B00;
    constexpr uint8_t   DebrisPrologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x03, 0x0E, 0xF0, 0x00 };
    constexpr uint32_t  DebrisSize       = 0x24;
    constexpr float     GoreLifetime     = 60.0f;

    // DefaultBodyPartData's (FalloutNV.esm 0x00001D, the humans') limb replacement models, read 13/11
    const char* goreModel(int limb) {
      if (limb == 1 || limb == 2)
        return "Gore\\HeadBits01.NIF";

      if (limb >= 3 && limb <= 6)
        return "Gore\\GoreArmGore01.NIF";

      if (limb >= 7 && limb <= 12)
        return "Gore\\GoreLegGore01.NIF";

      return nullptr;
    }

    struct GoreThrown {
      double at = -100.0;
      int    limb = 0;
      std::string whose;
    };
    std::vector<GoreThrown> g_gore;

    // The same numbers in every game from the same tear (its count and limb): the spin and a little aside
    float seeded(uint32_t seed, uint32_t k) {
      uint32_t h = (seed * 2654435761u) ^ (k * 2246822519u);
      h ^= h >> 15; h *= 2654435761u; h ^= h >> 13;
      return float(h & 0xFFFF) / 32767.5f - 1.0f;
    }

    // The limb's piece thrown from the joint, along the hit and up (the game's thread; run on its main loop)
    void throwGore(uintptr_t actor, int limb, VrVector3 at, VrVector3 way, uint32_t seed, const std::string& whose) {
      const char* model = goreModel(limb);

      if (!model || !actor || !readable(actor, RefParentCell + sizeof(uintptr_t)) || !finite(at))
        return;

      // 16/11 (user, online: a huge red polygon with a white "!" when he killed the friend: the engine's missing-model
      // marker): the paths were written with a lone backslash before the file's name in C++, so the game was asked for
      // "GoreHeadBits01.NIF". Each model now looked for once in the game's files (loose or archived); a missing one is
      // never thrown, and said
      static std::map<std::string, bool> exists;
      auto found = exists.find(model);
      if (found == exists.end()) {
        std::vector<uint8_t> bytes;
        bool there = VrGameFile::read((std::string("Data\\Meshes\\") + model).c_str(), 0x1, bytes) && bytes.size() > 16;
        found = exists.emplace(model, there).first;
        Logger::info(str::format("VR: PvP: gore: 'meshes\\", model, "' ", there ? "found" : "NOT found: that piece is never thrown (no missing-model marker)"));
      }
      if (!found->second)
        return;

      if (!VrGameMemory::matches(DebrisCreate, DebrisPrologue, sizeof(DebrisPrologue))) {
        static bool said = false;

        if (!said) {
          said = true;
          Logger::warn("VR: PvP: gore: the game's debris effect (0x00682B00) is not where it was found: no piece thrown");
        }

        return;
      }

      uintptr_t cell = rd<uintptr_t>(actor, RefParentCell);

      if (!cell)
        return;

      // Along the hit (level-ish), up, a little aside by the seed; 2.5 m/s and 1.6 m/s up
      VrVector3 w = unit(VrVector3 { way.x, way.y, 0.0f }, VrVector3 { seeded(seed, 1), seeded(seed, 2), 0.0f });
      w = unit(w, VrVector3 { 1.0f, 0.0f, 0.0f });
      VrVector3 aside = { -w.y, w.x, 0.0f };
      const float u = VrGameUnitsPerMetre;
      VrVector3 velocity = (w * 2.5f + VrVector3 { 0.0f, 0.0f, 1.6f } + aside * (0.4f * seeded(seed, 3))) * u;
      VrVector3 spin = { 6.0f * seeded(seed, 4), 6.0f * seeded(seed, 5), 6.0f * seeded(seed, 6) };
      VrVector3 facing = unit(velocity, VrVector3 { 0.0f, 1.0f, 0.0f });

      void* memory = reinterpret_cast<NewFn>(VrGame::NiNew)(DebrisSize);

      if (!memory)
        return;

      reinterpret_cast<DebrisFn>(DebrisCreate)(memory, nullptr, cell, GoreLifetime, model, 0, &at.x, &facing.x,
        &velocity.x, &spin.x, 1.0f, 0, 0);

      GoreThrown g;
      g.at = now();
      g.limb = limb;
      g.whose = whose;

      if (g_gore.size() < 32)
        g_gore.push_back(g);

      Logger::info(str::format("VR: PvP: gore: '", model, "' (DefaultBodyPartData's limb replacement) thrown from ", whose, " ", LimbName[limb],
        " at ", int(at.x), " ", int(at.y), " ", int(at.z), ", ", int(vrLength(velocity) / u * 10.0f) / 10.0f, " m/s along the hit and up (seed ", seed,
        "), with havok, ", GoreLifetime, " s (a temporary effect: never in a save)"));
    }

    // The stumps' blood: sprayed now and then from each lost limb's joint (ours)
    double g_stumpNext[13] = { };
    uint32_t g_stumpCount[13] = { };

    // The first-person arms' joints where the last eye drew them (world), and when
    VrVector3 g_fpJoint[2] = { };
    double    g_fpJointAt[2] = { -100.0, -100.0 };

    // What is applied to us now (logged when it changes)
    struct Applied {
      bool  hand[2] = { };
      int   legs = 0;
      float limp = 0.0f;
      bool  front = false;
    } g_applied;
    bool g_frontForced = false;

    int ownArmLimb(uint16_t mask, uint32_t hand) {
      int upper = hand ? 5 : 3, fore = hand ? 6 : 4;
      return (mask & (1u << upper)) ? upper : (mask & (1u << fore)) ? fore : 0;
    }

    int ownLegLimb(uint16_t mask, uint32_t side) {
      for (int limb : { side ? 10 : 7, side ? 11 : 8, side ? 12 : 9 })
        if (mask & (1u << limb))
          return limb;

      return 0;
    }

    // 14/11 (online: the friend's spikes after a revive, both skeletons asked to be checked): any limb bone left at the
    // tear's nought scale on the third-person AND the first-person skeleton put back to 1, whatever g_ownSaved holds;
    // on every revive and load (and once the lost limbs come back). Only our own nought (< 0.05): a body mod's scale stays
    bool     g_limbSweep = true;
    bool     g_wasLoading = false;

    void limbSweep(const char* why) {
      if (!g_limbSweep || g_ownMask)
        return;

      uintptr_t pc = player();

      if (!pc || !readable(pc, VrGame::PlayerFirstPersonRoot + sizeof(uintptr_t)))
        return;

      uintptr_t roots[2] = { actorRoot(pc), rd<uintptr_t>(pc, VrGame::PlayerFirstPersonRoot) };
      const char* const rootNames[2] = { "third-person", "first-person" };
      uint8_t update[24] = { };
      std::string fixed;

      for (int r = 0; r < 2; r++) {
        if (!roots[r] || !nodeOk(roots[r]))
          continue;

        for (int limb = 1; limb <= 12; limb++) {
          if (limb == 2)
            continue;  // the same node as the head's

          uintptr_t node = vrFindGameObject(roots[r], LimbNode[limb], 64);

          if (!node || !nodeOk(node))
            continue;

          float scale = rd<float>(node, VrGame::ObjectLocalScale);

          if (std::isfinite(scale) && scale >= 0.05f)
            continue;

          wr(node, VrGame::ObjectLocalScale, 1.0f);
          reinterpret_cast<ObjectUpdateFn>(VrGame::ObjectUpdate)(node, nullptr, update);
          fixed += str::format(fixed.empty() ? "" : ", ", rootNames[r], " '", LimbNode[limb], "' (was ", scale, ")");
        }
      }

      g_ownSaved.clear();
      Logger::info(fixed.empty() ? str::format("VR: PvP: limb sweep (", why, "): both skeletons whole (no limb bone left at nought)")
                                 : str::format("VR: PvP: limb sweep (", why, "): put back to scale 1: ", fixed));
    }

    void count10s(double t) {
      if (t - g_countsAt < 10.0)
        return;

      if (g_sent || g_heard || g_tearsAsked || g_tearsDone || g_notShown)
        Logger::info(str::format("VR: PvP in 10 s: our hits on other players sent ", g_sent, " (", g_moved, " moved onto the drawn body, ",
          g_moved ? g_movedCm / float(g_moved) : 0.0f, " cm on average), theirs heard ", g_heard, ", shown ", g_shown, ", not shown ", g_notShown,
          " (no health lost: friendly fire off?) | tears asked ", g_tearsAsked, ", ours torn ", g_tearsDone, " | our lost limbs 0x", std::hex, g_ownMask, std::dec));

      g_sent = g_heard = g_shown = g_notShown = g_moved = g_tearsAsked = g_tearsDone = 0;
      g_movedCm = 0.0f;
      g_countsAt = t;
    }

  }


  void vrPvpConfigure(bool hits, bool dismember, float tearDamage, bool tearOnDown) {
    g_cfg.hits       = hits;
    g_cfg.dismember  = dismember;
    g_cfg.tearDamage = std::isfinite(tearDamage) && tearDamage > 1.0f ? tearDamage : 100.0f;
    g_cfg.tearOnDown = tearOnDown;
    Logger::info(str::format("VR: PvP: hits between players ", hits ? "shown on both sides (d3d9.vrNetPvpHits)" : "as New Vegas Co-op has them (d3d9.vrNetPvpHits=False)",
      "; limbs torn off ", dismember ? str::format("after ", g_cfg.tearDamage, " of damage on an arm or a leg", tearOnDown ? ", and the one whose hit put him down" : "")
                                     : std::string("never (d3d9.vrNetPvpDismember=False)")));
  }


  void vrPvpConfigureLimbs(bool gore, bool ownLimbs, float limpSpeed) {
    g_cfg.gore      = gore;
    g_cfg.ownHands  = ownLimbs;
    g_cfg.limpSpeed = std::isfinite(limpSpeed) && limpSpeed > 0.2f && limpSpeed < 6.0f ? limpSpeed : 1.3f;
    Logger::info(str::format("VR: PvP: a torn limb's piece ", gore ? "thrown (the game's gore, d3d9.vrNetPvpGore)" : "not thrown (d3d9.vrNetPvpGore=False)",
      "; our own lost limbs ", ownLimbs ? str::format("felt: the first-person arm gone and its hand blocked, a torn right arm passes the gun to the left, "
      "a torn leg limps at ", g_cfg.limpSpeed, " m/s (d3d9.vrNetPvpOwnLimbs, d3d9.vrNetPvpLimpSpeed)") : std::string("drawn on the body only (d3d9.vrNetPvpOwnLimbs=False)")));
  }


  void vrPvpBeforeHitMarks(uintptr_t actor, uint8_t* hitData) {
    if (!g_cfg.hits || !hitData || !readable(reinterpret_cast<uintptr_t>(hitData), HitDataImpactWay + sizeof(VrVector3)))
      return;

    uintptr_t target = *reinterpret_cast<const uintptr_t*>(hitData + HitDataTarget);
    target = target ? target : actor;

    if (!target || !vrNetIsPeerCharacter(target))
      return;

    VrVector3 at  = *reinterpret_cast<const VrVector3*>(hitData + HitDataImpactAt);
    VrVector3 way = *reinterpret_cast<const VrVector3*>(hitData + HitDataImpactWay);
    uintptr_t shooter = *reinterpret_cast<const uintptr_t*>(hitData + HitDataShooter);
    float damage = *reinterpret_cast<const float*>(hitData + HitDataHealthDamage);
    int32_t part = *reinterpret_cast<const int32_t*>(hitData + HitDataPart);
    bool shot = *reinterpret_cast<const uintptr_t*>(hitData + HitDataProjectile) != 0;
    uintptr_t pc = player();
    bool ours = shooter && (shooter == pc || vrNvcoopIsOwnedShooter(formId(shooter)));

    if (!finite(at) || (at.x == 0.0f && at.y == 0.0f && at.z == 0.0f))
      return;

    VrVector3 from = shooter && readable(shooter, VrGame::RefLocation + sizeof(VrVector3))
      ? rd<VrVector3>(shooter, VrGame::RefLocation) + VrVector3 { 0.0f, 0.0f, 1.2f * VrGameUnitsPerMetre } : at - way * 100.0f;
    way = unit(way, unit(at - from, VrVector3 { 0.0f, 1.0f, 0.0f }));

    double t = now();
    std::lock_guard<std::recursive_mutex> lock(g_lock);

    // A blade's blow is where it touched (vr_decals put it there): only the shots are moved
    VrVector3 touched;
    bool melee = vrMeleeDealingAt(touched);

    Drawn* d = drawnOf(target);
    uintptr_t root = actorRoot(target);
    int found = -1;
    VrVector3 drawnAt = at;
    float movedCm = 0.0f;

    if (d && d->root == root && t - d->at < 0.5) {
      // The game's bones now (his own pose here), the drawn ones of last frame
      Frame current[BoneCount];
      bool ok = true;

      for (uint32_t i = 0; i < BoneCount && ok; i++) {
        if (!d->has[i])
          continue;

        ok = nodeOk(d->node[i]);

        if (ok)
          current[i] = worldOf(d->node[i]);
      }

      const PeerLimbs* lost = limbsOfActor(target);

      if (ok && !melee) {
        // The shot's line, from 3 m before the hit along its way: the first drawn capsule it goes into, or the nearest
        VrVector3 p = at - way * (3.0f * VrGameUnitsPerMetre);
        float bestT = 1e30f, nearest = 1e30f;
        int nearestBone = -1;
        VrVector3 nearestOn = { };

        for (uint32_t i = 0; i < BoneCount; i++) {
          VrVector3 a, b;

          if (!capsule(*d, i, d->frame, a, b))
            continue;

          int8_t limb = Bones[i].limb;

          if (lost && limb > 0 && limb < 16 && (lost->mask & (1u << limb)))
            continue;

          float lt = 0.0f;
          VrVector3 on;
          float dist = lineSegment(p, way, a, b, lt, on);
          float r = Bones[i].radius * VrGameUnitsPerMetre * d->frame[i].s;

          if (dist < r) {
            float enter = lt - std::sqrt(std::max(r * r - dist * dist, 0.0f));

            if (enter > -r && enter < bestT) {
              bestT = enter;
              found = int(i);
            }
          } else if (dist < nearest) {
            nearest = dist;
            nearestBone = int(i);
            nearestOn = on;
          }
        }

        if (found >= 0) {
          drawnAt = p + way * bestT;
        } else if (nearestBone >= 0 && nearest < 0.6f * VrGameUnitsPerMetre) {
          found = nearestBone;
          float lt = 0.0f;
          VrVector3 on;
          VrVector3 a, b;
          capsule(*d, uint32_t(found), d->frame, a, b);
          lineSegment(p, way, a, b, lt, on);
          VrVector3 out = unit((p + way * lt) - on, way * -1.0f);
          drawnAt = on + out * (Bones[found].radius * VrGameUnitsPerMetre * d->frame[found].s);
        }
      } else if (ok && melee) {
        // A blow: the bone nearest where it touched, as drawn
        float nearest = 1e30f;

        for (uint32_t i = 0; i < BoneCount; i++) {
          VrVector3 a, b;

          if (!capsule(*d, i, d->frame, a, b))
            continue;

          VrVector3 ab = b - a;
          float len2 = vrDot(ab, ab);
          float s = len2 > 1e-6f ? std::clamp(vrDot(at - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
          float dist = vrLength(at - (a + ab * s));

          if (dist < nearest) {
            nearest = dist;
            found = int(i);
          }
        }

        drawnAt = at;
      }

      if (found >= 0) {
        // In the bone's frame as drawn, then back out of it as the game has it now: the game's marks follow the bone
        const Frame& df = d->frame[found];
        VrVector3 local = (vrTranspose(df.r) * (drawnAt - df.t)) * (1.0f / df.s);
        const Frame& cf = current[found];
        VrVector3 now3 = cf.t + (cf.r * local) * cf.s;

        if (finite(now3) && finite(local)) {
          *reinterpret_cast<VrVector3*>(hitData + HitDataImpactAt) = now3;
          movedCm = vrLength(now3 - at) / VrGameUnitsPerMetre * 100.0f;
          g_moved++;
          g_movedCm += movedCm;

          Outgoing o;
          o.actor = target;
          HitPacket& h = o.packet;
          h.magic     = VrPvpHitMagic;
          h.version   = PacketVersion;
          h.kind      = melee || !shot ? 1 : 0;
          h.limb      = Bones[found].limb;
          h.flags     = uint8_t((ours ? FlagOurs : 0) | FlagOnDrawn);
          h.victimRef = formId(target);
          h.damage    = std::isfinite(damage) ? std::max(damage, 0.0f) : 0.0f;
          std::memcpy(h.at, &drawnAt, sizeof(h.at));
          std::memcpy(h.way, &way, sizeof(h.way));
          std::memcpy(h.local, &local, sizeof(h.local));
          VrVector3 localWay = vrTranspose(df.r) * way;
          std::memcpy(h.localWay, &localWay, sizeof(h.localWay));
          std::memcpy(h.from, &from, sizeof(h.from));
          std::strncpy(h.bone, Bones[found].name, sizeof(h.bone) - 1);

          // His drawn body flinches
          Flinch& f = g_flinches[g_seq % 8];
          f.actor = target;
          f.limb = h.limb;
          f.way = way;
          f.strength = std::clamp(0.35f + h.damage / 40.0f, 0.35f, 1.0f);
          f.at = t;

          if (ours) {
            h.seq = ++g_seq;
            // A hit felt in the gun's hand (as a hit marker)
            shake(1, 0.3f, 35);
            Target& tg = targetOf(target);
            int8_t limb = h.limb;
            bool downNow = peerDowned(tg.ref);

            if (limb >= 0 && limb <= 12)
              tg.limbDamage[limb] += h.damage;

            tg.lastHitAt = t;
            tg.lastLimb = limb;
            tg.lastWay = way;
            tg.downAtHit = downNow;

            if (!downNow)
              tg.downTearDone = false;

            // An arm or a leg with enough of our damage: asked torn off (once in 3 s)
            if (g_cfg.dismember && limb >= 3 && limb <= 12 && tg.limbDamage[limb] >= g_cfg.tearDamage
             && !(lost && (lost->mask & (1u << limb))) && t - tg.askedAt[limb] > 3.0) {
              h.flags |= FlagTear;
              tg.askedAt[limb] = t;
              g_tearsAsked++;
              Logger::info(str::format("VR: PvP: tear asked: his ", LimbName[limb], " (limb ", int(limb), ") took ", tg.limbDamage[limb],
                " of our damage (d3d9.vrNetPvpTearDamage ", g_cfg.tearDamage, "), character ", std::hex, tg.ref, std::dec));
            }

            if (g_out.size() < 32)
              g_out.push_back(o);
          }

          if (g_logs++ < 200)
            Logger::info(str::format("VR: PvP: hit on another player's character ", std::hex, formId(target), " by ", ours ? "us" : "someone else here",
              " (shooter ", formId(shooter), std::dec, "): ", melee ? "a blow" : shot ? "a shot" : "a hit", " on his ", LimbName[std::clamp<int>(h.limb, 0, 12)],
              " ('", Bones[found].name, "', the game said part ", part, "), damage ", h.damage, " | its marks moved ", int(movedCm), " cm onto the body drawn",
              ours ? str::format(" | sent as #", h.seq, (h.flags & FlagTear) ? " (tear asked)" : "") : std::string(" | not sent (his game has its own)")));

          return;
        }
      }
    }

    // Not drawn lately (or nothing near the shot): left where the game made it, still told
    if (ours) {
      Outgoing o;
      o.actor = target;
      HitPacket& h = o.packet;
      h.magic     = VrPvpHitMagic;
      h.version   = PacketVersion;
      h.kind      = melee || !shot ? 1 : 0;
      h.limb      = int8_t(part >= 0 && part <= 12 ? part : 0);
      h.flags     = FlagOurs;
      h.seq       = ++g_seq;
      h.victimRef = formId(target);
      h.damage    = std::isfinite(damage) ? std::max(damage, 0.0f) : 0.0f;
      std::memcpy(h.at, &at, sizeof(h.at));
      std::memcpy(h.way, &way, sizeof(h.way));
      std::memcpy(h.from, &from, sizeof(h.from));

      if (g_out.size() < 32)
        g_out.push_back(o);

      if (g_logs++ < 200)
        Logger::info(str::format("VR: PvP: hit on another player's character ", std::hex, formId(target), std::dec, " by us, part ", part, ", damage ", h.damage,
          ": his drawn body not known (", d ? "drawn too long ago or remade" : "not drawn yet", "), the game's place kept | sent as #", h.seq));
    }
  }


  void vrPvpRemoteDrawn(uintptr_t actor, uintptr_t root, const VrPvpPoseHooks& hooks) {
    if (!g_cfg.hits || !actor || !root)
      return;

    // Called for every NPC posed from the other game too: the players' characters (New Vegas Co-op's list, kept by the
    // tick) looked at first
    {
      uint32_t id = formId(actor);
      bool listed = false, any = false;

      for (const auto& ref : g_playerRefs) {
        uint32_t r = ref.load();
        any = any || r;
        listed = listed || (r && r == id);
      }

      if ((any && !listed) || !vrNetIsPeerCharacter(actor))
        return;
    }

    double t = now();
    std::lock_guard<std::recursive_mutex> lock(g_lock);

    // His bones as drawn (found again when his model is remade)
    Drawn* d = drawnOf(actor);

    if (!d) {
      d = &g_drawn[0];

      for (Drawn& e : g_drawn)
        if (e.at < d->at)
          d = &e;

      *d = Drawn();
      d->actor = actor;
    }

    if (d->root != root) {
      d->root = root;
      std::fill(std::begin(d->node), std::end(d->node), uintptr_t(0));

      vrVisitGameObjects(root, 64, [&] (uintptr_t node, uint32_t) {
        const char* name = rd<const char*>(node, VrGame::ObjectName);

        if (!name || !readable(reinterpret_cast<uintptr_t>(name), 4))
          return;

        for (uint32_t i = 0; i < BoneCount; i++)
          if (!d->node[i] && !std::strcmp(name, Bones[i].name))
            d->node[i] = node;
      });
    }

    for (uint32_t i = 0; i < BoneCount; i++) {
      d->has[i] = d->node[i] && nodeOk(d->node[i]);

      if (d->has[i])
        d->frame[i] = worldOf(d->node[i]);
    }

    d->at = t;

    // A hit's flinch: the trunk (or the head, the arm, the thigh hit) thrown along the shot, back in a third of a second
    for (Flinch& f : g_flinches) {
      double age = t - f.at;

      if (f.actor != actor || age < 0.0 || age > 0.35)
        continue;

      float rise = float(std::min(age / 0.06, 1.0));
      float fall = float(std::max(0.0, 1.0 - (age - 0.06) / 0.29));
      float amount = f.strength * (age < 0.06 ? rise : fall);
      const char* name = f.limb == 1 || f.limb == 2 ? "Bip01 Neck1"
                       : f.limb == 3 || f.limb == 4 ? "Bip01 L UpperArm" : f.limb == 5 || f.limb == 6 ? "Bip01 R UpperArm"
                       : f.limb >= 7 && f.limb <= 9 ? "Bip01 L Thigh" : f.limb >= 10 ? "Bip01 R Thigh" : "Bip01 Spine1";
      float most = f.limb == 1 || f.limb == 2 ? 18.0f : f.limb >= 3 && f.limb <= 6 ? 25.0f : f.limb >= 7 ? 10.0f : 12.0f;
      uintptr_t node = vrFindGameObject(root, name, 64);

      if (!node || !nodeOk(node))
        continue;

      Frame w = worldOf(node);
      VrVector3 boneWay = { w.r.m[0][0], w.r.m[1][0], w.r.m[2][0] };
      VrVector3 k = cross(f.limb == 0 ? VrVector3 { 0.0f, 0.0f, 1.0f } : boneWay, f.way);

      if (vrLength(k) < 1e-3f)
        continue;

      k = unit(k, VrVector3 { 1.0f, 0.0f, 0.0f });
      uintptr_t parent = rd<uintptr_t>(node, VrGame::ObjectParent);
      VrGameRotation parentRot;

      if (parent && nodeOk(parent))
        parentRot = rd<VrGameRotation>(parent, VrGame::ObjectWorldRotation);

      if (hooks.save)
        hooks.save(node);

      VrGameRotation wanted = axisTurn(k, amount * most * 0.0174533f) * w.r;
      wr(node, VrGame::ObjectLocalRotation, vrTranspose(parentRot) * wanted);

      if (hooks.refresh)
        hooks.refresh(node);
    }

    // His lost limbs: their bones made nought (the drawn body only; put back by vr_body after the eyes)
    PeerLimbs* lost = nullptr;

    for (PeerLimbs& p : g_peerLimbs)
      if (p.actor == actor)
        lost = &p;

    if (lost && lost->mask && g_cfg.dismember) {
      uint16_t newly = uint16_t(lost->mask & ~lost->drawnMask);

      for (int limb = 1; limb <= 12; limb++) {
        if (!(lost->mask & (1u << limb)))
          continue;

        uintptr_t node = vrFindGameObject(root, LimbNode[limb], 64);

        if (!node || !nodeOk(node))
          continue;

        Frame w = worldOf(node);

        if (hooks.save)
          hooks.save(node);

        wr(node, VrGame::ObjectLocalScale, 0.001f);

        if (hooks.refresh)
          hooks.refresh(node);

        if (newly & (1u << limb)) {
          uintptr_t parent = rd<uintptr_t>(node, VrGame::ObjectParent);
          VrVector3 at = w.t;
          vrNvseRunOnMainLoop([actor, parent, at] { spray(actor, parent, at, 3.0f, 1.3f); }, "PvP limb torn: blood at the joint");
          Logger::info(str::format("VR: PvP: player ", std::hex, lost->peer, "'s ", std::dec, LimbName[limb], " drawn gone on his character ", std::hex,
            formId(actor), std::dec, " ('", LimbNode[limb], "' made nought, blood sprayed at the joint)"));

          // The newest one torn: its piece thrown, as his own game throws it (the same way and seed)
          if (lost->torn == limb && g_cfg.gore) {
            VrVector3 way = lost->way;
            uint32_t seed = lost->seq * 16u + uint32_t(limb);
            std::string whose = str::format("player ", std::hex, lost->peer, std::dec, "'s");
            vrNvseRunOnMainLoop([actor, limb, at, way, seed, whose] {
              std::lock_guard<std::recursive_mutex> l(g_lock);
              throwGore(actor, limb, at, way, seed, whose);
            }, "PvP limb torn: its piece thrown");
          }
        }
      }

      lost->drawnMask = lost->mask;
    } else if (lost && !lost->mask && lost->drawnMask) {
      Logger::info(str::format("VR: PvP: player ", std::hex, lost->peer, "'s limbs drawn back on his character ", formId(actor), std::dec));
      lost->drawnMask = 0;
    }
  }


  void vrPvpHeard(uint64_t peer, const uint8_t* data, uint32_t size) {
    if (!data || size < sizeof(uint32_t))
      return;

    uint32_t magic = 0;
    std::memcpy(&magic, data, sizeof(magic));
    double t = now();
    std::lock_guard<std::recursive_mutex> lock(g_lock);

    if (magic == VrPvpHitMagic) {
      if (size != sizeof(HitPacket) || !g_cfg.hits)
        return;

      Incoming in;
      std::memcpy(&in.packet, data, sizeof(HitPacket));
      in.peer = peer;
      in.heardAt = t;
      HitPacket& p = in.packet;

      if (p.version != PacketVersion || p.limb < 0 || p.limb > 12 || !std::isfinite(p.damage) || p.damage < 0.0f || p.damage > 10000.0f)
        return;

      for (float v : p.local)
        if (!std::isfinite(v) || std::fabs(v) > 1000.0f)
          return;

      p.bone[sizeof(p.bone) - 1] = 0;

      for (const Incoming& known : g_in)
        if (known.peer == peer && known.packet.seq == p.seq)
          return;

      // 17/11 (gun parry, vrMeleeGunGuarding): another player's blow (blade/blunt) while our gun is held across the face: NVCoop
      // already took its damage from us, given back now (RestoreAV Health); no limb damage counted; the parry's clang at him.
      // He is another player's own character: not staggered here (his game moves him)
      static std::vector<std::pair<uint64_t, uint32_t>> parried;
      for (const auto& done : parried)
        if (done.first == peer && done.second == p.seq)
          return;
      if (p.kind == 1 && !(p.flags & FlagDownTear) && p.damage > 0.0f && vrMeleeGunGuarding()) {
        if (parried.size() >= 32)
          parried.erase(parried.begin());
        parried.emplace_back(peer, p.seq);
        static void* restore = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\nrWho.RestoreAV Health fA\nEnd\n");
        uintptr_t pc = player();
        float back = p.damage;
        if (restore && pc)
          vrNvseRunOnMainLoop([pc, back] { vrNvseRunRefNumbers(restore, reinterpret_cast<void*>(pc), back, 0.0f, 0.0f); }, "PvP: gun parry");
        uintptr_t him = vrNetPeerCharacterOf(peer);
        if (him)
          vrMeleeHitSound(him, true);
        static uint32_t parryLogs = 0;
        if (parryLogs++ < 60)
          Logger::info(str::format("VR: PvP: defesa com a arma: golpe #", p.seq, " do jogador ", std::hex, peer, std::dec, " (", p.damage,
            " de dano) defendido: vida devolvida", restore ? "" : " - script NAO compilou", ", sem dano no membro, som do bloqueio", him ? "" : " (personagem dele nao achado: sem som)"));
        return;
      }

      if (g_in.size() >= 32)
        g_in.erase(g_in.begin());

      g_in.push_back(in);
      g_heard++;

      if (g_logs++ < 200)
        Logger::info(str::format("VR: PvP: hit #", p.seq, " heard from player ", std::hex, peer, std::dec, ": our ", LimbName[p.limb], " ('", p.bone,
          "'), damage ", p.damage, (p.flags & FlagTear) ? ", tear asked" : "", (p.flags & FlagDownTear) ? ", tear asked (the hit that put us down)" : "",
          (p.flags & FlagOnDrawn) ? "" : " (not on his drawn body)"));
      return;
    }

    if (magic == VrPvpLimbsMagic) {
      if (size != sizeof(LimbsPacket))
        return;

      LimbsPacket p;
      std::memcpy(&p, data, sizeof(p));

      if (p.version < 1 || p.version > LimbsVersion)
        return;

      PeerLimbs* entry = nullptr;

      for (PeerLimbs& e : g_peerLimbs)
        if (e.peer == peer)
          entry = &e;

      if (!entry) {
        if (g_peerLimbs.size() >= 16)
          g_peerLimbs.erase(g_peerLimbs.begin());

        g_peerLimbs.push_back(PeerLimbs());
        entry = &g_peerLimbs.back();
        entry->peer = peer;
      }

      // An older count is late (his newer already here)
      if (entry->heardAt > -50.0 && int32_t(p.seq - entry->seq) < 0)
        return;

      uint16_t mask = uint16_t(p.mask & 0x1FFE);

      if (mask != entry->mask)
        Logger::info(str::format("VR: PvP: player ", std::hex, peer, " says his lost limbs are 0x", mask, std::dec, " (was 0x", std::hex, entry->mask, std::dec,
          p.reason == 1 ? "; torn" : p.reason == 2 ? "; back" : "", ", his health ", p.health, ")"));

      entry->mask = mask;
      entry->seq = p.seq;
      entry->heardAt = t;

      if (p.version >= 2 && p.torn >= 1 && p.torn <= 12) {
        entry->torn = p.torn;
        entry->way  = VrVector3 { float(p.way[0]) / 127.0f, float(p.way[1]) / 127.0f, float(p.way[2]) / 127.0f };
      } else if (!mask) {
        entry->torn = 0;
      }
    }
  }


  void vrPvpNetTick() {
    double t = now();
    std::vector<Outgoing> out;

    {
      std::lock_guard<std::recursive_mutex> lock(g_lock);
      out.swap(g_out);

      // Our health: its drops (New Vegas Co-op's damage shows up here)
      float base = 0.0f;
      float health = ownHealth(&base);

      if (health >= 0.0f && std::isfinite(health)) {
        if (g_health >= 0.0f && health < g_health - 0.25f) {
          g_drop = g_health - health;
          g_dropAt = t;
        }

        g_health = health;
        // The most seen (the base value leaves out the perks' and the gear's): "healed to full" against it
        g_healthMost = std::max(g_healthMost, std::max(health, base));

        // Whether our health really dipped (co-op FF may never drop it; then this stays false and the heal-reset below
        // never wipes the limb damage we are adding up)
        if (g_healthMost > 1.0f && health < g_healthMost * 0.9f)
          g_hpDipped = true;

        // 14/11 (reset on heal): we were hurt (health dipped) and are back at nearly full with no limb lost: the
        // weakening is forgotten (a fight's hits do not carry over to tear a limb in a later, separate one). Reading
        // health is only for THIS reset; the tear itself never waits for health. Without a real dip, nothing is wiped.
        if (!g_ownMask && g_cfg.dismember && g_hpDipped && g_healthMost > 1.0f && health >= g_healthMost * 0.98f) {
          float most = 0.0f;
          int which = 0;

          for (int l = 3; l <= 12; l++)
            if (g_ownLimbDamage[l] > most) {
              most = g_ownLimbDamage[l];
              which = l;
            }

          g_hpDipped = false;  // the dip is over; wait for the next real one

          if (most > 0.5f) {
            for (float& d : g_ownLimbDamage)
              d = 0.0f;

            Logger::info(str::format("VR: PvP: healed to full with no limb lost: each limb's running damage reset (was up to ",
              most, " on the ", LimbName[which], ")"));
          }
        }
      }

      int downed = vrNvcoopOwnDowned();
      bool inSession = vrNvcoopInSession();

      // The players' characters here (for vrPvpRemoteDrawn's first look)
      {
        VrNvcoopPlayer players[16] = { };
        uint32_t count = std::min(vrNvcoopPlayers(players, 16), 16u);

        for (uint32_t i = 0; i < 16; i++)
          g_playerRefs[i].store(i < count ? players[i].character : 0u);
      }

      // What was heard: shown once our health went down (friendly fire on); the damage added up on the limb it hit; a
      // tear when a limb's own total reaches the threshold (14/11: no wait for health; the co-op's FF may not apply it),
      // or on a knockdown (the downing hit's limb, and the head, while we are down)
      for (size_t i = 0; i < g_in.size(); ) {
        Incoming& in = g_in[i];
        bool hurt = std::fabs(g_dropAt - in.heardAt) <= 1.0;
        bool downTear = (in.packet.flags & FlagDownTear) != 0;
        int  limb = in.packet.limb;
        bool head = limb == 1 || limb == 2;

        if (!in.shown && !downTear && hurt) {
          in.shown = true;
          showHit(in, g_drop);
        }

        // 14/11 (co-op PvP): add this hit's damage to its limb's running total, once. FlagDownTear carries no new damage
        // (it is the downing hit told again), so it is not counted.
        if (!in.accounted) {
          in.accounted = true;

          if (g_cfg.dismember && !downTear && limb >= 1 && limb <= 12 && in.packet.damage > 0.0f) {
            g_ownLimbDamage[limb] += in.packet.damage;

            if ((limb >= 3 && limb <= 12) && g_accLogs < 120) {
              g_accLogs++;
              Logger::info(str::format("VR: PvP: our ", LimbName[limb], " took ", in.packet.damage, " from player ", std::hex, in.peer, std::dec,
                "'s hit #", in.packet.seq, ": ", g_ownLimbDamage[limb], " of ", g_cfg.tearDamage, " to tear (not waiting for health to drop)"));
            }
          }
        }

        // The tear: our own accumulated damage on an arm or a leg, or a knockdown (the downing hit's limb or the head)
        bool torn = (g_ownMask & (1u << limb)) != 0;
        bool accumulated = g_cfg.dismember && limb >= 3 && limb <= 12 && g_ownLimbDamage[limb] >= g_cfg.tearDamage;
        bool knockdown   = g_cfg.dismember && (downTear || head) && downed == 1;
        bool canKnock    = g_cfg.dismember && (downTear || head);  // still waiting for the co-op's downed state

        if (!in.tearDone && !torn && (accumulated || knockdown)) {
          in.tearDone = true;
          tearOwn(in, accumulated ? "accumulated" : "knockdown");
        }

        // Kept a little longer only while a knockdown tear could still come (the co-op reports downed within ~2.5 s);
        // the accumulated total lives in g_ownLimbDamage, so erasing the hit never loses it
        bool waiting = canKnock && !in.tearDone && downed != 1;

        if (t - in.heardAt > (waiting ? 2.5 : 1.0)) {
          if (!in.shown && !downTear && !in.tearDone) {
            g_notShown++;

            if (g_logs++ < 200)
              Logger::info(str::format("VR: PvP: hit #", in.packet.seq, " on our ", LimbName[limb], " from player ", std::hex, in.peer, std::dec,
                " not shown (our health did not drop within 1 s), but its ", in.packet.damage, " damage is counted (", g_ownLimbDamage[limb <= 12 ? limb : 0],
                " of ", g_cfg.tearDamage, ")"));
          }

          if (waiting)
            Logger::info(str::format("VR: PvP: knockdown tear of our ", LimbName[limb], " from player ", std::hex, in.peer, std::dec,
              " not done: we were not down in time (its damage still counts toward the ", g_cfg.tearDamage, " threshold)"));

          g_in.erase(g_in.begin() + i);
          continue;
        }

        i++;
      }

      // Our limbs back: revived, healed to full, out of the session
      if (g_ownMask) {
        bool loading = readable(VrGame::LoadingMenu, sizeof(uintptr_t)) && rd<uintptr_t>(VrGame::LoadingMenu, 0) != 0;

        if (g_wasDowned == 1 && downed == 0)
          ownLimbsBack("revived");
        else if (loading)
          ownLimbsBack("a load (respawn or a save loaded)");
        else if (!inSession)
          ownLimbsBack("out of the session");
        else if (downed != 1 && g_healthMost > 1.0f && health >= g_healthMost * 0.98f && health > g_healthAtTear + 1.0f) {
          if (g_fullSince < 0.0)
            g_fullSince = t;
          else if (t - g_fullSince > 1.0)
            ownLimbsBack("healed to full");
        } else {
          g_fullSince = -1.0;
        }
      }

      // 14/11: whatever the mask, both skeletons swept on a revive and on a load (after the restore above)
      {
        bool loadingNow = readable(VrGame::LoadingMenu, sizeof(uintptr_t)) && rd<uintptr_t>(VrGame::LoadingMenu, 0) != 0;

        if (g_wasDowned == 1 && downed == 0)
          limbSweep("revived");
        else if (g_wasLoading && !loadingNow)
          limbSweep("after a load");

        g_wasLoading = loadingNow;
      }

      g_wasDowned = downed;

      // Ours told: at once when it changed, again every 2 s while one is lost, three times when they came back
      if ((g_ownMask && t - g_ownSentAt > 2.0) || (!g_ownMask && g_ownBackSends && t - g_ownSentAt > 0.5)) {
        sendOwnLimbs(g_ownMask ? (g_ownSentAt < -50.0 ? 1 : 0) : 2, health);
        g_ownSentAt = t;

        if (!g_ownMask)
          g_ownBackSends--;
      }

      // The others': each on the character drawn for him; forgotten when silent 8 s
      for (size_t i = 0; i < g_peerLimbs.size(); ) {
        PeerLimbs& p = g_peerLimbs[i];

        if (t - p.heardAt > 8.0) {
          if (p.mask)
            Logger::info(str::format("VR: PvP: player ", std::hex, p.peer, std::dec, "'s lost limbs not heard for 8 s: drawn back"));

          g_peerLimbs.erase(g_peerLimbs.begin() + i);
          continue;
        }

        p.actor = vrNetPeerCharacterOf(p.peer);
        i++;
      }

      // The limb whose hit of ours put him down (within 2.5 s: his down comes through New Vegas Co-op)
      if (g_cfg.dismember && g_cfg.tearOnDown) {
        for (Target& tg : g_targets) {
          if (tg.downTearDone || tg.downAtHit || t - tg.lastHitAt > 2.5 || tg.lastLimb < 1 || tg.lastLimb > 12)
            continue;

          if (!peerDowned(tg.ref))
            continue;

          tg.downTearDone = true;
          const PeerLimbs* lost = limbsOfActor(tg.actor);

          if (lost && (lost->mask & (1u << tg.lastLimb)))
            continue;

          Outgoing o;
          o.actor = tg.actor;
          o.packet.magic = VrPvpHitMagic;
          o.packet.version = PacketVersion;
          o.packet.limb = tg.lastLimb;
          o.packet.flags = FlagOurs | FlagDownTear;
          o.packet.seq = ++g_seq;
          o.packet.victimRef = tg.ref;
          std::memcpy(o.packet.way, &tg.lastWay, sizeof(o.packet.way));
          std::strncpy(o.packet.bone, LimbNode[tg.lastLimb], sizeof(o.packet.bone) - 1);
          out.push_back(o);
          g_tearsAsked++;
          Logger::info(str::format("VR: PvP: tear asked: our hit on his ", LimbName[tg.lastLimb], " put him down (character ", std::hex, tg.ref, std::dec, ")"));
        }
      }

      // 13/11 (follow-up): what our lost limbs do to us, logged when it changes; the Pip-Boy in front while the left arm
      // is lost (the user's own choice given back after); the stumps' blood; the pieces' end
      {
        Applied a;
        a.hand[0] = vrPvpHandLost(0);
        a.hand[1] = vrPvpHandLost(1);
        a.legs    = (ownLegLimb(g_ownMask, 0) ? 1 : 0) + (ownLegLimb(g_ownMask, 1) ? 1 : 0);
        a.limp    = a.legs && g_cfg.ownHands && g_cfg.dismember ? (a.legs == 2 ? 0.5f : g_cfg.limpSpeed) : 0.0f;
        a.front   = a.hand[0];

        for (uint32_t h = 0; h < 2; h++) {
          if (a.hand[h] != g_applied.hand[h])
            Logger::info(a.hand[h] ? str::format("VR: PvP: our ", h ? "right" : "left", " arm lost (", LimbName[ownArmLimb(g_ownMask, h)],
                                       "): gone in first person, its hand blocked", h ? "; a gun out in it passes to the left hand (MODWVR's passing; a hand-to-hand weapon is let go)" : "")
                                   : str::format("VR: PvP: our ", h ? "right" : "left", " arm back: drawn and its hand the game's again"));
        }

        if (a.legs != g_applied.legs || (a.limp > 0.0f) != (g_applied.limp > 0.0f))
          Logger::info(a.legs ? str::format("VR: PvP: ", a.legs == 2 ? "both legs" : "a leg", " lost: the pace held to ", a.legs == 2 ? "a crawl (0.5 m/s)"
                                  : str::format("a limp (", g_cfg.limpSpeed, " m/s, rising and falling with the steps)"), ", no sprint (by place: the speed multiplier untouched)")
                              : std::string("VR: PvP: our legs back: the pace and the sprint the game's again"));

        if (a.front && (!g_frontForced || !vrPipBoyInFront())) {
          if (!g_frontForced)
            Logger::info(str::format("VR: PvP: the left arm lost: the Pip-Boy opens on the panel in front (as the VR menu's 'Na frente'; the wrist's gesture still opens it), was ",
              vrPipBoyInFront() ? "in front already" : "on the wrist"));

          g_frontForced = true;
          vrSetPipBoyInFront(true);
        } else if (!a.front && g_frontForced) {
          g_frontForced = false;
          vrSetPipBoyInFront(vrOptionsPipBoyInFront());
          Logger::info(str::format("VR: PvP: the left arm back: the Pip-Boy ", vrOptionsPipBoyInFront() ? "in front (the VR menu's choice)" : "on the wrist again"));
        }

        g_applied = a;

        // The stumps: sprayed at once, then at 0.6, 1.2, 2, 3 s, then every 5 s while lost
        uintptr_t pc = player();
        uintptr_t root = actorRoot(pc);

        for (int limb = 1; limb <= 12 && pc && root; limb++) {
          if (!(g_ownMask & (1u << limb)) || !g_cfg.dismember || t < g_stumpNext[limb])
            continue;

          static const float Gaps[] = { 0.6f, 0.6f, 0.8f, 1.0f };
          uint32_t n = g_stumpCount[limb]++;
          g_stumpNext[limb] = t + (n < 4 ? Gaps[n] : 5.0f);
          uintptr_t node = vrFindGameObject(root, LimbNode[limb], 64);
          uintptr_t parent = node && nodeOk(node) ? rd<uintptr_t>(node, VrGame::ObjectParent) : 0;

          if (!parent || limb == 1 || limb == 2)
            continue;

          // An arm: where the first-person arm's joint was drawn (in the world, what we see); else the body's joint
          int side = limb >= 3 && limb <= 4 ? 0 : limb >= 5 && limb <= 6 ? 1 : -1;
          bool fp = side >= 0 && t - g_fpJointAt[side] < 0.5;
          VrVector3 at = fp ? g_fpJoint[side] : worldOf(node).t;
          uintptr_t on = fp ? 0 : parent;
          vrNvseRunOnMainLoop([pc, on, at] {
            if (!readable(pc, RefParentCell + sizeof(uintptr_t)))
              return;

            if (uintptr_t cell = rd<uintptr_t>(pc, RefParentCell))
              reinterpret_cast<TempEffectFn>(TempEffectCreate)(cell, 1.5f, SprayModel, 0.0f, 0.0f, 0.0f, at.x, at.y, at.z, 0.7f, on ? TempEffectOnNode : 0u, on);
          }, "PvP our stump bleeds");

          if (n < 2)
            Logger::info(str::format("VR: PvP: our ", LimbName[limb], "'s stump bleeds (", fp ? "the first-person arm's joint" : "the body's joint", ", again every ",
              n < 4 ? "moment" : "5 s", " while lost)"));
        }

        // The pieces thrown end on their own (the game's temporary effects)
        for (size_t i = 0; i < g_gore.size(); ) {
          if (t - g_gore[i].at > GoreLifetime) {
            Logger::info(str::format("VR: PvP: gore: ", g_gore[i].whose, " ", LimbName[g_gore[i].limb], "'s piece gone (its ", GoreLifetime, " s over; a load clears it sooner)"));
            g_gore.erase(g_gore.begin() + i);
            continue;
          }

          i++;
        }
      }

      count10s(t);
    }

    for (const Outgoing& o : out) {
      // 15/11 (online PvP): in a match, no hit (nor limb) on a teammate or before the match runs
      if (!vrNetMatchHitAllowed(o.actor))
        continue;

      bool sent = vrNetSendToCharacterOwner(o.actor, &o.packet, sizeof(o.packet));

      if (sent)
        g_sent++;
      else if (g_logs++ < 200)
        Logger::info(str::format("VR: PvP: hit #", o.packet.seq, " not sent: no player is known for the character ", std::hex, o.packet.victimRef, std::dec));
    }
  }


  void vrPvpBeforeEyes() {
    std::lock_guard<std::recursive_mutex> lock(g_lock);
    uintptr_t pc = player();
    uintptr_t root = actorRoot(pc);
    uint8_t update[24] = { };

    // Back: each node made nought given its scale again (only on the model it was made on: a load makes another)
    if (!g_ownMask || !g_cfg.dismember) {
      for (const OwnSaved& s : g_ownSaved) {
        if (s.root == root && root && nodeOk(s.node)) {
          wr(s.node, VrGame::ObjectLocalScale, s.scale);
          reinterpret_cast<ObjectUpdateFn>(VrGame::ObjectUpdate)(s.node, nullptr, update);
        }
      }

      g_ownSaved.clear();
      return;
    }

    if (!root || !nodeOk(root))
      return;

    for (int limb = 1; limb <= 12; limb++) {
      if (!(g_ownMask & (1u << limb)))
        continue;

      uintptr_t node = vrFindGameObject(root, LimbNode[limb], 64);

      if (!node || !nodeOk(node))
        continue;

      bool kept = false;

      for (const OwnSaved& s : g_ownSaved)
        kept = kept || s.node == node;

      if (!kept) {
        float scale = rd<float>(node, VrGame::ObjectLocalScale);
        g_ownSaved.push_back(OwnSaved { node, root, std::isfinite(scale) && scale > 0.01f ? scale : 1.0f });
      }

      if (!(g_ownSprayed & (1u << limb))) {
        g_ownSprayed |= uint16_t(1u << limb);
        uintptr_t parent = rd<uintptr_t>(node, VrGame::ObjectParent);
        VrVector3 at = worldOf(node).t;

        if (limb != 1 && limb != 2)
          vrNvseRunOnMainLoop([pc, parent, at] { spray(pc, parent, at, 3.0f, 1.0f); }, "PvP our limb torn: blood at the joint");

        // Its piece thrown from our body (the other games throw theirs from our character the same way)
        if (limb == g_ownTornLimb && g_cfg.gore) {
          VrVector3 way = g_ownTornWay;
          uint32_t seed = g_ownSeq * 16u + uint32_t(limb);
          vrNvseRunOnMainLoop([pc, limb, at, way, seed] {
            std::lock_guard<std::recursive_mutex> l(g_lock);
            throwGore(pc, limb, at, way, seed, "our");
          }, "PvP our limb torn: its piece thrown");
        }

        g_stumpNext[limb] = now();
        g_stumpCount[limb] = 0;

        Logger::info(str::format("VR: PvP: our ", LimbName[limb], " drawn gone on our body ('", LimbNode[limb], "' made nought; the first-person hands are left as they are)"));
      }

      wr(node, VrGame::ObjectLocalScale, 0.001f);
      reinterpret_cast<ObjectUpdateFn>(VrGame::ObjectUpdate)(node, nullptr, update);
    }
  }


  void vrPvpSetLimbSweep(bool on) {
    g_limbSweep = on;
    Logger::info(on ? "VR: PvP: on every revive and load both skeletons (third- and first-person) are swept for a limb bone left at nought (d3d9.vrNetPvpLimbSweep)"
                    : "VR: PvP: no limb sweep on revive or load (d3d9.vrNetPvpLimbSweep = False)");
  }


  bool vrPvpHandLost(uint32_t hand) {
    return hand < 2 && g_cfg.dismember && g_cfg.ownHands && ownArmLimb(g_ownMask, hand) != 0;
  }


  bool vrPvpAnyArmLost() {
    return vrPvpHandLost(0) || vrPvpHandLost(1);
  }


  float vrPvpLimpSpeed() {
    if (!g_cfg.dismember || !g_cfg.ownHands)
      return 0.0f;

    uint16_t mask = g_ownMask;
    int left = ownLegLimb(mask, 0), right = ownLegLimb(mask, 1);

    if (!left && !right)
      return 0.0f;

    // Both legs: a crawl; one: a limp, the pace rising and falling with the steps (about 1.1 a second), a foot less
    if (left && right)
      return 0.5f;

    bool footOnly = (left ? left : right) == 9 || (left ? left : right) == 12;
    float pace = g_cfg.limpSpeed * (footOnly ? 1.5f : 1.0f);
    float step = float(std::fabs(std::sin(now() * 3.14159265 * 1.1)));
    return pace * (0.45f + 0.75f * step);
  }


  void vrPvpFilterInput(VrInputState& input, bool onFoot) {
    static bool said[2] = { };
    static uint32_t eaten[2] = { };

    for (uint32_t h = 0; h < 2; h++) {
      bool lost = onFoot && input.hasActions && vrPvpHandLost(h);

      if (lost != said[h]) {
        said[h] = lost;
        Logger::info(lost ? str::format("VR: PvP: our ", h ? "right" : "left", " hand lost: its grip and trigger taken from the game (no grab, NPC touch, ",
                              "holster draw, Stimpak, Pip-Boy, hands' reload, support grip); its buttons and stick still work (menus, walking, turning)")
                          : str::format("VR: PvP: our ", h ? "right" : "left", " hand's grip and trigger the game's again", eaten[h] ? str::format(" (", eaten[h], " presses kept from it)") : std::string()));
        eaten[h] = 0;
      }

      if (!lost)
        continue;

      VrAction grip    = h ? VrAction::Grab : VrAction::TwoHandGrip;
      VrAction trigger = h ? VrAction::Attack : VrAction::Magazine;

      if (input.actions.isPressed(grip) || input.actions.isPressed(trigger))
        eaten[h]++;

      input.actions.setPressed(grip, false);
      input.actions.setPressed(trigger, false);
      input.controllers[h].hasFingers = false;
    }
  }


  void vrPvpFirstPersonArms(uintptr_t root) {
    if (!root || !g_cfg.dismember || !g_cfg.ownHands)
      return;

    uint16_t mask = g_ownMask;

    if (!(mask & 0x78))
      return;

    double t = now();

    for (uint32_t side = 0; side < 2; side++) {
      int limb = ownArmLimb(mask, side);

      if (!limb)
        continue;

      uintptr_t bone = vrFindGameObject(root, LimbNode[limb], 64);

      if (!bone || !nodeOk(bone))
        continue;

      VrVector3 joint = rd<VrVector3>(bone, VrGame::ObjectWorldTranslation);
      // The gun (under the right hand) is not the arm's: it stays as placed (in the left hand by then)
      uintptr_t weapon = side ? vrFindGameObject(bone, "Weapon", 64) : 0;
      uint32_t made = 0;

      vrVisitGameObjects(bone, 64, [&] (uintptr_t node, uint32_t) {
        for (uintptr_t up = node, k = 0; weapon && up && k < 24; up = rd<uintptr_t>(up, VrGame::ObjectParent), k++) {
          if (up == weapon)
            return;

          if (up == bone)
            break;
        }

        if (!nodeOk(node))
          return;

        wr(node, VrGame::ObjectWorldScale, 0.001f);
        wr(node, VrGame::ObjectWorldTranslation, joint);
        made++;
      });

      {
        std::lock_guard<std::recursive_mutex> lock(g_lock);
        g_fpJoint[side] = joint;
        g_fpJointAt[side] = t;
      }

      static uint32_t logs = 0;

      if (logs < 6 && made) {
        logs++;
        Logger::info(str::format("VR: PvP: our first-person ", side ? "right" : "left", " arm gone from '", LimbNode[limb], "' down (", made,
          " nodes made nought after the arms were placed", weapon ? "; the gun under the hand left as placed" : "", ")"));
      }
    }
  }


  bool vrPvpTakeHaptics(float amplitude[2], int64_t durationNs[2]) {
    std::lock_guard<std::recursive_mutex> lock(g_lock);

    if (!g_hapticWanted)
      return false;

    for (int h = 0; h < 2; h++) {
      amplitude[h] = g_haptic[h];
      durationNs[h] = g_hapticNs[h];
      g_haptic[h] = 0.0f;
      g_hapticNs[h] = 0;
    }

    g_hapticWanted = false;
    return true;
  }

}
