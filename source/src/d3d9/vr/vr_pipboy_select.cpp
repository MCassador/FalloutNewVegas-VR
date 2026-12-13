// 12/11 (user: "the Pip-Boys must not be listed apart in Apparel: can't it be done as the Select Pip-Boy did?"): see
// vr_pipboy_select.h. Our own drawing on a panel, the lasers as the chat's screen's (vr_net_chat.cpp). Every step logged
// ("VR: Pip-Boy select: ...").
#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_math.h"
#include "vr_options_menu.h"
#include "vr_paint_panel.h"
#include "vr_pipboy_select.h"

namespace dxvk {

  // vr_weapon_hand.cpp: the VR menu's switcher (the Pip-Boys carried, the one worn, one put on)
  std::vector<std::string> vrPipBoyChoices();
  uint32_t vrPipBoyChoiceWorn();
  void vrChoosePipBoy(uint32_t index);

  namespace {

    // The panel: in front of the head, a little nearer than the chat's
    constexpr uint32_t Width      = 1200;
    constexpr uint32_t Height     = 900;
    constexpr float    PanelWidth = 0.95f;
    constexpr float    Ahead      = 0.8f;
    constexpr float    Below      = 0.08f;
    constexpr float    MaxPitch   = 1.05f;

    // Rows: at most this many Pip-Boys
    constexpr uint32_t MostRows  = 6;
    constexpr float    RowLeft   = 100.0f, RowRight = 1100.0f;
    constexpr float    RowTop    = 150.0f, RowHeight = 82.0f, RowGap = 12.0f;
    constexpr float    ShutLeft  = 400.0f, ShutRight = 800.0f, ShutTop = 735.0f, ShutBottom = 815.0f;
    constexpr float    CloseLeft = 1100.0f, CloseRight = 1172.0f, CloseTop = 24.0f, CloseBottom = 92.0f;

    constexpr int32_t  CloseTarget = 1;
    constexpr int32_t  ShutTarget  = 2;
    constexpr int32_t  RowTargets  = 100;

    // A Pip-Boy chosen with the Pip-Boy open waits for it to close at most this long (ms)
    constexpr uint32_t PendingMs = 8000;

    // The Pip-Boy's amber on black (the chat's)
    const VrColour Amber = { 1.0f, 0.714f, 0.259f, 1.0f };
    const VrColour Dim   = { 1.0f, 0.714f, 0.259f, 0.55f };
    const VrColour Black = { 0.0f, 0.0f, 0.0f, 1.0f };
    const VrColour Lit   = { 0.20f, 0.143f, 0.052f, 1.0f };

    bool english() {
      return vrOptionsMenuEnglish();
    }

    const char* tr(const char* portuguese, const char* englishText) {
      return english() ? englishText : portuguese;
    }

    // UTF-8 in the panel font's code page (Windows-1252: the game's font); what it lacks as '?'
    std::string codePage(const std::string& text) {
      std::string out;
      const unsigned char* p = reinterpret_cast<const unsigned char*>(text.c_str());

      while (*p) {
        if (p[0] < 0x80) {
          out += char(*p++);
        } else if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
          uint32_t cp = ((p[0] & 0x1Fu) << 6) | (p[1] & 0x3Fu);
          out += cp < 0x100 ? char(cp) : '?';
          p += 2;
        } else {
          p++;

          while ((*p & 0xC0) == 0x80)
            p++;

          out += '?';
        }
      }

      return out;
    }

    std::string upper(std::string text) {
      for (char& c : text)
        if (c >= 'a' && c <= 'z')
          c = char(c - 'a' + 'A');
      return text;
    }

    void outline(VrPaintList& list, float l, float t, float r, float b, float radius, float thick, const VrColour& line, const VrColour& inside) {
      list.fillRoundedRect(l, t, r, b, radius, line);
      list.fillRoundedRect(l + thick, t + thick, r - thick, b - thick, std::max(radius - thick, 0.0f), inside);
    }

    void textAt(VrPaintList& list, const VrPaintFont& font, const std::string& text, float x, float cy, float scale, float maxWidth,
                uint32_t align, const VrColour& colour) {
      float width = VrPaintList::measureText(font, text, 1.0f);

      if (width <= 0.0f)
        return;

      scale = std::min(scale, maxWidth / width);
      float capitals = font.metrics.glyph('A').ascent * scale;
      float left = align == 0 ? x : align == 1 ? x - 0.5f * width * scale : x - width * scale;
      list.drawText(font, text, left, cy + 0.5f * capitals, scale, colour);
    }

    std::atomic<bool> g_asked { false };
    std::string       g_askedFrom;

