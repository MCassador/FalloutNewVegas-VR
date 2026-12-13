#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "vr_match_mode.h"

namespace dxvk {

  /**
   * \brief 16/11 (PVP-DESIGN.md 9, item 5): the PvP-only progression, apart from the campaign
   *
   * <game>\fnvvr\pvp_profile.ini, written by FNVVR only (never the game's save): XP (50 a match, 10 a kill, 100 a win),
   * level every 1000 XP, a title by level (cosmetic only: no unlock gives power), the totals and the last 20 matches.
   * Recorded once a round when it is Finished (the round id kept in the file, so a reload does not count it twice).
   */
  struct VrPvpProfileSummary {
    uint32_t xp = 0, level = 1, matches = 0, wins = 0, kills = 0, deaths = 0;
    uint32_t title = 0;                    ///< 0 recruit, 1 soldier, 2 veteran, 3 legend (cosmetic)
    uint32_t hordeBest = 0;                ///< 17/11: the best Horde wave reached
    std::vector<std::string> history;      ///< newest first, at most 20 ("16/11 21:05 TDM THE STRIP 12/4 V")
  };

  /// The round's result for us (self = our match id), once per round id
  void vrPvpProfileRecord(const VrMatchSnapshot& snapshot, uint8_t self);

  /// The profile as on disk (read once, then kept up to date)
  VrPvpProfileSummary vrPvpProfileGet();

}
