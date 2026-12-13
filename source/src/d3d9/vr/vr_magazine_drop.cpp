#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/thread.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_space.h"
#include "vr_magazine_drop.h"
#include "vr_npc_touch.h"
#include "vr_nvse.h"
#include "vr_nvcoop_bridge.h"

namespace dxvk {

  namespace {

    using Get3DFn      = uintptr_t (__fastcall*)(uintptr_t reference, void* unused);
    using ActivateFn   = void (__fastcall*)(uintptr_t body, void* unused);
    using CloneFn      = void* (__thiscall*)(void* object, void* process);
    using CloneInitFn  = void  (__thiscall*)(void* process, float scale);
    using CloneFreeFn  = void  (__thiscall*)(void* process);
    using AttachFn     = void  (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using LoadFn       = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade,
      uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);

    constexpr uintptr_t BodyLinearVelocity  = 0x1B0;
    constexpr uintptr_t BodyAngularVelocity = 0x1C0;
    constexpr uint32_t  RefCountOffset      = 0x04;
    constexpr uint32_t  FormDeleted         = 0x20;
    constexpr uint32_t  FormDisabled        = 0x800;
    constexpr size_t    MostFallen          = 24;
    constexpr uint32_t  MaxDepth            = 12;

    template<typename T>
    T& field(void* base, uintptr_t offset) {
      return *reinterpret_cast<T*>(reinterpret_cast<uint8_t*>(base) + offset);
    }

    template<typename T>
    T read(uintptr_t base, uintptr_t offset) {
      return *reinterpret_cast<const T*>(base + offset);
    }

    template<typename Fn>
    Fn method(void* object, uintptr_t slot) {
      uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(object);
      return reinterpret_cast<Fn>(*reinterpret_cast<const uintptr_t*>(vtable + slot));
    }

    struct Fallen {
      // The magazine's model (a copy of the weapon's part, centred), kept
      void*         model    = nullptr;
      VrVector3     centre   = { };
      float         scale    = 1.0f;
      // Waiting for the main loop
      const uint8_t* ammo    = nullptr;
      int32_t       rounds   = 0;
      VrVector3     at       = { };
      VrVector3     velocity = { };
      bool          placing  = true;
      // The reference once placed
      uintptr_t     ref      = 0;
      uint32_t      refId    = 0;
      // Thrown once its body exists (frames left to try: its 3D and Havok body can take seconds to come)
      uint32_t      throwing = 600;
      // The 3D dressed last and the copy put on it
      uintptr_t     root     = 0;
      void*         copy     = nullptr;
      float         age      = 0.0f;
      // The weapon it came from (its grip)
      const uint8_t* weapon  = nullptr;
      // Empty when let go of (its one round is not the magazine's)
      bool          empty    = false;
      // Taken back into the hand: its reference goes away on the main loop
      bool          taking   = false;
    };

    struct Grip {
      VrGameRotation rotation;
      VrVector3      centre;
    };

    std::unordered_map<const uint8_t*, Grip> g_grips;
    std::unordered_map<const uint8_t*, VrFingerCurls> g_curls;
    const uint8_t*      g_lastGripWeapon = nullptr;
    uint32_t            g_holdLogs = 0;

    dxvk::mutex         g_mutex;
    std::vector<Fallen> g_fallen;

    // Rounds of the magazine let go of in this frame, waiting for where
    const uint8_t*      g_pendingAmmo   = nullptr;
    int32_t             g_pendingRounds = -1;
    // 22/11 (d3d9.vrEjectMagazineButton): the next drop's start (vrMagazineDropFrom)
    bool                g_fromSet       = false;
    VrVector3           g_fromAt        = { };
    VrVector3           g_fromVelocity  = { };

    void*               g_placeScript = nullptr;
    void*               g_takeScript  = nullptr;
    bool                g_compiled    = false;
    uint32_t            g_logs        = 0;

