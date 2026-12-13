#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>

namespace dxvk {

  /** One confirmed elimination, retained for a future match HUD. */
  struct VrMatchKillEvent {
    std::string attacker;
    std::string victim;
    std::string weapon;   ///< 16/11: the killer's class weapon ("X matou Y (arma)"), "" unknown
    std::uint64_t tickMs = 0;
  };

  /**
   * A small, UI-independent history of the most recent match eliminations.
   * Events are stored oldest-to-newest; newest(index) reads newest-first.
   * The caller supplies the timestamp so this model does not depend on a
   * particular clock or thread.
   */
  class VrMatchKillFeedModel {
  public:
    static constexpr std::size_t EventLimit = 5;

    void addKill(const std::string& attacker, const std::string& victim, std::uint64_t tickMs);
    void addKill(const std::string& attacker, const std::string& victim, const std::string& weapon, std::uint64_t tickMs);
    void clear();

    std::size_t size() const { return m_events.size(); }
    bool empty() const { return m_events.empty(); }

    /// Returns the newest event at index 0, or nullptr when index is out of range.
    const VrMatchKillEvent* newest(std::size_t index = 0) const;

  private:
    std::deque<VrMatchKillEvent> m_events;
  };

}
