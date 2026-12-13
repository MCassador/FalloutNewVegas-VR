#pragma once

#include <string>
#include <vector>

#include "vr_game_images.h"
#include "vr_options_menu.h"
#include "vr_paint_panel.h"

namespace dxvk {

  /**
   * \brief 02/11 (user: the VR menu in tabs, opened by Y+B as the Mario Galaxy mod's): the VR options on a panel in
   *    front of the player, a tab per subject, each option's value changed with a hand's laser and trigger
   *    (its arrows, or the value itself); the same options as the game's VR page, saved the same way.
   *    08/11: a laser in each hand, as on the game's menus: the hand whose trigger was pressed last on the panel drives
   */
  /// 04/12: d3d9.vrOptionsMenuStyle (True the terminal look, from the next opening)
  void vrQuickMenuSetStyle(bool terminal);

  class VrQuickMenu {

  public:

    VrQuickMenu(VrPainter& painter, IVRBackend& backend, VrGameImages& images);

    bool isOpen() const {
      return m_open;
    }

    /// Opens it in front of the head (tracking space), or closes it
    void toggle(const VrPose& head);

    void close();

    /**
     * \brief Each frame while open: the hands' lasers on it, their triggers
     *
     * \param [in] head Head pose in tracking space
     * \param [in] aims Each controller's aim pose (tracking space), nullptr without it
     * \param [in] triggers Each one's trigger held
     */
    void update(const VrPose& head, const VrPose* const aims[VrHandCount], const bool triggers[VrHandCount]);

  private:

    VrPaintPanel   m_panel;
    VrPaintList    m_list;
    // 04/12 (user: "our SETTINGS menu too, in the same style" as the vehicle menu): the terminal look (d3d9.vrOptionsMenuStyle,
    // vr_term_style.cpp): the tabs in two rows, the tab's rows on the left (one chosen), the chosen one's value big on the right
    // with its arrows, its values and what it does (vr_options_help.cpp); the same items, set and saved the same way
    VrPaintList    m_termList;
    bool           m_term     = false;   // the look of this opening
    uint32_t       m_selRow   = 0;       // the chosen row, in the tab
    IVRBackend&    m_backend;
    VrGameImages&  m_images;

    std::vector<VrMenuItem>  m_items;
    std::vector<std::string> m_tabs;

    VrPose   m_pose;
    bool     m_open      = false;
    bool     m_failed    = false;
    bool     m_triggerWas[VrHandCount] = { true, true };
    bool     m_laser[VrHandCount]      = { false, false };
    uint32_t m_hand      = uint32_t(VrHand::Right);
    uint32_t m_tab       = 0;
    // 19/11 (user: one tab with all of FSR 3.1, scrolled): the first row shown of the tab (9 shown at once)
    uint32_t m_scroll    = 0;
    // What the laser is on: -1 none; tabs, rows' arrows and value, the close button
    int32_t  m_hover     = -1;
    std::string m_drawn;

    void paint();

    int32_t hitAt(float x, float y) const;

    void press(int32_t target);

    std::vector<uint32_t> rowsOfTab() const;
    uint32_t rowCountOfTab() const;

    /// 04/12: one of the item's values: \p part 0 the previous, 1 the next (its value pressed), 2 the next; as the arrows always did
    void change(VrMenuItem& item, uint32_t part);

    // 04/12: the terminal look
    std::vector<uint32_t> allRowsOfTab() const;
    void followSelection();
    int32_t hitTerm(float x, float y) const;
    void pressTerm(int32_t target);
    void paintTerm();

  };

}