    // A Pip-Boy chosen with the Pip-Boy open: its name, put on once it has closed
    std::string g_pendingName;
    uint32_t    g_pendingAt = 0;
    std::atomic<bool> g_pending { false };

    // Puts on the Pip-Boy of that name (the list read again: the VR menu may have read it since)
    bool chooseByName(const std::string& name, const char* when) {
      std::vector<std::string> names = vrPipBoyChoices();

      for (uint32_t i = 0; i < names.size(); i++) {
        if (names[i] == name) {
          Logger::info(str::format("VR: Pip-Boy select: '", name, "' put on (", when, ")"));
          vrChoosePipBoy(i);
          return true;
        }
      }

      Logger::warn(str::format("VR: Pip-Boy select: '", name, "' is not carried any more (", names.size(), " Pip-Boy(s) carried): nothing put on"));
      return false;
    }

    class SelectPanel {

    public:

      SelectPanel(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
      : m_panel(painter, backend, VrPanelId::PipBoySelect), m_list(Width, Height), m_backend(backend), m_images(images) { }

      bool isOpen() const {
        return m_open;
      }

      bool usable() {
        return !m_failed && m_images.font() != nullptr;
      }

      void open(const VrPose& head, const std::string& from, VrGameStateKind state) {
        m_names = vrPipBoyChoices();
        m_worn  = vrPipBoyChoiceWorn();
        m_state = state;

        if (m_names.size() > MostRows)
          m_names.resize(MostRows);

        VrVector3 forward = vrRotate(head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
        forward.y = 0.0f;
        float length = vrLength(forward);
        forward = length > 1e-3f ? forward * (1.0f / length) : VrVector3 { 0.0f, 0.0f, -1.0f };
        VrVector3 centre = head.position + forward * Ahead - VrVector3 { 0.0f, Below, 0.0f };
        m_pose = vrComputePanelPoseTowards(head, centre, vrLength(centre - head.position), MaxPitch);
        m_pose.position = centre;

        std::string list;

        for (uint32_t i = 0; i < m_names.size(); i++)
          list += str::format(list.empty() ? "'" : ", '", m_names[i], i == m_worn ? "' (worn)" : "'");

        if (!m_open)
          Logger::info(str::format("VR: Pip-Boy select: panel opened (from ", from, "), ", m_names.size(), " Pip-Boy(s): ",
            list.empty() ? std::string("none found") : list, state == VrGameStateKind::PipBoy ? "; the Pip-Boy open (one chosen: it closes first)" : ""));
        else
          Logger::info(str::format("VR: Pip-Boy select: asked again (", from, "): the list read again, the panel in front of the head again"));

        m_open = true;
        m_triggerWas[0] = m_triggerWas[1] = true;
        m_backWas = true;
        m_hover = -1;
        m_drawn.clear();
      }

      void close(const char* why) {
        if (!m_open)
          return;

        m_open = false;
        m_panel.hide();

        for (uint32_t i = 0; i < VrHandCount; i++) {
          if (m_laser[i])
            m_backend.hidePointer(VrHand(i));

          m_laser[i] = false;
        }

        Logger::info(str::format("VR: Pip-Boy select: panel closed (", why, ")"));
      }

      void update(const VrPose* const aims[VrHandCount], const bool triggers[VrHandCount], bool back, VrGameStateKind state) {
        if (!m_open || m_failed)
          return;

        m_state = state;
        bool backPressed = back && !m_backWas;
        m_backWas = back;

        if (backPressed) {
          close("B");
          return;
        }

        float panelHeight = PanelWidth * float(Height) / float(Width);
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

              if (std::fabs(x) <= 0.5f * PanelWidth && std::fabs(y) <= 0.5f * panelHeight) {
                hovers[i]  = hitAt((x / PanelWidth + 0.5f) * float(Width), (0.5f - y / panelHeight) * float(Height));
                lengths[i] = t;
                onPanel[i] = true;
              }
            }
          }
        }

        for (uint32_t i = 0; i < VrHandCount; i++) {
          if (pressed[i] && onPanel[i])
            m_hand = i;
        }

        if (!onPanel[m_hand] && onPanel[1 - m_hand])
          m_hand = 1 - m_hand;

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

        if (pressed[m_hand] && m_hover >= 0)
          press(m_hover);

        if (!m_open)
          return;

        paint();

        if (m_open)
          m_panel.show(m_pose, PanelWidth);
      }

    private:

      VrPaintPanel   m_panel;
      VrPaintList    m_list;
      IVRBackend&    m_backend;
      VrGameImages&  m_images;

