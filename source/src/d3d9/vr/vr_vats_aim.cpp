#include "vr_vats_aim.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_space.h"
#include "vr_math.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"
#include <cmath>

namespace dxvk {

  namespace {

    constexpr uintptr_t VatsMenuSingleton  = 0x011DB0D4;
    constexpr uintptr_t VatsTargets        = 0x011DB150;
    constexpr uintptr_t VatsCurrentTarget  = 0x011F21CC;
    constexpr uintptr_t VatsHighlightGroup = 0x011A59F0;

    constexpr uintptr_t MenuSelectedPart   = 0x100;
    constexpr uintptr_t TargetRef          = 0x00;
    constexpr uintptr_t TargetParts        = 0x08;
    constexpr uintptr_t PartPoint          = 0x14;
    constexpr uintptr_t PartId             = 0x20;
    constexpr uintptr_t PartTile           = 0x30;

    using TileBoolFn = bool (__thiscall*)(void* tile, uint32_t trait);
    constexpr uintptr_t TileGetBool        = 0x00A01230;
    constexpr uint32_t  TraitVisible       = 0xFA3;

    using PartGroupFn   = uint32_t (__thiscall*)(void* menu, uint32_t part);
    using ShowChanceFn  = void (__cdecl*)(bool forced);
    using ShowAmmoFn    = void (__cdecl*)(void* weapon);
    constexpr uintptr_t VatsPartGroup      = 0x007F3BF0;
    constexpr uintptr_t VatsShowChance     = 0x007EC3A0;
    constexpr uintptr_t VatsShowAmmo       = 0x007EB920;

    using ThisFn = void* (__thiscall*)(void* object);
    constexpr uintptr_t PlayerHolder       = 0x008D8520;
    constexpr uintptr_t HolderWeaponSlot   = 0x148;
    constexpr uintptr_t EntryForm          = 0x08;

    constexpr uint32_t  MostTargets        = 64;
    constexpr uint32_t  MostParts          = 32;

    template<typename T>
    T& at(uintptr_t base, uintptr_t offset) {
      return *reinterpret_cast<T*>(base + offset);
    }

    struct Pick {
      uintptr_t target = 0;
      uintptr_t part   = 0;
      float     angle  = 0.0f;
    };

    uintptr_t g_lastPart = 0;
    uint32_t  g_logs     = 0;

    void* playerWeapon() {
      if (!VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)))
        return nullptr;
      auto player = *reinterpret_cast<uint8_t* const*>(VrGame::Player);
      if (!player) return nullptr;
      void* holder = reinterpret_cast<ThisFn>(PlayerHolder)(player);
      if (!holder) return nullptr;
      void* entry = reinterpret_cast<ThisFn>(at<uintptr_t>(reinterpret_cast<uintptr_t>(holder), HolderWeaponSlot))(holder);
      return entry ? at<void*>(reinterpret_cast<uintptr_t>(entry), EntryForm) : nullptr;
    }

    bool angleTo(const VrVector3& from, const VrVector3& way, const VrVector3& point, float& angle) {
      VrVector3 to = point - from;
      float along = vrDot(to, way);
      if (along <= 0.0f)
        return false;
      angle = std::atan2(vrLength(to - way * along), along);
      return true;
    }

    template<typename Fn>
    void eachPart(Fn&& visit) {
      if (!VrGameMemory::readable(VatsTargets, sizeof(uintptr_t)))
        return;
      uintptr_t node = VatsTargets;

      for (uint32_t t = 0; node && t < MostTargets; t++, node = at<uintptr_t>(node, 4)) {
        if (!VrGameMemory::readable(node, 8))
          break;
        uintptr_t target = at<uintptr_t>(node, 0);
        if (!target || !VrGameMemory::readable(target, 16) || !at<uintptr_t>(target, TargetRef))
          continue;

        uintptr_t partNode = target + TargetParts;
        for (uint32_t p = 0; partNode && p < MostParts; p++, partNode = at<uintptr_t>(partNode, 4)) {
          if (!VrGameMemory::readable(partNode, 8))
            break;
          uintptr_t part = at<uintptr_t>(partNode, 0);
          if (!part || !VrGameMemory::readable(part, 0x38))
            continue;
          void* tile = at<void*>(part, PartTile);
          if (tile && reinterpret_cast<TileBoolFn>(TileGetBool)(tile, TraitVisible))
            visit(target, part);
        }
      }
    }

    void selectTarget(uintptr_t menu, uintptr_t target) {
      at<uintptr_t>(VatsCurrentTarget, 0) = at<uintptr_t>(target, TargetRef);
      reinterpret_cast<ShowAmmoFn>(VatsShowAmmo)(playerWeapon());
      uintptr_t first = target + TargetParts;
      if (VrGameMemory::readable(first, 4))
        at<uintptr_t>(menu, MenuSelectedPart) = at<uintptr_t>(first, 0);
    }

    void selectPart(uintptr_t menu, uintptr_t part) {
      at<uintptr_t>(menu, MenuSelectedPart) = part;
      at<uint32_t>(VatsHighlightGroup, 0) = reinterpret_cast<PartGroupFn>(VatsPartGroup)(
        reinterpret_cast<void*>(menu), at<uint32_t>(part, PartId));
      reinterpret_cast<ShowChanceFn>(VatsShowChance)(false);
    }

  }

  void vrVatsAimUpdate(
    const VrGameCameraPose& baseCamera,
    const VrPose&           handInReference,
    bool                    hasHand) {

    if (!VrGameMemory::readable(VatsMenuSingleton, sizeof(uintptr_t)))
      return;

    uintptr_t menu = *reinterpret_cast<const uintptr_t*>(VatsMenuSingleton);
    if (!menu) {
      g_lastPart = 0;
      return;
    }

    if (!hasHand)
      return;

    // Convert hand from recenter reference to world coordinates
    auto toGame = [&baseCamera](const VrVector3& v) {
      return baseCamera.right * v.x + baseCamera.up * v.y + baseCamera.forward * -v.z;
    };

    VrVector3 from = baseCamera.position + toGame(handInReference.position) * VrGameUnitsPerMetre;
    VrVector3 way  = toGame(vrRotate(handInReference.orientation, { 0.0f, 0.0f, -1.0f }));

    Pick best;
    bool hasBest = false;

    eachPart([&](uintptr_t target, uintptr_t part) {
      float angle;
      if (!angleTo(from, way, at<VrVector3>(part, PartPoint), angle))
        return;
      if (!hasBest || angle < best.angle) {
        best = { target, part, angle };
        hasBest = true;
      }
    });

    if (!hasBest || best.part == g_lastPart)
      return;

    // Check target switch
    if (at<uintptr_t>(best.target, TargetRef) != *reinterpret_cast<const uintptr_t*>(VatsCurrentTarget))
      selectTarget(menu, best.target);

    // Switch part
    if (at<uintptr_t>(menu, MenuSelectedPart) != best.part)
      selectPart(menu, best.part);

    g_lastPart = best.part;

    if (g_logs < 50) {
      g_logs++;
      Logger::info(str::format("VR: V.A.T.S. aim: limb ", at<uint32_t>(best.part, PartId),
        " selected (", best.angle * 180.0f / 3.14159265f, " deg from hand aim)"));
    }
  }

}

