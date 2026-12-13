#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_quick_menu.h"
#include "vr_math.h"
#include "vr_options_help.h"
#include "vr_term_style.h"

#include <algorithm>

namespace dxvk {

  namespace {
    bool g_menuBodyNoWrap = true;
    // 04/12 (user: the settings menu in the vehicle menu's terminal look): d3d9.vrOptionsMenuStyle
    bool g_termStyle = true;
  }

  void vrQuickMenuSetStyle(bool terminal) {
    g_termStyle = terminal;
    Logger::info(str::format("VR: The VR menu: ", terminal ? "the terminal look" : "the old look", " (d3d9.vrOptionsMenuStyle)"));
  }

  void vrSetMenuBodyNoWrap(bool on) {
    g_menuBodyNoWrap = on;
  }

  bool vrMenuBodyNoWrap() {
    return g_menuBodyNoWrap;
  }

  namespace {

    constexpr uint32_t Width  = 1040;
    constexpr uint32_t Height = 1010;
    // Its width in the room (m), how far ahead of the eyes and how low it opens (m)
    constexpr float    PanelWidth = 1.0f;
    constexpr float    Ahead      = 1.1f;
    constexpr float    Below      = 0.15f;
    constexpr float    MaxPitch   = 1.05f;

    // The layout (pixels): the title, the tabs, the rows, the close button
    // 09/11 (user: "the menu organized"): the tabs in rows of five, whole words on them
    constexpr float TabTop = 68.0f, TabHeight = 56.0f, TabGap = 6.0f;
    constexpr uint32_t TabsPerRow = 5;
    // 14/11: room for three rows of tabs (12 tabs since Coldres / Lugares do corpo): the rows start under the third, the panel is 70 px taller
    constexpr float RowTop = 262.0f, RowHeight = 72.0f;
    constexpr uint32_t MostRows = 9;
    constexpr float LessLeft = 560.0f, LessRight = 640.0f, MoreLeft = 940.0f, MoreRight = 1020.0f;
    constexpr float CloseLeft = 400.0f, CloseRight = 640.0f, CloseTop = 925.0f, CloseBottom = 990.0f;

    // Hover targets: the tabs from 0, then three a row (less, the value, more), then the close button
    constexpr int32_t TabTargets = 100;
    constexpr int32_t RowTargets = 1000;
    constexpr int32_t CloseTarget = 9999;
    // 19/11: the scroll arrows either side of Close, for a tab of more than MostRows rows
    constexpr int32_t ScrollUpTarget = 9001, ScrollDownTarget = 9002;
    constexpr float UpLeft = 120.0f, UpRight = 380.0f, DownLeft = 660.0f, DownRight = 920.0f;
    constexpr uint32_t ScrollStep = 3;

    const VrColour Back  = { 0.02f, 0.03f, 0.02f, 0.88f };
    const VrColour Dark  = { 0.0f, 0.0f, 0.0f, 0.55f };

    // 04/12: the terminal look (pixels and metres; the same place as the old panel)
    constexpr uint32_t TermW = 1600, TermH = 1000;
    constexpr float    TermWidth = 1.40f;
    constexpr float    TTabTop = 124.0f, TTabH = 40.0f, TTabGap = 6.0f, TTabL = 48.0f, TTabR = 1552.0f;
    constexpr float    TCloseL = 1336.0f, TCloseR = 1556.0f, TCloseT = 42.0f, TCloseB = 98.0f;
    constexpr float    TListL = 48.0f, TListR = 740.0f, TListTop = 238.0f, TRowH = 50.0f, TRowGap = 4.0f;
    constexpr uint32_t TRows = 11;
    constexpr float    TArrowL = 748.0f, TArrowR = 780.0f;
    constexpr float    TDetL = 804.0f, TDetR = 1552.0f;
    constexpr float    TValT = 392.0f, TValB = 468.0f, TLessR = 884.0f, TMoreL = 1472.0f;
    constexpr int32_t  LessTarget = 9010, ValueTarget = 9011, MoreTarget = 9012;

  }