      VrPose      m_pose;
      bool        m_open    = false;
      bool        m_failed  = false;
      bool        m_triggerWas[VrHandCount] = { true, true };
      bool        m_backWas = true;
      bool        m_laser[VrHandCount] = { false, false };
      uint32_t    m_hand    = uint32_t(VrHand::Right);
      int32_t     m_hover   = -1;
      std::vector<std::string> m_names;
      uint32_t    m_worn    = 0;
      VrGameStateKind m_state = VrGameStateKind::Unknown;
      std::string m_drawn;

      int32_t hitAt(float x, float y) const {
        if (x >= CloseLeft && x <= CloseRight && y >= CloseTop && y <= CloseBottom)
          return CloseTarget;

        if (x >= ShutLeft && x <= ShutRight && y >= ShutTop && y <= ShutBottom)
          return ShutTarget;

        for (uint32_t i = 0; i < m_names.size(); i++) {
          float top = RowTop + float(i) * (RowHeight + RowGap);

          if (x >= RowLeft && x <= RowRight && y >= top && y <= top + RowHeight)
            return RowTargets + int32_t(i);
        }

        return -1;
      }

      void press(int32_t target) {
        if (target == CloseTarget || target == ShutTarget) {
          close(target == CloseTarget ? "the X" : "FECHAR");
          return;
        }

        uint32_t index = uint32_t(target - RowTargets);

        if (target < RowTargets || index >= m_names.size())
          return;

        std::string name = m_names[index];

        if (index == m_worn) {
          Logger::info(str::format("VR: Pip-Boy select: '", name, "' chosen: it is worn already"));
          close("the one worn chosen");
          return;
        }

        if (m_state == VrGameStateKind::PipBoy) {
          g_pendingName = name;
          g_pendingAt   = GetTickCount();
          g_pending.store(true);
          Logger::info(str::format("VR: Pip-Boy select: '", name, "' chosen with the Pip-Boy open: it closes first, then '", name, "' is put on"));
        } else {
          chooseByName(name, "chosen on the panel");
        }

        close("a Pip-Boy chosen");
      }

