#include "vr_match_killfeed.h"

namespace dxvk {

  void VrMatchKillFeedModel::addKill(
      const std::string& attacker,
      const std::string& victim,
      std::uint64_t tickMs) {
    addKill(attacker, victim, std::string(), tickMs);
  }

  void VrMatchKillFeedModel::addKill(
      const std::string& attacker,
      const std::string& victim,
      const std::string& weapon,
      std::uint64_t tickMs) {
    VrMatchKillEvent event;
    event.attacker = attacker;
    event.victim = victim;
    event.weapon = weapon;
    event.tickMs = tickMs;
    m_events.push_back(event);

    while (m_events.size() > EventLimit)
      m_events.pop_front();
  }

  void VrMatchKillFeedModel::clear() {
    m_events.clear();
  }

  const VrMatchKillEvent* VrMatchKillFeedModel::newest(std::size_t index) const {
    if (index >= m_events.size())
      return nullptr;

    return &m_events[m_events.size() - 1 - index];
  }

}