  VrQuickMenu::VrQuickMenu(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
  : m_panel(painter, backend, VrPanelId::QuickMenu),
    m_list(Width, Height),
    m_termList(TermW, TermH),
    m_backend(backend),
    m_images(images) { }


  void VrQuickMenu::toggle(const VrPose& head) {
    if (m_open) {
      close();
      return;
    }

    m_items = vrOptionsMenuItems();
    m_tabs.clear();

    for (const VrMenuItem& item : m_items)
      if (std::find(m_tabs.begin(), m_tabs.end(), item.tab) == m_tabs.end())
        m_tabs.push_back(item.tab);

    if (m_tabs.empty())
      return;

    m_tab = std::min<uint32_t>(m_tab, uint32_t(m_tabs.size() - 1));

    // In front of the head, level, a little low, facing it
    VrVector3 forward = vrRotate(head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
    forward.y = 0.0f;
    float length = vrLength(forward);
    forward = length > 1e-3f ? forward * (1.0f / length) : VrVector3 { 0.0f, 0.0f, -1.0f };
    VrVector3 centre = head.position + forward * Ahead - VrVector3 { 0.0f, Below, 0.0f };
    m_pose = vrComputePanelPoseTowards(head, centre, vrLength(centre - head.position), MaxPitch);
    m_pose.position = centre;
    m_open = true;
    m_triggerWas[0] = m_triggerWas[1] = true;
    m_drawn.clear();
    m_term = g_termStyle;

    if (m_term)
      followSelection();

    Logger::info(str::format("VR: The VR menu opens (Y+B), ", m_items.size(), " options in ", m_tabs.size(), " tabs",
      m_term ? str::format(", terminal look; tab ", m_tab, " '", m_tabs[m_tab], "', row ", m_selRow) : std::string()));
  }


  void VrQuickMenu::close() {
    if (!m_open)
      return;

    m_open = false;
    m_panel.hide();

    for (uint32_t i = 0; i < VrHandCount; i++) {
      if (m_laser[i])
        m_backend.hidePointer(VrHand(i));

      m_laser[i] = false;
    }

    Logger::info("VR: The VR menu closes");
  }


  std::vector<uint32_t> VrQuickMenu::rowsOfTab() const {
    std::vector<uint32_t> rows;
    uint32_t seen = 0;

    // 19/11: from the scrolled-to row, at most MostRows
    for (uint32_t i = 0; i < m_items.size() && rows.size() < MostRows; i++) {
      if (m_tab < m_tabs.size() && m_items[i].tab == m_tabs[m_tab]) {
        if (seen++ >= m_scroll)
          rows.push_back(i);
      }
    }

    return rows;
  }


  uint32_t VrQuickMenu::rowCountOfTab() const {
    uint32_t count = 0;

    for (const VrMenuItem& item : m_items)
      if (m_tab < m_tabs.size() && item.tab == m_tabs[m_tab])
        count++;

    return count;
  }


  int32_t VrQuickMenu::hitAt(float x, float y) const {
    if (y >= TabTop && y < RowTop - 8.0f && !m_tabs.empty()) {
      float tabWidth = (float(Width) - 40.0f) / float(TabsPerRow);
      int32_t column = int32_t((x - 20.0f) / tabWidth);
      int32_t line = int32_t((y - TabTop) / (TabHeight + TabGap));
      int32_t t = line * int32_t(TabsPerRow) + column;

      if (column >= 0 && column < int32_t(TabsPerRow) && t >= 0 && t < int32_t(m_tabs.size()))
        return TabTargets + t;
    }

    if (y >= RowTop && y < RowTop + RowHeight * MostRows) {
      int32_t row = int32_t((y - RowTop) / RowHeight);

      if (row < int32_t(rowsOfTab().size())) {
        if (x >= LessLeft && x <= LessRight)
          return RowTargets + row * 3;
        if (x > LessRight && x < MoreLeft)
          return RowTargets + row * 3 + 1;
        if (x >= MoreLeft && x <= MoreRight)
          return RowTargets + row * 3 + 2;
      }
    }

    if (x >= CloseLeft && x <= CloseRight && y >= CloseTop && y <= CloseBottom)
      return CloseTarget;

    if (rowCountOfTab() > MostRows && y >= CloseTop && y <= CloseBottom) {
      if (x >= UpLeft && x <= UpRight)
        return ScrollUpTarget;
      if (x >= DownLeft && x <= DownRight)
        return ScrollDownTarget;
    }

    return -1;
  }


  void VrQuickMenu::press(int32_t target) {
    if (target == CloseTarget) {
      close();
      return;
    }

    // 19/11: scrolled by three rows, never past the last nine
    if (target == ScrollUpTarget || target == ScrollDownTarget) {
      uint32_t count = rowCountOfTab();
      uint32_t most = count > MostRows ? count - MostRows : 0;
      m_scroll = target == ScrollUpTarget ? (m_scroll > ScrollStep ? m_scroll - ScrollStep : 0) : std::min(most, m_scroll + ScrollStep);
      return;
    }

    if (target >= TabTargets && target < RowTargets) {
      if (m_tab != uint32_t(target - TabTargets))
        m_scroll = 0;

      m_tab = uint32_t(target - TabTargets);
      return;
    }

    if (target >= RowTargets) {
      std::vector<uint32_t> rows = rowsOfTab();
      uint32_t row = uint32_t(target - RowTargets) / 3, part = uint32_t(target - RowTargets) % 3;

      if (row >= rows.size())
        return;

      change(m_items[rows[row]], part);
    }
  }


  void VrQuickMenu::change(VrMenuItem& item, uint32_t part) {
    uint32_t count = std::max<uint32_t>(uint32_t(item.values.size()), 1u);
    uint32_t value = std::min(item.get(), count - 1);
    uint32_t next  = part == 0 ? (value + count - 1) % count : (value + 1) % count;

    // 29/11: the body rows stop at their ends (d3d9.vrMenuBodyNoWrap)
    if (item.noWrap && vrMenuBodyNoWrap())
      next = part == 0 ? (value > 0 ? value - 1 : 0) : std::min(value + 1, count - 1);
    item.set(next);
    Logger::info(str::format("VR: The VR menu: '", item.label, "' set to '", item.values.empty() ? std::string() : item.values[std::min(next, count - 1)], "'"));

    // 06/12 (the menu slimmed): 'Menu: simples / completo' builds the open menu again (the same tab when it still exists)
    if (vrOptionsMenuRebuildWanted()) {
      std::string tabName = m_tab < m_tabs.size() ? m_tabs[m_tab] : std::string();
      m_items = vrOptionsMenuItems();
      m_tabs.clear();

      for (const VrMenuItem& it : m_items)
        if (std::find(m_tabs.begin(), m_tabs.end(), it.tab) == m_tabs.end())
          m_tabs.push_back(it.tab);

      auto found = std::find(m_tabs.begin(), m_tabs.end(), tabName);
      m_tab = found != m_tabs.end() ? uint32_t(found - m_tabs.begin()) : 0u;
      m_scroll = 0;
      m_selRow = 0;
      m_drawn.clear();
      Logger::info(str::format("VR: The VR menu built again: ", m_items.size(), " rows in ", m_tabs.size(), " tabs"));
    }
  }


  void VrQuickMenu::paint() {
    const VrPaintFont* font = m_images.font();
    VrColour colour = VrGameImages::hudColour();
    std::vector<uint32_t> rows = rowsOfTab();

    // Drawn again only when something shown changed
    std::string state = std::to_string(m_tab) + "|" + std::to_string(m_scroll) + "|" + std::to_string(m_hover) + "|" + (font ? "f" : "-");

    for (uint32_t r : rows)
      state += "|" + std::to_string(m_items[r].get());

    if (state == m_drawn)
      return;

    m_drawn = state;
    float w = float(Width);
    m_list.clear();
    m_list.fillRoundedRect(0.0f, 0.0f, w, float(Height), 30.0f, Back);

    if (font)
      m_list.drawTextBlock(*font, "FNVVR - Menu VR", 0.5f * w, 40.0f, 0.9f * w, 1.0f, 0.7f, 1, colour);

    // The tabs
    float tabWidth = (w - 40.0f) / float(TabsPerRow);

    for (uint32_t t = 0; t < m_tabs.size(); t++) {
      float left = 20.0f + tabWidth * float(t % TabsPerRow), right = left + tabWidth - 8.0f;
      float top = TabTop + (TabHeight + TabGap) * float(t / TabsPerRow), bottom = top + TabHeight;
      bool chosen = t == m_tab, hovered = m_hover == TabTargets + int32_t(t);
      m_list.fillRoundedRect(left, top, right, bottom, 12.0f, chosen ? colour.faded(0.35f) : hovered ? colour.faded(0.2f) : Dark);

      if (font)
        m_list.drawTextBlock(*font, m_tabs[t], 0.5f * (left + right), 0.5f * (top + bottom), right - left - 10.0f,
          0.8f, 0.6f, 1, chosen ? colour : colour.faded(0.75f));
    }

    // The rows: the option, its value between its arrows
    for (uint32_t r = 0; r < rows.size(); r++) {
      const VrMenuItem& item = m_items[rows[r]];
      float top = RowTop + RowHeight * float(r), bottom = top + RowHeight - 8.0f, middle = 0.5f * (top + bottom);
      int32_t base = RowTargets + int32_t(r) * 3;
      bool rowHovered = m_hover >= base && m_hover < base + 3;
      m_list.fillRoundedRect(20.0f, top, w - 20.0f, bottom, 10.0f, rowHovered ? colour.faded(0.12f) : Dark);

      if (!font)
        continue;

      uint32_t count = std::max<uint32_t>(uint32_t(item.values.size()), 1u);
      std::string value = item.values.empty() ? std::string() : item.values[std::min(item.get(), count - 1)];
      m_list.drawTextBlock(*font, item.label, 290.0f, middle, 520.0f, 0.8f, 0.6f, 1, colour);
      m_list.fillRoundedRect(LessLeft, top + 6.0f, LessRight, bottom - 6.0f, 8.0f, m_hover == base ? colour.faded(0.4f) : colour.faded(0.15f));
      m_list.fillRoundedRect(MoreLeft, top + 6.0f, MoreRight, bottom - 6.0f, 8.0f, m_hover == base + 2 ? colour.faded(0.4f) : colour.faded(0.15f));
      m_list.drawTextBlock(*font, "<", 0.5f * (LessLeft + LessRight), middle, 60.0f, 0.9f, 0.6f, 1, colour);
      m_list.drawTextBlock(*font, ">", 0.5f * (MoreLeft + MoreRight), middle, 60.0f, 0.9f, 0.6f, 1, colour);
      m_list.drawTextBlock(*font, value, 0.5f * (LessRight + MoreLeft), middle, MoreLeft - LessRight - 20.0f, 0.8f, 0.6f, 1,
        m_hover == base + 1 ? colour : colour.faded(0.85f));
    }

    // 19/11: the scroll arrows and where the list is (rows a to b of n), for a tab of more than nine rows
    uint32_t total = rowCountOfTab();

    if (total > MostRows) {
      bool up = m_scroll > 0, down = m_scroll + MostRows < total;
      m_list.fillRoundedRect(UpLeft, CloseTop, UpRight, CloseBottom, 12.0f,
        m_hover == ScrollUpTarget ? colour.faded(0.4f) : up ? colour.faded(0.15f) : Dark);
      m_list.fillRoundedRect(DownLeft, CloseTop, DownRight, CloseBottom, 12.0f,
        m_hover == ScrollDownTarget ? colour.faded(0.4f) : down ? colour.faded(0.15f) : Dark);

      if (font) {
        std::string where = str::format(m_scroll + 1, "-", std::min(total, m_scroll + MostRows), " / ", total);
        m_list.drawTextBlock(*font, str::format("^  ", where), 0.5f * (UpLeft + UpRight), 0.5f * (CloseTop + CloseBottom),
          UpRight - UpLeft - 10.0f, 0.8f, 0.6f, 1, up ? colour : colour.faded(0.4f));
        m_list.drawTextBlock(*font, "v", 0.5f * (DownLeft + DownRight), 0.5f * (CloseTop + CloseBottom),
          DownRight - DownLeft - 10.0f, 0.9f, 0.6f, 1, down ? colour : colour.faded(0.4f));
      }
    }

    // Close
    m_list.fillRoundedRect(CloseLeft, CloseTop, CloseRight, CloseBottom, 12.0f, m_hover == CloseTarget ? colour.faded(0.4f) : colour.faded(0.15f));

    if (font)
      m_list.drawTextBlock(*font, "Fechar (Y+B)", 0.5f * (CloseLeft + CloseRight), 0.5f * (CloseTop + CloseBottom), CloseRight - CloseLeft - 10.0f,
        0.8f, 0.6f, 1, colour);

    if (!m_panel.paint(m_list)) {
      Logger::err("VR: Failed to draw the VR menu, it is not shown");
      m_failed = true;
      close();
    }
  }


  void VrQuickMenu::update(const VrPose& head, const VrPose* const aims[VrHandCount], const bool triggers[VrHandCount]) {
    (void) head;

    if (!m_open || m_failed)
      return;

    // Each laser's spot on the panel (its plane through its centre, facing the eyes); 04/12: the terminal look's size
    const float    panelWidth = m_term ? TermWidth : PanelWidth;
    const uint32_t pixelsW = m_term ? TermW : Width, pixelsH = m_term ? TermH : Height;
    float panelHeight = panelWidth * float(pixelsH) / float(pixelsW);
    VrVector3 right  = vrRotate(m_pose.orientation, VrVector3 { 1.0f, 0.0f, 0.0f });
    VrVector3 up     = vrRotate(m_pose.orientation, VrVector3 { 0.0f, 1.0f, 0.0f });
    VrVector3 normal = vrRotate(m_pose.orientation, VrVector3 { 0.0f, 0.0f, 1.0f });
    int32_t hovers[VrHandCount]  = { -1, -1 };
    float   lengths[VrHandCount] = { 2.0f, 2.0f };
    bool    onPanel[VrHandCount] = { false, false };
    bool    pressed[VrHandCount] = { false, false };

    for (uint32_t i = 0; i < VrHandCount; i++) {
      pressed[i] = triggers[i] && !m_triggerWas[i];
      m_triggerWas[i] = triggers[i];

      if (!aims[i])
        continue;

      VrVector3 way = vrRotate(aims[i]->orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
      float facing = vrDot(way, normal);

      if (std::fabs(facing) > 1e-4f) {
        float t = vrDot(m_pose.position - aims[i]->position, normal) / facing;

        if (t > 0.0f && t < 5.0f) {
          VrVector3 at = aims[i]->position + way * t;
          float x = vrDot(at - m_pose.position, right), y = vrDot(at - m_pose.position, up);

          if (std::fabs(x) <= 0.5f * panelWidth && std::fabs(y) <= 0.5f * panelHeight) {
            float px = (x / panelWidth + 0.5f) * float(pixelsW), py = (0.5f - y / panelHeight) * float(pixelsH);
            hovers[i]  = m_term ? hitTerm(px, py) : hitAt(px, py);
            lengths[i] = t;
            onPanel[i] = true;
          }
        }
      }
    }

    // A press on the panel takes the driving to that hand; off the panel it goes to the other one if that one is on it
    for (uint32_t i = 0; i < VrHandCount; i++) {
      if (pressed[i] && onPanel[i])
        m_hand = i;
    }

    if (!onPanel[m_hand] && onPanel[1 - m_hand])
      m_hand = 1 - m_hand;

    // The hand that drives always shows its laser, the other one while it is on the panel
    for (uint32_t i = 0; i < VrHandCount; i++) {
      if (aims[i] && (onPanel[i] || i == m_hand)) {
        VrPointerSubmission laser;
        laser.origin = *aims[i];
        laser.length = lengths[i];
        laser.active = i == m_hand && hovers[i] >= 0;
        m_backend.showPointer(VrHand(i), laser);
        m_laser[i] = true;
      } else if (m_laser[i]) {
        m_backend.hidePointer(VrHand(i));
        m_laser[i] = false;
      }
    }

    m_hover = hovers[m_hand];

    if (pressed[m_hand] && m_hover >= 0) {
      if (m_term)
        pressTerm(m_hover);
      else
        press(m_hover);
    }

    if (!m_open)
      return;

    if (m_term)
      paintTerm();
    else
      paint();

    if (m_open)
      m_panel.show(m_pose, panelWidth);
  }


  // ---- 04/12 (user: "our SETTINGS menu too, in the same style"): the terminal look ----

  std::vector<uint32_t> VrQuickMenu::allRowsOfTab() const {
    std::vector<uint32_t> rows;

    for (uint32_t i = 0; i < m_items.size(); i++)
      if (m_tab < m_tabs.size() && m_items[i].tab == m_tabs[m_tab])
        rows.push_back(i);

    return rows;
  }


  // The chosen row inside the tab, and in view
  void VrQuickMenu::followSelection() {
    uint32_t total = rowCountOfTab();
    m_selRow = total ? std::min(m_selRow, total - 1) : 0u;

    if (m_selRow < m_scroll)
      m_scroll = m_selRow;
    else if (m_selRow >= m_scroll + TRows)
      m_scroll = m_selRow + 1 - TRows;

    m_scroll = std::min(m_scroll, total > TRows ? total - TRows : 0u);
  }


  namespace {

    // The tabs in two rows (more than 14: still two, narrower)
    uint32_t tabsPerRow(size_t count) {
      return std::max<uint32_t>(1u, uint32_t((count + 1) / 2));
    }

  }


  int32_t VrQuickMenu::hitTerm(float x, float y) const {
    if (x >= TCloseL && x <= TCloseR && y >= TCloseT && y <= TCloseB)
      return CloseTarget;

    uint32_t perRow = tabsPerRow(m_tabs.size());
    float tabW = (TTabR - TTabL) / float(perRow);

    if (y >= TTabTop && y < TTabTop + 2.0f * TTabH + TTabGap && x >= TTabL && x < TTabR) {
      uint32_t line = y < TTabTop + TTabH + 0.5f * TTabGap ? 0u : 1u;
      uint32_t t = line * perRow + uint32_t((x - TTabL) / tabW);

      if (t < m_tabs.size())
        return TabTargets + int32_t(t);
    }

    uint32_t total = rowCountOfTab();

    for (uint32_t i = 0; i < TRows && m_scroll + i < total; i++) {
      float top = TListTop + float(i) * (TRowH + TRowGap);

      if (x >= TListL && x <= TListR && y >= top && y <= top + TRowH)
        return RowTargets + int32_t(m_scroll + i);
    }

    if (total > TRows && x >= TArrowL && x <= TArrowR) {
      float bottom = TListTop + float(TRows) * (TRowH + TRowGap) - TRowGap;

      if (y >= TListTop && y <= TListTop + 40.0f)
        return ScrollUpTarget;

      if (y >= bottom - 40.0f && y <= bottom)
        return ScrollDownTarget;
    }

    if (y >= TValT && y <= TValB && total) {
      if (x >= TDetL && x <= TLessR)
        return LessTarget;
      if (x > TLessR + 8.0f && x < TMoreL - 8.0f)
        return ValueTarget;
      if (x >= TMoreL && x <= TDetR)
        return MoreTarget;
    }

    return -1;
  }


  void VrQuickMenu::pressTerm(int32_t target) {
    if (target == CloseTarget) {
      close();
      return;
    }

    if (target == ScrollUpTarget || target == ScrollDownTarget) {
      uint32_t total = rowCountOfTab();
      uint32_t most = total > TRows ? total - TRows : 0u;
      m_scroll = target == ScrollUpTarget ? (m_scroll > ScrollStep ? m_scroll - ScrollStep : 0u) : std::min(most, m_scroll + ScrollStep);
      return;
    }

    if (target >= TabTargets && target < RowTargets) {
      uint32_t tab = uint32_t(target - TabTargets);

      if (tab != m_tab) {
        m_tab = tab;
        m_scroll = 0;
        m_selRow = 0;
        Logger::info(str::format("VR: The VR menu: tab '", m_tabs[m_tab], "' (", rowCountOfTab(), " rows)"));
      }

      return;
    }

    if (target >= RowTargets && target < ScrollUpTarget) {
      m_selRow = uint32_t(target - RowTargets);
      followSelection();
      return;
    }

    if (target == LessTarget || target == ValueTarget || target == MoreTarget) {
      std::vector<uint32_t> rows = allRowsOfTab();

      if (m_selRow < rows.size())
        change(m_items[rows[m_selRow]], uint32_t(target - LessTarget));
    }
  }


  void VrQuickMenu::paintTerm() {
    const VrPaintFont* font = m_images.font();
    std::vector<uint32_t> rows = allRowsOfTab();
    uint32_t total = uint32_t(rows.size());
    bool english = vrOptionsMenuEnglish();

    // Drawn again only when something shown changed
    std::string state = str::format(m_tab, "|", m_scroll, "|", m_hover, "|", m_selRow, "|", font ? 1 : 0, "|", english ? 1 : 0);

    for (uint32_t i = m_scroll; i < total && i < m_scroll + TRows; i++)
      state += "|" + std::to_string(m_items[rows[i]].get());

    if (m_selRow < total && m_selRow >= m_scroll + TRows)
      state += "|" + std::to_string(m_items[rows[m_selRow]].get());

    if (state == m_drawn)
      return;

    m_drawn = state;
    VrPaintList& list = m_termList;
    list.clear();
    VrTerm::frame(list);

    if (font)
      VrTerm::text(list, *font, VrTerm::upper(VrTerm::codePage(english ? "Settings" : u8"Configurações")), 56.0f, 72.0f, 40.0f, 760.0f, 0,
        VrTerm::Bright);

    VrTerm::tab(list, font, TCloseL, TCloseT, TCloseR, TCloseB, VrTerm::codePage(english ? "[X] Close" : "[X] Fechar"), 20.0f, false,
      m_hover == CloseTarget);

    // The tabs, two rows
    uint32_t perRow = tabsPerRow(m_tabs.size());
    float tabW = (TTabR - TTabL) / float(perRow);

    for (uint32_t t = 0; t < m_tabs.size(); t++) {
      float l = TTabL + tabW * float(t % perRow), top = TTabTop + (TTabH + TTabGap) * float(t / perRow);
      VrTerm::tab(list, font, l + 2.0f, top, l + tabW - 2.0f, top + TTabH, m_tabs[t], 15.0f, t == m_tab, m_hover == TabTargets + int32_t(t));
    }

    VrTerm::rule(list, 40.0f, 1560.0f, 222.0f, VrTerm::Faint);

    // The rows: the label, its value at the right end
    for (uint32_t i = 0; i < TRows && m_scroll + i < total; i++) {
      uint32_t index = m_scroll + i;
      const VrMenuItem& item = m_items[rows[index]];
      uint32_t count = std::max<uint32_t>(uint32_t(item.values.size()), 1u);
      std::string value = item.values.empty() ? std::string() : item.values[std::min(item.get(), count - 1)];
      float top = TListTop + float(i) * (TRowH + TRowGap);
      VrTerm::row(list, font, TListL, top, TListR, top + TRowH, item.label, value, 19.0f, index == m_selRow, m_hover == RowTargets + int32_t(index));
    }

    if (total > TRows) {
      float bottom = TListTop + float(TRows) * (TRowH + TRowGap) - TRowGap;
      VrTerm::button(list, font, TArrowL, TListTop, TArrowR, TListTop + 40.0f, "^", 16.0f, m_scroll > 0, m_hover == ScrollUpTarget);
      VrTerm::button(list, font, TArrowL, bottom - 40.0f, TArrowR, bottom, "v", 16.0f, m_scroll + TRows < total, m_hover == ScrollDownTarget);
      VrTerm::scrollBar(list, 0.5f * (TArrowL + TArrowR) - 2.0f, TListTop + 50.0f, bottom - 50.0f, m_scroll, TRows, total);
    }

    // The chosen row: its value big between its arrows, its values, what it does
    if (m_selRow < total && font) {
      const VrMenuItem& item = m_items[rows[m_selRow]];
      uint32_t count = std::max<uint32_t>(uint32_t(item.values.size()), 1u);
      uint32_t at = std::min(item.get(), count - 1);
      std::string value = item.values.empty() ? std::string() : item.values[at];
      bool single = item.values.size() <= 1 || (item.values.size() == 2 && item.values[0] == item.values[1]);
      bool stops = item.noWrap && vrMenuBodyNoWrap();

      VrTerm::text(list, *font, VrTerm::upper(m_tabs[m_tab]), TDetL, 250.0f, 15.0f, TDetR - TDetL, 0, VrTerm::Dim);
      VrTerm::block(list, *font, VrTerm::upper(item.label), TDetL, 274.0f, 26.0f, TDetR - TDetL, 2, VrTerm::Bright);

      if (single) {
        // An action ("Abrir", "Começar"): one button
        VrTerm::button(list, font, TDetL, TValT, TDetR, TValB, value, 26.0f, true, m_hover == ValueTarget || m_hover == LessTarget || m_hover == MoreTarget);
      } else {
        VrTerm::button(list, font, TDetL, TValT, TLessR, TValB, "<", 28.0f, !stops || at > 0, m_hover == LessTarget);
        VrTerm::button(list, font, TMoreL, TValT, TDetR, TValB, ">", 28.0f, !stops || at + 1 < count, m_hover == MoreTarget);
        VrTerm::box(list, TLessR + 8.0f, TValT, TMoreL - 8.0f, TValB, m_hover == ValueTarget ? 3.0f : 2.0f, VrTerm::Bright,
          m_hover == ValueTarget ? VrColour { 0.10f, 0.45f, 0.18f, 0.95f } : VrTerm::Fill);
        VrTerm::text(list, *font, value, 0.5f * (TLessR + TMoreL), 0.5f * (TValT + TValB), 30.0f, TMoreL - TLessR - 40.0f, 1, VrTerm::Bright);

        // Where the value is among them: a tick per value (a bar past 40)
        float l = TDetL, r = TDetR, y = TValB + 16.0f;

        if (count <= 40) {
          float step = (r - l) / float(count);

          for (uint32_t i = 0; i < count; i++)
            list.fillRect(l + step * float(i) + 2.0f, y, l + step * float(i + 1) - 2.0f, y + 10.0f, i == at ? VrTerm::Bright : i < at ? VrTerm::Dim : VrTerm::Faint);
        } else {
          list.fillRect(l, y, r, y + 10.0f, VrTerm::Faint);
          list.fillRect(l, y, l + (r - l) * float(at + 1) / float(count), y + 10.0f, VrTerm::Bright);
        }

        // Its values
        std::string all;

        for (uint32_t i = 0; i < item.values.size(); i++)
          all += (i ? "  \xB7  " : "") + item.values[i];

        VrTerm::text(list, *font, VrTerm::upper(VrTerm::codePage(english ? "Values" : "Valores")), TDetL, 524.0f, 14.0f, 300.0f, 0, VrTerm::Dim);
        VrTerm::block(list, *font, all, TDetL, 542.0f, 14.0f, TDetR - TDetL, 3, VrTerm::Text);
      }

      const char* help = vrOptionsHelp(item.label);
      VrTerm::rule(list, TDetL, TDetR, 628.0f, VrTerm::Faint);
      VrTerm::text(list, *font, VrTerm::upper(VrTerm::codePage(english ? "What it does" : u8"O que faz")), TDetL, 652.0f, 14.0f, 300.0f, 0, VrTerm::Dim);
      VrTerm::block(list, *font, help ? VrTerm::codePage(help) : VrTerm::codePage(english ? "(no description)" : u8"(sem descrição)"),
        TDetL, 676.0f, 19.0f, TDetR - TDetL, 5, help ? VrTerm::Text : VrTerm::Dim);
    }

    // The hints
    std::vector<std::pair<std::string, std::string>> keys = {
      { VrTerm::codePage(english ? "Trigger" : "Gatilho"), VrTerm::codePage(english ? "Choose" : "Escolher") },
      { "< >", VrTerm::codePage(english ? "Change the value" : "Mudar o valor") },
      { "Y+B", VrTerm::codePage(english ? "Close" : "Fechar") } };
    VrTerm::hints(list, font, 56.0f, 1544.0f, 936.0f, keys,
      VrTerm::codePage(str::format(english ? "FNVVR \xC2\xB7 VR menu \xC2\xB7 saved in fnvvr\\vr_options.ini \xC2\xB7 " : u8"FNVVR \xC2\xB7 menu VR \xC2\xB7 salvo em fnvvr\\vr_options.ini \xC2\xB7 ",
        m_items.size(), english ? " options in " : u8" opções em ", m_tabs.size(), english ? " tabs" : " abas")), 972.0f);

    if (!m_panel.paint(list)) {
      Logger::err("VR: Failed to draw the VR menu (terminal look), it is not shown");
      m_failed = true;
      close();
    }
  }

}