    bool compile() {
      if (g_compiled)
        return g_placeScript != nullptr;

      g_compiled = true;
      // The rounds out of the inventory, and the same rounds as one reference at the hand (an empty magazine: one)
      g_placeScript = vrNvseCompile(
        "ref rAmmo\nfloat fCount\nfloat fX\nfloat fY\nfloat fZ\nref rDrop\nshort iCount\n"
        "Begin Function { rAmmo, fCount, fX, fY, fZ }\n"
        "set iCount to fCount\n"
        "if iCount < 1\nset iCount to 1\nendif\n"
        "if player.GetItemCount rAmmo < iCount\nreturn\nendif\n"
        "set rDrop to player.PlaceAtMe rAmmo 1\n"
        "if iCount > 1\nrDrop.SetRefCount iCount\nendif\n"
        "player.RemoveItem rAmmo iCount 1\n"
        "rDrop.SetPos X fX\nrDrop.SetPos Y fY\nrDrop.SetPos Z fZ\n"
        "SetFunctionValue rDrop\nEnd\n");

      // Taken back into the hand: its rounds back in the inventory, the reference gone
      g_takeScript = vrNvseCompile(
        "ref rDrop\nref rBase\nshort iCount\nBegin Function { rDrop }\n"
        "set rBase to rDrop.GetBaseObject\nset iCount to rDrop.GetRefCount\n"
        "if iCount < 1\nset iCount to 1\nendif\n"
        "player.AddItem rBase iCount 1\nrDrop.Disable\nrDrop.MarkForDelete\nSetFunctionValue iCount\nEnd\n");

      Logger::info(g_placeScript ? "VR: A magazine let go of falls to the ground and can be picked up (its script compiled)"
                                 : "VR: The fallen magazine's script did not compile (no xNVSE bridge?): its rounds are lost");
      return g_placeScript != nullptr;
    }

    bool alive(uintptr_t reference, uint32_t id) {
      // 31/10 (crash at vrMagazineDropUpdate: a fallen magazine's reference freed by the game, its memory read right
      // after it was found readable): the game's own form table asked first, the pointer read only if it still names
      // this reference
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static int found = -1;

      if (found < 0)
        found = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));

      if (!reference || found <= 0)
        return false;