      void paint() {
        const VrPaintFont* font = m_images.font();
        std::string state = str::format(m_hover, "|", m_worn, "|", english() ? 1 : 0, "|", font ? 1 : 0, "|", int(m_state));

        for (const std::string& name : m_names)
          state += "|" + name;

        if (state == m_drawn)
          return;

        m_drawn = state;
        float w = float(Width), h = float(Height);
        m_list.clear();
        outline(m_list, 0.0f, 0.0f, w, h, 24.0f, 4.0f, Dim, Black);

        if (font) {
          textAt(m_list, *font, tr("TROCAR PIP-BOY", "SWITCH PIP-BOY"), 0.5f * w, 56.0f, 1.0f, 900.0f, 1, Amber);
          outline(m_list, CloseLeft, CloseTop, CloseRight, CloseBottom, 12.0f, 3.0f, m_hover == CloseTarget ? Amber : Dim, m_hover == CloseTarget ? Lit : Black);
          textAt(m_list, *font, "X", 0.5f * (CloseLeft + CloseRight), 0.5f * (CloseTop + CloseBottom), 0.9f, 50.0f, 1, Amber);
        }

        m_list.fillRect(100.0f, 108.0f, 1100.0f, 110.0f, Dim);

        if (font) {
          if (m_names.empty())
            textAt(m_list, *font, tr("NENHUM PIP-BOY NA MOCHILA", "NO PIP-BOY CARRIED"), 0.5f * w, 330.0f, 0.8f, 1000.0f, 1, Dim);

          for (uint32_t i = 0; i < m_names.size(); i++) {
            float top = RowTop + float(i) * (RowHeight + RowGap);
            bool hovered = m_hover == RowTargets + int32_t(i);
            bool worn = i == m_worn;
            outline(m_list, RowLeft, top, RowRight, top + RowHeight, 16.0f, worn ? 5.0f : 3.0f, hovered || worn ? Amber : Dim, hovered ? Lit : Black);
            std::string label = upper(codePage(m_names[i]));

            if (worn)
              label += tr("  (ATUAL)", "  (WORN)");

            textAt(m_list, *font, label, 0.5f * (RowLeft + RowRight), top + 0.5f * RowHeight, 0.85f, RowRight - RowLeft - 60.0f, 1, Amber);
          }

          bool shutHover = m_hover == ShutTarget;
          outline(m_list, ShutLeft, ShutTop, ShutRight, ShutBottom, 18.0f, 4.0f, shutHover ? Amber : Dim, shutHover ? Lit : Black);
          textAt(m_list, *font, tr("FECHAR", "CLOSE"), 0.5f * (ShutLeft + ShutRight), 0.5f * (ShutTop + ShutBottom), 0.9f, ShutRight - ShutLeft - 40.0f, 1, Amber);
          textAt(m_list, *font, tr("GATILHO: ESCOLHER     B: FECHAR", "TRIGGER: SELECT     B: CLOSE"), 0.5f * w, 860.0f, 0.6f, 1000.0f, 1, Dim);
        }

        if (!m_panel.paint(m_list)) {
          Logger::err("VR: Pip-Boy select: failed to draw the panel, closed (not opened again this session)");
          m_failed = true;
          close("failed to draw");
        }
      }

    };

    std::unique_ptr<SelectPanel> g_panel;
    std::atomic<bool>            g_open { false };
    uint32_t                     g_eat = 0;

  }


  void vrPipBoySelectRequest(const char* from) {
    g_askedFrom = from ? from : "?";
    g_asked.store(true);
  }


  bool vrPipBoySelectOpen() {
    return g_open.load();
  }


  bool vrPipBoySelectWantsClose() {
    return g_pending.load();
  }


  void vrPipBoySelectFrame(VrPainter& painter, IVRBackend& backend, VrGameImages& images, VrInputState& input,
                           VrGameStateKind state, const std::function<void()>& closeOthers) {
    if (!g_panel) {
      g_panel = std::make_unique<SelectPanel>(painter, backend, images);
      Logger::info("VR: Pip-Boy select: ready (\"[ Trocar Pip-Boy ]\" equipped from Apparel opens the panel of the Pip-Boys carried)");
    }

    // A Pip-Boy chosen with the Pip-Boy open: put on once it has closed (in game), dropped at a load or after a while
    if (g_pending.load()) {
      uint32_t waited = GetTickCount() - g_pendingAt;

      if (state == VrGameStateKind::InGame) {
        g_pending.store(false);
        Logger::info(str::format("VR: Pip-Boy select: the Pip-Boy closed ", waited, " ms after the choice"));
        chooseByName(g_pendingName, "the Pip-Boy closed");
      } else if (state == VrGameStateKind::Loading || state == VrGameStateKind::MainMenu || waited > PendingMs) {
        g_pending.store(false);
        Logger::warn(str::format("VR: Pip-Boy select: '", g_pendingName, "' not put on: ", waited > PendingMs
          ? str::format("the Pip-Boy did not close in ", PendingMs / 1000, " s (a menu over it?)") : std::string("a load or the main menu came first")));
      }
    }

    bool inGame = state == VrGameStateKind::InGame || state == VrGameStateKind::PipBoy;

    if (g_asked.exchange(false)) {
      if (!inGame || !input.isHeadTracked || !g_panel->usable()) {
        Logger::warn(str::format("VR: Pip-Boy select: asked (", g_askedFrom, ") but it cannot be shown now (in game or the Pip-Boy ", inGame ? 1 : 0,
          ", head tracked ", input.isHeadTracked ? 1 : 0, ", font and drawing ", g_panel->usable() ? 1 : 0, "): not opened"));
      } else {
        if (closeOthers)
          closeOthers();

        g_panel->open(input.headPose, g_askedFrom, state);
      }
    }

    // Not in game any more (a load, the main menu, a menu over everything): closed
    if (g_panel->isOpen() && !inGame && state != VrGameStateKind::Menu)
      g_panel->close("left the game");

    bool wasOpen = g_panel->isOpen();

    if (wasOpen) {
      const VrControllerState& left  = input.controllers[uint32_t(VrHand::Left)];
      const VrControllerState& right = input.controllers[uint32_t(VrHand::Right)];
      const VrPose* aims[VrHandCount] = { };
      bool triggers[VrHandCount] = { };
      bool back = false;

      if (input.hasActions) {
        aims[uint32_t(VrHand::Left)]      = left.isActive ? &left.aimPose : nullptr;
        aims[uint32_t(VrHand::Right)]     = right.isActive ? &right.aimPose : nullptr;
        triggers[uint32_t(VrHand::Left)]  = input.actions.isPressed(VrAction::Magazine) || input.actions.isPressed(VrAction::MenuLeftTrigger);
        triggers[uint32_t(VrHand::Right)] = input.actions.isPressed(VrAction::Attack) || input.actions.isPressed(VrAction::MenuSelect)
          || input.actions.isPressed(VrAction::MenuRightTrigger);
        back = input.actions.isPressed(VrAction::MenuBack) || input.actions.isPressed(VrAction::Jump);
      }

      g_panel->update(aims, triggers, back, state);
    }

    // While it is open every control is its own; once it closes, what was held stays away from the game until let go
    if (wasOpen || g_panel->isOpen()) {
      g_eat = input.actions.pressed;
      input.actions = VrActionState();
    } else if (g_eat) {
      g_eat &= input.actions.pressed;
      input.actions.pressed &= ~g_eat;
    }

    g_open.store(g_panel->isOpen());
  }

}
