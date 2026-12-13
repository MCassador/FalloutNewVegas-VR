#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_ammo.h"
#include "vr_reload_styles.h"

namespace dxvk {

  namespace {

    VrReloadStyles g_styles;

    std::atomic<uint32_t> g_logged  = { 0 };
    std::atomic<int32_t>  g_skipped = { 0 };
    std::atomic<int64_t>  g_second  = { 0 };
    std::atomic<uint32_t> g_inSecond = { 0 };

    constexpr uint32_t MostLines     = 600;
    constexpr uint32_t MostPerSecond = 20;

  }


  void vrSetReloadStyles(const VrReloadStyles& styles) {
    g_styles = styles;
    Logger::info(str::format("VR: Reload styles (MODWVR 1.1.4's): ammo guard ", styles.ammoGuard ? "on" : "off",
      " (d3d9.vrAmmoGuard); tube guns with a pump or lever worked after each shot ", styles.tubeWorkEachShot ? "on" : "off",
      " (d3d9.vrTubeWorkEachShot), a live round thrown out when worked ", styles.tubeEjectsLive ? "on" : "off",
      " (d3d9.vrTubeEjectsLive), one round per grab ", styles.tubeOneRoundPerGrab ? "on" : "off",
      " (d3d9.vrTubeOneRoundPerGrab)"));
  }


  const VrReloadStyles& vrReloadStyles() {
    return g_styles;
  }


  const char* vrReloadEjectModel(const uint8_t* ammo) {
    std::string name = ammo && VrGameAmmo::available() ? VrGameAmmo::name(ammo) : std::string();
    std::transform(name.begin(), name.end(), name.begin(), [] (unsigned char c) { return char(std::tolower(c)); });

    // "12 Ga. Shell", "20 Ga. Shell, Slug", Fallout 3's "Shotgun Shell"
    if (name.find("shell") != std::string::npos || name.find("ga.") != std::string::npos
     || name.find("gauge") != std::string::npos)
      return "Weapons\\1HandPistol\\ShotgunShell.NIF";

    if (name.find("45-70") != std::string::npos)
      return "Weapons\\2HandRifle\\4570ShellCasing.NIF";

    if (name.find(".44") != std::string::npos)
      return "Weapons\\2HandRifle\\44MagnumShellCasing.NIF";

    if (name.find(".357") != std::string::npos)
      return "Weapons\\2HandRifle\\357MagnumShellCasing.NIF";

    return "Weapons\\2HandAutomatic\\AssaultRifleShellCasing.NIF";
  }


  int32_t vrReloadLogAllowed() {
    int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();

    if (g_second.exchange(now) != now)
      g_inSecond = 0;

    if (g_logged.load() >= MostLines || g_inSecond.fetch_add(1) >= MostPerSecond) {
      g_skipped += 1;
      return -1;
    }

    g_logged += 1;
    return g_skipped.exchange(0);
  }

}
