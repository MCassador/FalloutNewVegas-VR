#pragma once

#include <string>

namespace dxvk {

  /**
   * \brief What the game is showing, as far as the VR layer cares
   */
  enum class VrGameStateKind {
    Unknown,
    MainMenu,
    Loading,
    /// A menu other than the Pip-Boy pauses the game
    Menu,
    PipBoy,
    InGame,
  };

  /**
   * \brief Reads the game's main menu, loading screen and menu mode flags
   *
   * Only reads memory and calls one side-effect-free game function, on the
   * game's main thread. The addresses and how they were found are in
   * findings/main-loop.md.
   */
  uint32_t vrGameStateLiveMenuId();

  class VrGameState {

  public:

    /**
     * \brief Checks that the executable is the supported version
     * \returns \c false if the state cannot be read, read() then reports Unknown
     */
    bool initialize();

    /**
     * \brief Reads the current state
     */
    VrGameStateKind read() const;

    static const char* name(VrGameStateKind kind);

  private:

    bool m_available = false;
    // 29/10: the Pip-Boy was the last state read (its closing is still the Pip-Boy, see read)
    mutable bool m_wasPipBoy = false;
    // 12/11 (user, a guest in co-op: "I boarded my Vertibird, it went invisible and I was stuck"; the log: "menu" for
    // 26 s with only the HUD open and the menu mode 0): what made the last "menu", and since when a menu was held only
    // by a pause menu's object no menu shows or by the live Pip-Boy's flag with the Pip-Boy shut
    mutable uint32_t m_why        = 0;
    mutable uint32_t m_staleSince = 0;
    mutable bool     m_staleSaid  = false;

  public:

    /// 12/11: why the last read said "menu" (for the log)
    std::string why() const;
    /// 02/12: the bits of why() (1 menu mode, 2 live Pip-Boy flag, 4 pause menu's object, 8 a live menu, 16 Pip-Boy shown, 32 pause shown)
    uint32_t whyBits() const { return m_why; }

  };

}
