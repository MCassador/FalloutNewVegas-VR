#pragma once

#include <map>
#include <string>
#include <vector>

#include "vr_game_images.h"
#include "vr_match_mode.h"
#include "vr_net.h"
#include "vr_nvcoop_bridge.h"
#include "vr_paint_panel.h"

namespace dxvk {

  /**
   * \brief 15/11 (PvP stage 1, PVP-DESIGN.md): the PvP screen, separate from the co-op rooms' (Salas Online): the PvP
   *    rooms' browser (NVCoop API 13, PvP rooms only), "Criar partida" (mode, arena, bots, time, score, most players),
   *    and in a PvP session the pre-match lobby (team NCR/Legion with balance, class with its kit, PRONTO, the host's
   *    INICIAR), the start's progress and the end's REVANCHE / SAIR. Opened by the main menu's "PvP", the rooms
   *    screen's PVP button and the VR menu's Online tab. In a match the Wait button shows the scoreboard instead of the
   *    game's sleep/wait (a panel of its own, no input taken).
   *
   *    Every button and row is one entry of a table built each frame (layout()): the same entries are drawn and hit,
   *    so a click lands where it is drawn. Texts PT/EN (the VR menu's language) in the font's code page.
   */
  class VrPvpScreen {

  public:

    VrPvpScreen(VrPainter& painter, IVRBackend& backend, VrGameImages& images);

    bool isOpen() const { return m_open; }

    bool usable();

    void open(const VrPose& head, const std::string& from);

    void close(const char* why);

    /// Closed while the PvP character loads (the game needs the controls): open again now (the lobby is up, or it failed)
    bool wantsReopen();

    /// 16/11 (end screen): a round just ended (its results not shown yet): open now, for everyone
    bool wantsResults();

    void update(const VrPose* const aims[VrHandCount], const bool triggers[VrHandCount], bool back, bool atMainMenu);

    /// The match's scoreboard (its own panel; no input taken): toggled by the Wait press in a match, hidden out of one
    void toggleScoreboard(const VrPose& head);

    /// 16/11: the match's small HUD in front of the head (clock, score/lead, streak and reward, kill feed); hidden
    /// out of a running match or with this screen open
    void updateHud(const VrPose* head, bool inMatch);

    /// 16/11 (MODWVR's death screen): we died in a running match: open now (closed again by the respawn)
    bool wantsDeathScreen();

    /// 16/11: opened by Y in a match (the scoreboard with its actions); Y closes it again
    void openScoreboard(const VrPose& head);
    bool openedAsScoreboard() const { return m_open && m_openedByY; }
    void updateScoreboard(bool inMatch);

  private:

    enum class Page { Browser, Create, Session, Arsenal, Name };

    struct Button {
      int32_t     target;
      float       l, t, r, b;
      std::string label;
      bool        enabled;
      bool        selected;
    };

    VrPaintPanel   m_panel;
    VrPaintPanel   m_boardPanel;
    VrPaintList    m_list;
    VrPaintList    m_boardList;
    IVRBackend&    m_backend;
    VrGameImages&  m_images;

    VrPose   m_pose;
    VrPose   m_boardPose;
    bool     m_open      = false;
    bool     m_failed    = false;
    bool     m_board     = false;
    bool     m_triggerWas[VrHandCount] = { true, true };
    bool     m_backWas   = true;
    bool     m_laser[VrHandCount]      = { false, false };
    uint32_t m_hand      = uint32_t(VrHand::Right);
    int32_t  m_hover     = -1;
    bool     m_atMainMenu = false;
    Page     m_page      = Page::Browser;

    // PvP rooms from the relay (refreshed each 2 s while the browser shows), the one picked by its id
    std::vector<VrNvcoopPvpRoomInfo> m_rooms;
    uint8_t  m_picked[8] = { };
    bool     m_hasPicked = false;
    uint32_t m_refreshAt = 0;

    VrMatchSettings m_settings;
    VrNvcoopPvpStatus m_pvp = { };
    bool     m_hasApi = false;
    // Hidden while the PvP character loads; shown again by wantsReopen (bounded by NVCoop's PvP phase)
    bool     m_resume = false;
    bool     m_closeWhenLeft = false;   ///< 17/11: SAIR / FECHAR SALA pressed: closed when NVCoop says PvP is over
    // 15/11 (join in progress): the late join's step last frame (closed once we are placed)
    VrMatchLateJoin m_lateWas = VrMatchLateJoin::None;
    // 16/11: the round whose results were opened
    uint32_t m_resultsRound = 0;
    // 16/11: the death screen (opened by our death, closed by the respawn) and when we went down
    bool     m_deathShown = false;
    bool     m_openedByDeath = false;
    bool     m_openedByY = false;
    uint32_t m_deathAt = 0;
    // The host's kick, asked twice
    uint8_t  m_kickId = 0xFF;
    uint32_t m_kickUntil = 0;
    // The HUD's own panel
    VrPaintPanel m_hudPanel;
    VrPaintList  m_hudList;
    std::string  m_hudDrawn;
    // 17/11: the big banner in front (countdowns, the round's winner)
    VrPaintPanel m_bannerPanel;
    VrPaintList  m_bannerList;
    std::string  m_bannerDrawn;
    bool         m_bannerShown = false;
    void updateBanner(const VrMatchSnapshot* snapshot);
    // 16/11 (PVP-DESIGN.md 9, items 6/8): the HUD's announcements (start, lead change, last minute, specials arriving)
    std::string  m_annText;
    uint32_t     m_annUntil = 0;
    bool         m_annRed = false;
    uint32_t     m_annRound = 0;
    uint32_t     m_annLastMinuteRound = 0;
    int          m_annLead = 0;
    std::map<uint8_t, uint8_t> m_annSpecials;
    uint32_t     m_hudAt = 0;
    bool         m_hudShown = false;
    uint32_t m_leaveConfirmUntil = 0;

    std::string m_message;
    uint32_t    m_messageUntil = 0;
    bool        m_messageError = false;
    std::string m_drawn;
    std::string m_boardDrawn;
    uint32_t    m_boardAt = 0;

    std::vector<Button> m_buttons;

    // 15/11 (user: each player types his PvP name): kept in fnvvr\pvp.ini; the Steam name until one is typed
    std::string m_name;
    std::string m_draft;
    bool        m_shift = false;
    bool        m_nameLoaded = false;
    // 15/11 (online): the class last picked, told to NVCoop (API v15) before hosting or joining
    VrMatchClass m_preferredClass = VrMatchClass::Assault;

    void loadName();
    void saveName();

    void refresh(bool force);
    void layout();
    void paint();
    void paintBoard();
    int32_t hitAt(float x, float y) const;
    void press(int32_t target);
    void say(const std::string& message, uint32_t ms, bool error);
    std::string statusLine(bool& error) const;
    void rosterRows(VrPaintList& list, const VrMatchSnapshot& snapshot, float top, float rowHeight, uint32_t rowsPerColumn,
      float scale, bool actions = false) const;
    void paintHud(const VrMatchSnapshot& snapshot);
    const VrImage* weaponIcon(uint32_t formId);

    // 16/11: the arsenal's tab (0 the class weapons, 1 the pistol) and the weapons' picture paths read
    uint32_t m_arsenalTab = 0;
    std::map<uint32_t, std::string> m_weaponIcons;

  };

}
