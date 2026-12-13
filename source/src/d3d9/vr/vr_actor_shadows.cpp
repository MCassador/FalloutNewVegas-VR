#include <cstdint>
#include <cstring>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_actor_shadows.h"
#include "vr_game_memory.h"

// 25/11: port of upstream v0.16 (7868a207b), see the header. Addresses from upstream (JIP LN and JohnnyGuitar NVSE agree); checked in
// the running game's decrypted image (fnv-re\FalloutNV.mem): each holds its name at +0x08 (the user's INI values 1 / 6 / 6 at +0x04).

namespace dxvk {

  namespace {

    constexpr uintptr_t SettingValue = 0x04;
    constexpr uintptr_t SettingName  = 0x08;

    struct Forced {
      uintptr_t   setting;
      const char* name;
      bool        isBool;
    };

    constexpr Forced Settings[] = {
      { 0x011C74D4, "bDrawShadows:Display",         true  },
      { 0x011C72D8, "iActorShadowCountInt:Display", false },
      { 0x011C72E4, "iActorShadowCountExt:Display", false },
    };

    bool named(const Forced& s) {
      if (!VrGameMemory::readable(s.setting, SettingName + sizeof(uintptr_t)))
        return false;

      auto name = *reinterpret_cast<const char* const*>(s.setting + SettingName);
      size_t length = std::strlen(s.name) + 1;
      return name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), length) && !std::memcmp(name, s.name, length);
    }

  }


  void vrActorShadowsInstall(bool off) {
    if (!off) {
      Logger::info("VR: Actor shadows as the game's INI sets them (d3d9.vrNoActorShadows False)");
      return;
    }

    for (const Forced& s : Settings) {
      if (!named(s)) {
        Logger::warn(str::format("VR: Game setting ", s.name, " was not found, it keeps its value"));
        continue;
      }

      uintptr_t at = s.setting + SettingValue;

      if (s.isBool) {
        auto& v = *reinterpret_cast<uint8_t*>(at);
        Logger::info(str::format("VR: Game setting ", s.name, ": ", uint32_t(v), " -> 0 (d3d9.vrNoActorShadows)"));
        v = 0;
      } else {
        auto& v = *reinterpret_cast<int32_t*>(at);
        Logger::info(str::format("VR: Game setting ", s.name, ": ", v, " -> 0 (d3d9.vrNoActorShadows)"));
        v = 0;
      }
    }
  }

}