      // 07/11 (user: an ammunition box thrown out instead of a cartridge; the log: 12 thrown, none ever dressed nor thrown):
      // a temporary reference (FF......) may not be in that table: only another form under its id says it is gone; asked
      // of the system now (readableNow), which is what that crash lacked
      uintptr_t named = reinterpret_cast<uintptr_t>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(id));

      if (named ? named != reference : (id >> 24) != 0xFF)
        return false;

      if (!VrGameMemory::readableNow(reference, 0x48) || read<uint32_t>(reference, VrGame::FormId) != id)
        return false;

      if (read<uint32_t>(reference, VrGame::FormFlags) & (FormDeleted | FormDisabled))
        return false;

      uintptr_t vtable = read<uintptr_t>(reference, 0);
      return vtable >= 0x00400000 && VrGameMemory::readable(vtable, VrGame::RefGet3DSlot + sizeof(uintptr_t));
    }

    void* cloneObject(void* object) {
      alignas(4) uint8_t process[VrGame::CloningProcessSize];
      reinterpret_cast<CloneInitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
      void* copy = reinterpret_cast<CloneFn>(VrGame::ObjectClone)(object, process);
      reinterpret_cast<CloneFreeFn>(VrGame::CloningProcessDestruct)(process);
      return copy;
    }

    void cullBox(uintptr_t root, void* copy) {
      vrVisitGameObjects(root, MaxDepth, [copy] (uintptr_t object, uint32_t) {
        for (uintptr_t at = object; at; at = read<uintptr_t>(at, VrGame::ObjectParent)) {
          if (at == reinterpret_cast<uintptr_t>(copy))
            return;
        }

        if (!vrGameAsNode(object))
          field<uint32_t>(reinterpret_cast<void*>(object), VrGame::ObjectFlags) |= VrGame::ObjectFlagAppCulled;
      });
    }

    void dress(Fallen& f) {
      if (!f.model)
        return;

      auto get3D = reinterpret_cast<Get3DFn>(read<uintptr_t>(read<uintptr_t>(f.ref, 0), VrGame::RefGet3DSlot));
      uintptr_t root = get3D(f.ref, nullptr);

      if (!root || !vrGameAsNode(root))
        return;

      if (root == f.root && f.copy) {
        cullBox(root, f.copy);
        return;
      }

      void* copy = cloneObject(f.model);

      if (!copy)
        return;

      // 30/10 (user, prints: the rounds thrown out floated in the air): the copy carries no collision of its own (a
      // cartridge model's bhkCollisionObject hung on the reference kept its body from falling)
      vrVisitGameObjects(reinterpret_cast<uintptr_t>(copy), MaxDepth, [] (uintptr_t object, uint32_t) {
        *reinterpret_cast<uintptr_t*>(object + VrGame::ObjectCollision) = 0;
      });

      // Centred on the reference, at the magazine's size
      float rootScale = read<float>(root, VrGame::ObjectWorldScale);
      float k = f.scale / (rootScale > 1e-4f ? rootScale : 1.0f);
      const float identity[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
      std::memcpy(&field<float>(copy, VrGame::ObjectLocalRotation), identity, sizeof(identity));
      field<float>(copy, VrGame::ObjectLocalTranslation + 0) = -f.centre.x * k;
      field<float>(copy, VrGame::ObjectLocalTranslation + 4) = -f.centre.y * k;
      field<float>(copy, VrGame::ObjectLocalTranslation + 8) = -f.centre.z * k;
      field<float>(copy, VrGame::ObjectLocalScale) = k;
      field<uint32_t>(copy, VrGame::ObjectFlags) &= ~VrGame::ObjectFlagAppCulled;

      method<AttachFn>(reinterpret_cast<void*>(root), VrGame::NodeAttachChildSlot)(reinterpret_cast<void*>(root), copy, 1);
      f.root = root;
      f.copy = copy;
      cullBox(root, copy);

      if (g_logs < 12) {
        g_logs++;
        Logger::info(str::format("VR: A fallen magazine (", std::hex, f.refId, std::dec, ") is drawn as the weapon's magazine"));
      }
    }

    void throwIt(Fallen& f) {
      if (!f.throwing || !VrGameMemory::readable(VrGame::HavokScale, sizeof(float)))
        return;

      f.throwing -= 1;
      void* bodies[2] = { };

      if (!vrNpcTouchRagdollBodies(reinterpret_cast<void*>(f.ref), bodies, 2) || !bodies[0]) {
        if (!f.throwing && g_logs < 40) {
          g_logs++;
          Logger::warn(str::format("VR: A fallen magazine or round (", std::hex, f.refId, std::dec, ") never had a body to throw"));
        }
        return;
      }

      float toHavok = *reinterpret_cast<const float*>(VrGame::HavokScale);
      uintptr_t body = reinterpret_cast<uintptr_t>(bodies[0]);
      alignas(16) float value[4] = { f.velocity.x * toHavok, f.velocity.y * toHavok, f.velocity.z * toHavok, 0.0f };
      std::memcpy(reinterpret_cast<void*>(body + BodyLinearVelocity), value, sizeof(value));
      alignas(16) float spin[4] = { 2.0f, -1.5f, 1.0f, 0.0f };
      std::memcpy(reinterpret_cast<void*>(body + BodyAngularVelocity), spin, sizeof(spin));
      reinterpret_cast<ActivateFn>(VrGame::EntityActivate)(body, nullptr);

      if (g_logs < 40) {
        g_logs++;
        // 06/12 (VSS insert: "it is thrown out"): its speed is the letting hand's over its last frame (no push of ours), and where it started
        Logger::info(str::format("VR: A fallen magazine or round (", std::hex, f.refId, std::dec, ") thrown after ",
          600 - f.throwing, " frame(s) at ", vrLength(f.velocity) / VrGameUnitsPerMetre, " m/s (", f.velocity.z / VrGameUnitsPerMetre,
          " m/s up; the hand's speed as it let go), spinning 2 -1.5 1 rad/s"));
      }

      f.throwing = 0;
    }

  }


  bool vrMagazineDropAvailable() {
    return vrNvseAvailable() && compile();
  }


  void vrMagazineDropRounds(const uint8_t* ammo, int32_t rounds) {
    std::lock_guard<dxvk::mutex> lock(g_mutex);
    g_pendingAmmo   = ammo;
    g_pendingRounds = rounds;
  }


  void vrMagazineDropFrom(const VrVector3& at, const VrVector3& velocity) {
    std::lock_guard<dxvk::mutex> lock(g_mutex);
    g_fromSet      = true;
    g_fromAt       = at;
    g_fromVelocity = velocity;
  }


  bool vrMagazineDropAt(uint8_t* part, const VrVector3& givenAt, const VrVector3& givenVelocity, const char* model) {
    std::lock_guard<dxvk::mutex> lock(g_mutex);

    // 22/11: an eject by A / X starts it at the gun's well (taken by this call whatever it drops, never left for a later one)
    const bool fromWell = g_fromSet;
    const VrVector3 at       = fromWell ? g_fromAt : givenAt;
    const VrVector3 velocity = fromWell ? g_fromVelocity : givenVelocity;
    g_fromSet = false;

    if (!g_pendingAmmo || g_pendingRounds < 0)
      return false;

    Fallen f;
    f.weapon   = g_lastGripWeapon;
    f.empty    = g_pendingRounds <= 0;
    f.ammo     = g_pendingAmmo;
    f.rounds   = g_pendingRounds;
    f.at       = at;
    f.velocity = velocity;
    g_pendingAmmo   = nullptr;
    g_pendingRounds = -1;

    // 30/10: a round thrown out by the rack wears a cartridge's model (kept loaded)
    if (!part && model) {
      static std::unordered_map<std::string, void*> s_models;
      auto found = s_models.find(model);

      if (found == s_models.end()) {
        void* loader = *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton);
        void* loaded = loader ? reinterpret_cast<LoadFn>(VrGame::ModelLoaderLoadFile)(loader, model, 0, 1, 0, 0, 0) : nullptr;

        if (loaded)
          InterlockedIncrement(reinterpret_cast<volatile LONG*>(reinterpret_cast<uint8_t*>(loaded) + RefCountOffset));

        found = s_models.emplace(model, loaded).first;
        Logger::info(str::format("VR: A round thrown out wears '", model, "': ", loaded ? "read" : "not found"));
      }

      f.model  = found->second;
      f.centre = { };
      f.scale  = 1.0f;
    }

    // The magazine's model: its part copied, its bound's centre in its own space
    if (part && VrGameMemory::readable(reinterpret_cast<uintptr_t>(part), 0x9C)) {
      const float* m = &field<float>(part, VrGame::ObjectWorldRotation);
      const float* t = &field<float>(part, VrGame::ObjectWorldTranslation);
      float s = field<float>(part, VrGame::ObjectWorldScale);
      auto bound = field<const float*>(part, VrGame::ObjectWorldBound);

      if (bound && VrGameMemory::readable(reinterpret_cast<uintptr_t>(bound), 16) && s > 1e-4f) {
        VrVector3 d = { bound[0] - t[0], bound[1] - t[1], bound[2] - t[2] };
        // R^T d / s (the game's rotation is row-major, world = R p)
        f.centre = {
          (m[0] * d.x + m[3] * d.y + m[6] * d.z) / s,
          (m[1] * d.x + m[4] * d.y + m[7] * d.z) / s,
          (m[2] * d.x + m[5] * d.y + m[8] * d.z) / s };
        f.scale = s;
        f.model = cloneObject(part);

        // Kept by this layer
        if (f.model)
          InterlockedIncrement(reinterpret_cast<volatile LONG*>(reinterpret_cast<uint8_t*>(f.model) + RefCountOffset));
      }
    }

    if (g_fallen.size() >= MostFallen)
      g_fallen.erase(g_fallen.begin());

    g_fallen.push_back(f);
    return true;
  }


  void vrMagazineDropSetGrip(const uint8_t* weapon, const VrGameRotation& rotation, const VrVector3& centre) {
    if (!weapon)
      return;

    std::lock_guard<dxvk::mutex> lock(g_mutex);
    g_grips[weapon] = { rotation, centre };
    g_lastGripWeapon = weapon;
  }


  void vrMagazineDropSetCurls(const uint8_t* weapon, const VrFingerCurls& curls) {
    if (!weapon)
      return;

    std::lock_guard<dxvk::mutex> lock(g_mutex);
    g_curls[weapon] = curls;
  }


  bool vrMagazineDropCurls(uint32_t refId, VrFingerCurls& curls) {
    std::lock_guard<dxvk::mutex> lock(g_mutex);

    for (const Fallen& f : g_fallen) {
      if (f.refId != refId)
        continue;

      auto it = g_curls.find(f.weapon);

      if (it == g_curls.end() && g_lastGripWeapon)
        it = g_curls.find(g_lastGripWeapon);

      if (it == g_curls.end())
        return false;

      curls = it->second;
      return true;
    }

    return false;
  }


  bool vrMagazineDropHoldPose(uint32_t refId, uint8_t* ref, VrGameRotation& rotation, VrVector3& centre,
      VrGameRotation& rootRotation, VrVector3& rootPosition) {
    std::lock_guard<dxvk::mutex> lock(g_mutex);

    for (const Fallen& f : g_fallen) {
      if (!f.ref || f.refId != refId || f.ref != reinterpret_cast<uintptr_t>(ref))
        continue;

      auto grip = g_grips.find(f.weapon);

      if (grip == g_grips.end() && g_lastGripWeapon)
        grip = g_grips.find(g_lastGripWeapon);

      if (grip == g_grips.end())
        return false;

      auto get3D = reinterpret_cast<Get3DFn>(read<uintptr_t>(read<uintptr_t>(f.ref, 0), VrGame::RefGet3DSlot));
      uintptr_t root = get3D(f.ref, nullptr);

      if (!root || !VrGameMemory::readable(root, 0x9C))
        return false;

      std::memcpy(&rootRotation.m[0][0], reinterpret_cast<const void*>(root + VrGame::ObjectWorldRotation), sizeof(float) * 9);
      std::memcpy(&rootPosition, reinterpret_cast<const void*>(root + VrGame::ObjectWorldTranslation), sizeof(float) * 3);
      rotation = grip->second.rotation;
      centre   = grip->second.centre;

      if (g_holdLogs < 8) {
        g_holdLogs++;
        Logger::info(str::format("VR: A fallen magazine (", std::hex, refId, std::dec,
          ") pulled to the left hand is held as the reload holds it, its centre ",
          centre.x / VrGameUnitsPerMetre * 100.0f, " cm ahead, ", centre.y / VrGameUnitsPerMetre * 100.0f, " cm up, ",
          centre.z / VrGameUnitsPerMetre * 100.0f, " cm right of the controller"));
      }

      return true;
    }

    return false;
  }


  bool vrMagazineDropTake(uint32_t refId, const uint8_t*& ammo, int32_t& rounds) {
    std::lock_guard<dxvk::mutex> lock(g_mutex);

    for (Fallen& f : g_fallen) {
      if (f.refId != refId || !f.ref || f.taking)
        continue;

      f.taking = true;
      ammo   = f.ammo;
      rounds = f.empty ? 0 : f.rounds;
      Logger::info(str::format("VR: The fallen magazine (", std::hex, refId, std::dec, ") held is the weapon's again, ",
        rounds, " round(s)"));
      return true;
    }

    return false;
  }


  void vrMagazineDropOnMainLoop() {
    std::vector<Fallen*> placing;
    std::lock_guard<dxvk::mutex> lock(g_mutex);

    // Taken back into the hand: the reference away, its rounds back
    for (auto it = g_fallen.begin(); it != g_fallen.end();) {
      if (!it->taking) {
        ++it;
        continue;
      }

      double count = 0.0;

      if (g_takeScript && alive(it->ref, it->refId))
        vrNvseNumber(g_takeScript, reinterpret_cast<void*>(it->ref), count);

      vrNvcoopIgnoreRef(it->refId, false, "a dropped magazine, picked up");

      it = g_fallen.erase(it);
    }

    for (Fallen& f : g_fallen) {
      if (!f.placing)
        continue;

      f.placing = false;
      void* ref = nullptr;

      if (!compile() || !vrNvseFormRefNumbers(g_placeScript, const_cast<uint8_t*>(f.ammo),
            float(f.rounds), f.at.x, f.at.y, f.at.z, ref) || !ref) {
        Logger::info(str::format("VR: A magazine with ", f.rounds, " round(s) could not be put on the ground",
          f.rounds > 0 ? "" : " (no round left to make an empty one of)"));
        continue;
      }

      f.ref   = reinterpret_cast<uintptr_t>(ref);
      f.refId = read<uint32_t>(f.ref, VrGame::FormId);
      vrNvcoopIgnoreRef(f.refId, true, "a dropped magazine");  // 11/11 (passo 3)
      Logger::info(str::format("VR: A magazine falls with ", f.rounds, " round(s) (", std::hex, f.refId, std::dec,
        "); picked up, they come back"));
    }
  }


  void vrMagazineDropUpdate(float dt) {
    std::lock_guard<dxvk::mutex> lock(g_mutex);

    for (auto it = g_fallen.begin(); it != g_fallen.end();) {
      Fallen& f = *it;

      if (f.placing || f.taking) {
        ++it;
        continue;
      }

      // Picked up, deleted, or gone with its cell
      if (!f.ref || !alive(f.ref, f.refId)) {
        static uint32_t goneLogs = 0;

        if (goneLogs++ < 12)
          Logger::info(str::format("VR: A fallen magazine or round (", std::hex, f.refId, std::dec, ") is gone after ", f.age, " s"));

        it = g_fallen.erase(it);
        continue;
      }

      f.age += dt;
      throwIt(f);
      dress(f);
      ++it;
    }
  }

}
