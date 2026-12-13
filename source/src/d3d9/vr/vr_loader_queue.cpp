#include <atomic>
#include <cstdint>

#include "../../util/log/log.h"

#include "vr_game_memory.h"
#include "vr_loader_queue.h"

// 25/11: port of upstream v0.20 (92a6b1eb3), see the header. The prologue and the call checked against the running game's
// decrypted image (fnv-re\FalloutNV.mem): 55 8B EC 6A FF 68 40 CD EE 00 at 0x00448CC0, E8 -> 0x00448CC0 at 0x00446E62.

namespace dxvk {

  namespace {

    // ModelLoader::UpdateReferencesToQueue (__thiscall, returns true once its walk is finished), called by
    // ModelLoader::UpdateSecondaryQueueCallback (0x00446E40); its delayed queue at ModelLoader + 0x0C is a
    // LockFreeMap<TESObjectREFR*, NiPointer<QueuedReference>> whose uiCount (+0x18) every insertion/removal changes interlocked
    constexpr uintptr_t ModelLoaderUpdateReferences         = 0x00448CC0;
    constexpr uintptr_t ModelLoaderUpdateReferencesCallSite = 0x00446E62;
    constexpr uintptr_t ModelLoaderDelayedQueue             = 0x0C;
    constexpr uintptr_t LockFreeMapCount                    = 0x18;
    constexpr uint8_t   ModelLoaderUpdateReferencesPrologue[] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF, 0x68, 0x40, 0xCD, 0xEE, 0x00 };

    using UpdateReferencesFn = bool (__thiscall*)(void* loader);

    uint32_t delayedQueueCount(void* loader) {
      auto queue = *reinterpret_cast<uint8_t* const*>(reinterpret_cast<uintptr_t>(loader) + ModelLoaderDelayedQueue);

      if (!queue)
        return 1;

      return reinterpret_cast<const std::atomic<uint32_t>*>(queue + LockFreeMapCount)->load(std::memory_order_acquire);
    }

    bool __fastcall updateReferencesToQueue(void* loader, void* unused) {
      if (!delayedQueueCount(loader))
        return true;

      return reinterpret_cast<UpdateReferencesFn>(ModelLoaderUpdateReferences)(loader);
    }

  }


  void vrLoaderQueueInstall(bool on) {
    if (!on) {
      Logger::info("VR: Model loader: its delayed queue walked every frame as the game does (d3d9.vrLoaderQueueSkip False)");
      return;
    }

    bool original = VrGameMemory::matches(ModelLoaderUpdateReferences,
      ModelLoaderUpdateReferencesPrologue, sizeof(ModelLoaderUpdateReferencesPrologue));

    if (original && VrGameMemory::redirectCall(ModelLoaderUpdateReferencesCallSite,
          ModelLoaderUpdateReferences, reinterpret_cast<const void*>(&updateReferencesToQueue)))
      Logger::info("VR: Model loader skips its delayed queue when empty (d3d9.vrLoaderQueueSkip)");
    else
      Logger::info("VR: Model loader's delayed queue walk is not the original, it stays as it is");
  }

}
