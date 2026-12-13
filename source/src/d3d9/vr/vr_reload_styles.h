#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * \brief 13/11: how the weapons reloaded by hand behave per kind, ported from MODWVR
   *
   * The tube-fed styles follow the logic of MODWVR 1.1.4
   * (fnv-re/modwvr-exato-ferrolho.md §2.3 (the "manual action" of tube
   * guns), §5.1 (working the action with a live round chambered throws it out of the inventory) and
   * fnv-re/modwvr-exato-bolsa.md §9 (a tube gun takes one round per grab).
   */
  struct VrReloadStyles {
    /// d3d9.vrAmmoGuard: the clip never holds more rounds than the inventory has (the infinite ammo of 13/11)
    bool ammoGuard           = true;
    /// d3d9.vrTubeWorkEachShot: a tube-fed weapon with a pump or lever keeps its spent shell in the chamber after
    /// every shot: it fires again only once its pump or lever is worked (MODWVR's manual action)
    bool tubeWorkEachShot    = true;
    /// d3d9.vrTubeEjectsLive: working that pump or lever with a live round chambered throws the round out (it falls
    /// at the port, out of the inventory until picked up) and chambers the next (with vrTubeWorkEachShot)
    bool tubeEjectsLive      = true;
    /// d3d9.vrTubeOneRoundPerGrab: a tube-fed weapon takes one round per trip of the hand behind the back
    bool tubeOneRoundPerGrab = true;
  };

  void vrSetReloadStyles(const VrReloadStyles& styles);

  const VrReloadStyles& vrReloadStyles();

  /**
   * \brief The model a live round thrown out of the port wears, for its ammunition
   *
   * A shotgun shell for the shotguns' ammunition, a cartridge's casing otherwise.
   */
  const char* vrReloadEjectModel(const uint8_t* ammo);

  /**
   * \brief Whether a reload line may be logged now
   *
   * At most 600 lines a session and 20 a second; the lines left out are counted and said in the next one.
   *
   * \returns The lines left out since the last one allowed, or -1 if this one is not allowed
   */
  int32_t vrReloadLogAllowed();

}
