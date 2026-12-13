// 12/11 (user: a host / session panel like MODWVR's): see vr_host_panel.h. Our own look (RobCo green terminal), the lasers as
// the rooms' screen's (vr_net_lobby_screen.cpp); the list and the actions go through our New Vegas Co-op fork's bridge
// (API 5, fnvvr21). Every step logged ("VR: Host panel: ...").
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_host_panel.h"
#include "vr_math.h"
#include "vr_net_give.h"
#include "vr_net.h"
#include "vr_nvcoop_bridge.h"
#include "vr_options_menu.h"
#include "vr_paint_panel.h"
#include "vr_voice.h"

namespace dxvk {

  namespace {

    // A terminal screen, about 16:9, in front of the head (as the rooms' screen and the chat)
    constexpr uint32_t Width      = 1600;
    constexpr uint32_t Height     = 900;
    constexpr float    PanelWidth = 1.6f;
    constexpr float    Ahead      = 1.15f;
    constexpr float    Below      = 0.08f;
    constexpr float    MaxPitch   = 1.05f;

    // A normal co-op session has at most five players. VR matches can have 16 participants,
    // including FNVVR-owned bots, so keep the complete bridge roster for the combined panel.
    constexpr uint32_t MostListed = 16;
    constexpr uint32_t MostAsked  = 16;
    constexpr uint32_t RoomMostListed = 6;
    constexpr uint32_t RefreshMs  = 500;
    constexpr uint32_t ConfirmMs  = 3000;

    // Layout (pixels)
    constexpr float    ColumnLeft[2] = { 100.0f, 830.0f };
    constexpr float    CellWidth = 670.0f, CellHeight = 112.0f, CellGap = 12.0f, CellTop = 262.0f;
    constexpr float    MatchColumnLeft[2] = { 62.0f, 818.0f };
    constexpr float    MatchCellWidth = 720.0f, MatchCellHeight = 44.0f, MatchCellGap = 4.0f, MatchCellTop = 254.0f;
    constexpr float    MatchActionWidth = 72.0f;
    constexpr float    MatchActionTop = 22.0f, MatchActionBottom = 41.0f;
    constexpr float    BottomTop = 690.0f, BottomBottom = 780.0f;
    constexpr float    CloseLeft = 1500.0f, CloseRight = 1572.0f, CloseTop = 24.0f, CloseBottom = 92.0f;

    // Hover targets
    constexpr int32_t CloseTarget = 1;
    constexpr int32_t MicTarget   = 2;
    constexpr int32_t EndTarget   = 3;
    constexpr int32_t GoTargets   = 100;
    constexpr int32_t KickTargets = 200;
    // 13/11 (user, co-op: give items): DAR ITEM per player, then the give page (vr_net_give.cpp)
    constexpr int32_t GiveTargets = 300;
    constexpr int32_t PrevTarget  = 4;
    constexpr int32_t BackTarget  = 5;
    constexpr int32_t NextTarget  = 6;
    constexpr int32_t OneTargets  = 1000;
    constexpr int32_t AllTargets  = 2000;
    constexpr float   PlayerButtonWidth = 160.0f;
    // The give page: 2 columns of 5 items
    constexpr uint32_t ItemRows = 5, ItemsPerPage = 2 * ItemRows;
    constexpr float    ItemTop = 236.0f, ItemHeight = 70.0f, ItemGap = 8.0f, ItemButton = 118.0f;
    constexpr float    PageLeft[3] = { 100.0f, 600.0f, 1100.0f }, PageWidth = 400.0f;

    // RobCo terminal green on black
    const VrColour Green = { 0.30f, 1.00f, 0.42f, 1.0f };
    const VrColour Dim   = { 0.30f, 1.00f, 0.42f, 0.55f };
    const VrColour Black = { 0.00f, 0.00f, 0.00f, 1.0f };
    const VrColour Lit   = { 0.04f, 0.20f, 0.07f, 1.0f };
    // What asks for a second press
    const VrColour Warn    = { 1.00f, 0.62f, 0.25f, 1.0f };
    const VrColour WarnLit = { 0.24f, 0.11f, 0.02f, 1.0f };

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

    // Texts in the font's code page: our own literals (UTF-8 here), upper case written out
    std::string text(const char* portuguese, const char* englishText) {
      return codePage(tr(portuguese, englishText));
    }

    std::string upper(std::string value) {
      for (char& c : value)
        if (c >= 'a' && c <= 'z')
          c = char(c - 'a' + 'A');
      return value;
    }

    // A player's name as drawn: the code page, upper case
    std::string nameOf(const VrNvcoopPanelPlayer& player) {
      std::string name = upper(codePage(player.name));
      return name.empty() ? std::string("?") : name;
    }

    const char* matchClassName(VrMatchClass value) {
      switch (value) {
        case VrMatchClass::Shotgun: return tr("ESCOPETA", "SHOTGUN");
        case VrMatchClass::Sniper:  return tr("FRANCO-ATIRADOR", "SNIPER");
        default:                    return tr("ASSALTO", "ASSAULT");
      }
    }

    const char* matchTeamName(VrMatchTeam value) {
      // 16/11 (user: "LEGION" here, "LEGIO" on the HUD): one spelling in every panel
      return value == VrMatchTeam::NCR ? "NCR" : value == VrMatchTeam::Legion ? tr("LEGIAO", "LEGION") : "-";
    }

    const char* matchArenaName(VrMatchArena value) {
      return value == VrMatchArena::UltraLuxe ? "ULTRA-LUXE" : "THE TOPS";
    }

    const char* matchModeName(VrMatchMode value) {
      return value == VrMatchMode::TeamDeathmatch ? tr("MATA-MATA EM EQUIPE", "TEAM DEATHMATCH")
        : value == VrMatchMode::FreeForAll ? tr("TODOS CONTRA TODOS", "FREE FOR ALL") : tr("PARTIDA", "MATCH");
    }

    const char* matchPhaseName(VrMatchPhase value) {
      switch (value) {
        case VrMatchPhase::Warmup:    return tr("AQUECIMENTO", "WARM-UP");
        case VrMatchPhase::Traveling: return tr("VIAJANDO", "TRAVELING");
        case VrMatchPhase::Active:    return tr("EM ANDAMENTO", "IN PROGRESS");
        case VrMatchPhase::Finished:  return tr("ENCERRADA", "FINISHED");
        default:                      return tr("AGUARDANDO", "WAITING");
      }
    }

    void outline(VrPaintList& list, float l, float t, float r, float b, float radius, float thick, const VrColour& line, const VrColour& inside) {
      list.fillRoundedRect(l, t, r, b, radius, line);
      list.fillRoundedRect(l + thick, t + thick, r - thick, b - thick, std::max(radius - thick, 0.0f), inside);
    }

    // One line of text from x (align 0), centred on x (1) or ending at x (2), its middle at cy, shrunk to fit maxWidth
    void textAt(VrPaintList& list, const VrPaintFont& font, const std::string& value, float x, float cy, float scale, float maxWidth,
                uint32_t align, const VrColour& colour) {
      float width = VrPaintList::measureText(font, value, 1.0f);

      if (width <= 0.0f)
        return;

      scale = std::min(scale, maxWidth / width);
      float capitals = font.metrics.glyph('A').ascent * scale;
      float left = align == 0 ? x : align == 1 ? x - 0.5f * width * scale : x - width * scale;
      list.drawText(font, value, left, cy + 0.5f * capitals, scale, colour);
    }

    struct Button {
      float   l, t, r, b;
      int32_t target;
    };

    // What waits for a second press
    enum class Confirm : uint32_t { None, Kick, End };

    class HostPanel {

    public:

      HostPanel(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
      : m_panel(painter, backend, VrPanelId::HostPanel), m_list(Width, Height), m_backend(backend), m_images(images) { }

      bool isOpen() const {
        return m_open;
      }

      bool usable() {
        return !m_failed && m_images.font() != nullptr;
      }

      void open(const VrPose& head, const std::string& from) {
        if (m_open)
          return;

        VrVector3 forward = vrRotate(head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
        forward.y = 0.0f;
        float length = vrLength(forward);
        forward = length > 1e-3f ? forward * (1.0f / length) : VrVector3 { 0.0f, 0.0f, -1.0f };
        VrVector3 centre = head.position + forward * Ahead - VrVector3 { 0.0f, Below, 0.0f };
        m_pose = vrComputePanelPoseTowards(head, centre, vrLength(centre - head.position), MaxPitch);
        m_pose.position = centre;
        m_open = true;
        m_triggerWas[0] = m_triggerWas[1] = true;
        m_backWas = true;
        m_hover = -1;
        m_message.clear();
        m_confirm = Confirm::None;
        m_drawn.clear();
        m_lastCount = ~0u;
        m_give = false;
        m_page = 0;
        std::string pt, en;
        int kind = 0;
        m_giveStatusSeen = vrNetGiveStatus(pt, en, kind);
        refresh(true);
        uint32_t mic = vrNvcoopGetMic();
        Logger::info(str::format("VR: Host panel: opened (", m_info.connected, " players), from ", from, ", role ", m_info.role, ", ",
          m_count, " listed, ", m_info.joining, " joining, the bridge's API 5 ", m_hasApi ? "there" : "not there (an NVCoop.dll older than fnvvr21: atualize o co-op)",
          ", mic ", m_micOn ? "on" : "off", " (co-op voice ", (mic & VrNvcoopMicCoopVoice) ? 1 : 0, ", FNVVR's only ", (mic & VrNvcoopMicFnvvrOwns) ? 1 : 0, ")"));
      }

      void close(const char* why) {
        if (!m_open)
          return;

        m_open = false;
        m_panel.hide();
        m_give = false;
        vrNetGiveWantInventory(false);

        for (uint32_t i = 0; i < VrHandCount; i++) {
          if (m_laser[i])
            m_backend.hidePointer(VrHand(i));

          m_laser[i] = false;
        }

        Logger::info(str::format("VR: Host panel: closed (", why, ")"));
      }

      // 13/11: opened by the VR menu's "Dar item": one other player, his give page at once; more, pick him (DAR ITEM)
      void startGive() {
        if (!m_open)
          return;

        const VrNvcoopPanelPlayer* only = nullptr;
        uint32_t others = 0;

        for (uint32_t i = 0; i < m_count && i < MostListed; i++) {
          if (m_players[i].flags & (VrNvcoopPanelSelf | VrNvcoopPanelJoining))
            continue;

          others++;
          only = &m_players[i];
        }

        if (others == 1 && only) {
          enterGive(*only, "the VR menu's Dar item");
        } else {
          say(others ? text(u8"ESCOLHA O JOGADOR: DAR ITEM", "PICK THE PLAYER: GIVE ITEM") : text(u8"NINGUÉM PARA RECEBER", "NO ONE TO GIVE TO"), 5000);
          Logger::info(str::format("VR: Host panel: give: ", others, " other players: picked on the list"));
        }
      }

      void update(const VrPose* const aims[VrHandCount], const bool triggers[VrHandCount], bool back) {
        if (!m_open || m_failed)
          return;

        // B closes it
        bool backPressed = back && !m_backWas;
        m_backWas = back;

        if (backPressed) {
          // On the give page: back to the players
          if (m_give) {
            leaveGive("B");
          } else {
            close("B");
            return;
          }
        }

        refresh(false);
        giveRefresh();

        if (!m_open)
          return;

        // Each laser's spot on the panel (its plane through its centre, facing the eyes)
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

        // A press on the panel takes the driving to that hand; off the panel it goes to the other one if that one is on it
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

      VrPose   m_pose;
      bool     m_open   = false;
      bool     m_failed = false;
      bool     m_triggerWas[VrHandCount] = { true, true };
      bool     m_backWas = true;
      bool     m_laser[VrHandCount]      = { false, false };
      uint32_t m_hand    = uint32_t(VrHand::Right);
      int32_t  m_hover   = -1;

      // The list, read again 2 times a second
      VrNvcoopPanelInfo   m_info = { };
      VrNvcoopPanelPlayer m_players[MostAsked] = { };
      VrMatchSnapshot     m_match = { };
      uint32_t            m_count     = 0;
      uint32_t            m_lastCount = ~0u;
      uint32_t            m_refreshAt = 0;
      bool                m_hasApi    = false;
      bool                m_hasMatch  = false;
      bool                m_micOn     = true;

      // A message of ours shown instead of the footer's hint until then
      std::string m_message;
      uint32_t    m_messageUntil = 0;

      // What waits for a second press (a kick: that player's id)
      Confirm  m_confirm      = Confirm::None;
      uint32_t m_confirmId    = 0;
      uint32_t m_confirmUntil = 0;

      std::string m_drawn;

      // 13/11: the give page (vr_net_give.cpp): to whom, our inventory, the page, the last status shown
      bool        m_give = false;
      uint32_t    m_giveTo = 0;
      std::string m_giveName;
      uint32_t    m_page = 0;
      std::vector<VrGiveItem> m_items;
      uint32_t    m_itemsSerial = 0;
      uint32_t    m_giveStatusSeen = 0;
      int         m_giveKind = 0;

      void enterGive(const VrNvcoopPanelPlayer& player, const char* from) {
        m_give = true;
        m_giveTo = player.id;
        m_giveName = nameOf(player);
        m_page = 0;
        m_confirm = Confirm::None;
        vrNetGiveWantInventory(true);
        m_itemsSerial = vrNetGiveInventory(m_items);
        Logger::info(str::format("VR: Host panel: give page for ", player.name, " (co-op ", player.id, "), from ", from));
      }

      void leaveGive(const char* why) {
        m_give = false;
        vrNetGiveWantInventory(false);
        Logger::info(str::format("VR: Host panel: give page closed (", why, ")"));
      }

      uint32_t pages() const {
        return std::max<uint32_t>(1, uint32_t((m_items.size() + ItemsPerPage - 1) / ItemsPerPage));
      }

      // The inventory read again, the give's status as a message; the player gone: back to the list
      void giveRefresh() {
        std::string pt, en;
        int kind = 0;
        uint32_t serial = vrNetGiveStatus(pt, en, kind);

        if (serial != m_giveStatusSeen) {
          m_giveStatusSeen = serial;
          m_giveKind = kind;
          say(english() ? en : pt, kind == 0 ? 10000 : 6000);
        }

        if (!m_give)
          return;

        bool there = false;

        for (uint32_t i = 0; i < m_count; i++)
          there = there || (m_players[i].id == m_giveTo && !(m_players[i].flags & VrNvcoopPanelSelf));

        if (!there) {
          leaveGive("the player left");
          say(text(u8"O JOGADOR SAIU", "THE PLAYER LEFT"), 4000);
          return;
        }

        uint32_t itemsSerial = vrNetGiveInventory(m_items);

        if (itemsSerial != m_itemsSerial) {
          m_itemsSerial = itemsSerial;
          m_page = std::min(m_page, pages() - 1);
        }
      }

      // An item's name as drawn: the game's own text (its code page already), upper case
      static std::string itemName(const VrGiveItem& item) {
        return item.name.empty() ? std::string("?") : upper(item.name);
      }

      bool isHost() const {
        return m_info.role == 1;
      }

      void say(const std::string& message, uint32_t ms) {
        m_message = message;
        m_messageUntil = GetTickCount() + ms;
      }

      bool confirmActive(Confirm kind, uint32_t id) const {
        return m_confirm == kind && m_confirmId == id && int32_t(m_confirmUntil - GetTickCount()) > 0;
      }

      const VrNvcoopPanelPlayer* hostEntry() const {
        for (uint32_t i = 0; i < m_count; i++)
          if (m_players[i].flags & VrNvcoopPanelHost)
            return &m_players[i];

        return nullptr;
      }

      int32_t matchIndexForPlayer(uint32_t playerId) const {
        if (!m_hasMatch)
          return -1;

        for (uint32_t i = 0; i < m_match.playerCount && i < VrMatchPlayerLimit; i++)
          if (m_match.players[i].id == playerId)
            return int32_t(i);

        return -1;
      }

      // 16/11 (user: the room panel listed everyone by index in two columns): a match entry's place: TDM, NCR left and
      // Legion right (each in its own order); FFA, the first eight left then the rest right
      bool matchSlot(uint32_t index, uint32_t& column, uint32_t& row) const {
        if (!m_hasMatch || index >= m_match.playerCount)
          return false;
        if (!vrMatchTeamMode(m_match.mode)) {
          column = index / 8;
          row = index % 8;
          return column < 2;
        }
        column = m_match.players[index].team == VrMatchTeam::Legion ? 1u : 0u;
        row = 0;
        for (uint32_t i = 0; i < index; i++)
          row += (m_match.players[i].team == VrMatchTeam::Legion ? 1u : 0u) == column ? 1u : 0u;
        return row < 8;
      }

      int32_t panelIndexForMatchPlayer(uint8_t playerId) const {
        for (uint32_t i = 0; i < m_count && i < MostAsked; i++)
          if (m_players[i].id == playerId && !(m_players[i].flags & VrNvcoopPanelJoining))
            return int32_t(i);

        return -1;
      }

      void refresh(bool force) {
        uint32_t now = GetTickCount();

        if (!force && int32_t(now - m_refreshAt) < 0)
          return;

        m_refreshAt = now + RefreshMs;
        m_hasApi = vrNvcoopHasPanel();
        m_count = vrNvcoopGetPanel(m_info, m_players, MostAsked);
        m_micOn = m_hasApi ? (vrNvcoopGetMic() & VrNvcoopMicOn) != 0 : !vrVoiceMuted();

        VrMatchSnapshot match = { };
        bool hasMatch = vrNetMatchSnapshot(match) && match.mode != VrMatchMode::None && match.phase != VrMatchPhase::None;
        bool matchChanged = hasMatch != m_hasMatch || (hasMatch &&
          (match.mode != m_match.mode || match.arena != m_match.arena || match.phase != m_match.phase || match.revision != m_match.revision));
        m_hasMatch = hasMatch;
        if (hasMatch)
          m_match = match;

        if (matchChanged) {
          m_drawn.clear();
          if (m_hasMatch)
            Logger::info(str::format("VR: Host panel: match roster shown (", matchModeName(m_match.mode), " / ", matchArenaName(m_match.arena),
              ", phase ", matchPhaseName(m_match.phase), ", ", uint32_t(m_match.playerCount), " participants; room ", m_info.connected,
              "/", m_info.maxPlayers, ", ", m_info.joining, " joining)"));
          else
            Logger::info("VR: Host panel: match ended; room-only roster shown");
        }

        if (m_count != m_lastCount) {
          if (!force)
            Logger::info(str::format("VR: Host panel: the list now ", m_count, " (", m_info.connected, " of ", m_info.maxPlayers, " players, ",
              m_info.joining, " joining)"));

          m_lastCount = m_count;
        }

        // The session ended while it was open (the host stopped hosting, we left, the connection dropped)
        if (!force && m_hasApi && m_info.role == 0 && m_info.frame != 0) {
          close("the session ended");
        }
      }

      // The buttons by their place: the players' (IR ATE, EXPULSAR), then the bottom row and the close button
      std::vector<Button> buttons() const {
        std::vector<Button> out;
        out.push_back({ CloseLeft, CloseTop, CloseRight, CloseBottom, CloseTarget });

        // 13/11: the give page: DAR 1 / TUDO per item (quest items none), the pages and back
        if (m_give) {
          out.push_back({ PageLeft[0], BottomTop, PageLeft[0] + PageWidth, BottomBottom, PrevTarget });
          out.push_back({ PageLeft[1], BottomTop, PageLeft[1] + PageWidth, BottomBottom, BackTarget });
          out.push_back({ PageLeft[2], BottomTop, PageLeft[2] + PageWidth, BottomBottom, NextTarget });

          for (uint32_t k = 0; k < ItemsPerPage; k++) {
            size_t index = size_t(m_page) * ItemsPerPage + k;

            if (index >= m_items.size())
              break;

            const VrGiveItem& item = m_items[index];

            if (item.quest)
              continue;

            float x = ColumnLeft[k / ItemRows], top = ItemTop + float(k % ItemRows) * (ItemHeight + ItemGap);
            float right = x + CellWidth - 12.0f, bt = top + 12.0f, bb = top + ItemHeight - 12.0f;

            if (item.count > 1) {
              out.push_back({ right - ItemButton, bt, right, bb, AllTargets + int32_t(k) });
              right -= ItemButton + 10.0f;
            }

            out.push_back({ right - ItemButton, bt, right, bb, OneTargets + int32_t(k) });
          }

          return out;
        }

        out.push_back({ ColumnLeft[0], BottomTop, ColumnLeft[0] + CellWidth, BottomBottom, MicTarget });

        if (m_hasApi && m_info.role != 0)
          out.push_back({ ColumnLeft[1], BottomTop, ColumnLeft[1] + CellWidth, BottomBottom, EndTarget });

        for (uint32_t i = 0; i < m_count && i < MostListed; i++) {
          const VrNvcoopPanelPlayer& player = m_players[i];

          if (player.flags & VrNvcoopPanelSelf)
            continue;

          float x, top, right, buttonTop, buttonBottom, width;
          if (m_hasMatch) {
            int32_t matchIndex = matchIndexForPlayer(player.id);
            uint32_t column = 0, row = 0;
            if (matchIndex < 0 || !matchSlot(uint32_t(matchIndex), column, row))
              continue;
            x = MatchColumnLeft[column];
            top = MatchCellTop + float(row) * (MatchCellHeight + MatchCellGap);
            right = x + MatchCellWidth - 8.0f;
            buttonTop = top + MatchActionTop;
            buttonBottom = top + MatchActionBottom;
            width = MatchActionWidth;
          } else {
            if (i >= RoomMostListed)
              continue;
            x = ColumnLeft[i / 3];
            top = CellTop + float(i % 3) * (CellHeight + CellGap);
            right = x + CellWidth - 22.0f;
            buttonTop = top + 56.0f;
            buttonBottom = top + 100.0f;
            width = PlayerButtonWidth;
          }

          if (player.flags & VrNvcoopPanelCanKick) {
            out.push_back({ right - width, buttonTop, right, buttonBottom, KickTargets + int32_t(i) });
            right -= width + 14.0f;
          }

          if (!(player.flags & VrNvcoopPanelJoining)) {
            out.push_back({ right - width, buttonTop, right, buttonBottom, GoTargets + int32_t(i) });
            right -= width + 14.0f;
            // 13/11: give him an item (vr_net_give.cpp)
            out.push_back({ right - width, buttonTop, right, buttonBottom, GiveTargets + int32_t(i) });
          }
        }

        return out;
      }

      int32_t hitAt(float x, float y) const {
        for (const Button& button : buttons())
          if (x >= button.l && x <= button.r && y >= button.t && y <= button.b)
            return button.target;

        return -1;
      }

      void press(int32_t target) {
        if (target == CloseTarget) {
          close("the close button");
          return;
        }

        // 13/11: the give page's buttons
        if (m_give) {
          pressGive(target);
          return;
        }

        if (target == MicTarget) {
          bool wantOn = !m_micOn;

          // The co-op's own voice chat and FNVVR's own microphone: the same state on both (the co-op cannot touch ours)
          if (m_hasApi)
            vrNvcoopSetMic(wantOn);

          vrVoiceSetMuted(!wantOn);
          m_micOn = wantOn;
          Logger::info(str::format("VR: Host panel: mic ", wantOn ? "on" : "off", " (the co-op's SetMic ", m_hasApi ? "called" : "not there", ", FNVVR's own microphone ",
            wantOn ? "open" : "muted", ")"));
          return;
        }

        if (!m_hasApi)
          return;

        if (target == EndTarget) {
          if (!confirmActive(Confirm::End, 0)) {
            m_confirm = Confirm::End;
            m_confirmId = 0;
            m_confirmUntil = GetTickCount() + ConfirmMs;
            say(isHost() ? text(u8"APERTE DE NOVO PARA ENCERRAR A SALA PARA TODOS", "PRESS AGAIN TO CLOSE THE ROOM FOR EVERYONE")
                         : text(u8"APERTE DE NOVO PARA SAIR DA SALA", "PRESS AGAIN TO LEAVE THE ROOM"), ConfirmMs);
            return;
          }

          m_confirm = Confirm::None;

          if (isHost()) {
            int result = vrNvcoopStopHosting();
            Logger::info(str::format("VR: Host panel: stop hosting (", result > 0 ? "queued" : "refused", ")"));
            close("stop hosting");
          } else {
            int result = vrNvcoopLeave();
            Logger::info(str::format("VR: Host panel: leave (", result > 0 ? "queued" : "refused", ")"));
            close("leave");
          }

          return;
        }

        // 13/11: DAR ITEM: his give page
        if (target >= GiveTargets && target < GiveTargets + int32_t(MostListed)) {
          uint32_t slot = uint32_t(target - GiveTargets);

          if (slot < m_count)
            enterGive(m_players[slot], "the panel's DAR ITEM");

          return;
        }

        bool isGo = target >= GoTargets && target < KickTargets;
        uint32_t slot = uint32_t(target - (isGo ? GoTargets : KickTargets));

        if (slot >= m_count || slot >= MostListed)
          return;

        const VrNvcoopPanelPlayer player = m_players[slot];
        std::string name = player.name;

        if (isGo) {
          if (!(player.flags & VrNvcoopPanelCanGoTo)) {
            say(text(u8"AINDA NÃO SE SABE ONDE ELE ESTÁ", "WHERE HE IS IS NOT KNOWN YET"), 4000);
            Logger::info(str::format("VR: Host panel: go to ", name, ": not known where he is yet (no CAN_GOTO)"));
            return;
          }

          int result = vrNvcoopGoTo(player.id);
          Logger::info(str::format("VR: Host panel: go to ", name, " (", result > 0 ? "queued" : "refused, see NVCoop.log", ")"));

          if (result > 0)
            close("go to");
          else
            say(text(u8"NÃO FOI POSSÍVEL IR ATÉ ELE AGORA", "CANNOT GO TO HIM NOW"), 4000);

          return;
        }

        if (!confirmActive(Confirm::Kick, player.id)) {
          m_confirm = Confirm::Kick;
          m_confirmId = player.id;
          m_confirmUntil = GetTickCount() + ConfirmMs;
          say(str::format(text(u8"APERTE DE NOVO PARA EXPULSAR ", "PRESS AGAIN TO KICK "), nameOf(player)), ConfirmMs);
          return;
        }

        m_confirm = Confirm::None;
        int result = vrNvcoopKick(player.id);
        Logger::info(str::format("VR: Host panel: kick ", name, " (", result > 0 ? "queued" : "refused, see NVCoop.log", ")"));
        say(result > 0 ? str::format(nameOf(player), text(u8" FOI EXPULSO", " WAS KICKED")) : text(u8"NÃO FOI POSSÍVEL EXPULSAR", "COULD NOT KICK"), 4000);
      }

      void pressGive(int32_t target) {
        if (target == BackTarget) {
          leaveGive("VOLTAR");
          return;
        }

        if (target == PrevTarget || target == NextTarget) {
          uint32_t count = pages();
          m_page = target == PrevTarget ? (m_page + count - 1) % count : (m_page + 1) % count;
          return;
        }

        bool all = target >= AllTargets && target < AllTargets + int32_t(ItemsPerPage);
        bool one = target >= OneTargets && target < OneTargets + int32_t(ItemsPerPage);

        if (!all && !one)
          return;

        size_t index = size_t(m_page) * ItemsPerPage + size_t(target - (all ? AllTargets : OneTargets));

        if (index >= m_items.size())
          return;

        const VrGiveItem item = m_items[index];

        if (item.quest) {
          say(text(u8"ITEM DE MISSÃO: NÃO PODE SER DADO", "QUEST ITEM: CANNOT BE GIVEN"), 4000);
          return;
        }

        int32_t count = all ? item.count : 1;

        if (!vrNetGiveStart(m_giveTo, item.form, count, "the room panel")) {
          say(text(u8"ESPERE A ENTREGA ANTERIOR TERMINAR", "WAIT FOR THE LAST GIVE TO END"), 3000);
          return;
        }

        Logger::info(str::format("VR: Host panel: give ", count, " of ", item.name, " (", std::hex, item.form, std::dec, ") to ", m_giveName));
        say(str::format(text(u8"ENVIANDO ", "SENDING "), count, " ", itemName(item), "..."), 10000);
      }

      void paintGive() {
        const VrPaintFont* font = m_images.font();
        uint32_t now = GetTickCount();
        bool messageShown = !m_message.empty() && int32_t(m_messageUntil - now) > 0;
        bool busy = vrNetGiveBusy();

        std::string state = str::format("give|", m_hover, "|", m_page, "|", m_itemsSerial, "|", m_items.size(), "|", english() ? 1 : 0, "|",
          font ? 1 : 0, "|", messageShown ? m_message : std::string(), "|", busy ? 1 : 0, "|", m_giveKind, "|", m_giveName);

        if (state == m_drawn)
          return;

        m_drawn = state;
        float w = float(Width), h = float(Height);
        m_list.clear();
        outline(m_list, 0.0f, 0.0f, w, h, 24.0f, 4.0f, Dim, Black);

        if (font) {
          textAt(m_list, *font, "ROBCO INDUSTRIES (TM) TERMLINK PROTOCOL", 0.5f * w, 50.0f, 1.0f, 1300.0f, 1, Green);
          textAt(m_list, *font, text(u8"TRANSFERÊNCIA DE ITENS", "ITEM TRANSFER"), 0.5f * w, 100.0f, 0.85f, 1300.0f, 1, Dim);
          bool closeHover = m_hover == CloseTarget;
          outline(m_list, CloseLeft, CloseTop, CloseRight, CloseBottom, 12.0f, 3.0f, closeHover ? Green : Dim, closeHover ? Lit : Black);
          textAt(m_list, *font, "X", 0.5f * (CloseLeft + CloseRight), 0.5f * (CloseTop + CloseBottom), 0.9f, 50.0f, 1, Green);
        }

        m_list.fillRect(100.0f, 140.0f, 1500.0f, 142.0f, Dim);

        if (font) {
          textAt(m_list, *font, str::format(text(u8"DAR ITEM PARA ", "GIVE ITEM TO "), m_giveName), 0.5f * w, 190.0f, 1.0f, 1100.0f, 1, Green);

          if (m_itemsSerial == 0)
            textAt(m_list, *font, text(u8"LENDO O INVENTÁRIO...", "READING THE INVENTORY..."), 0.5f * w, 400.0f, 0.9f, 1200.0f, 1, Dim);
          else if (m_items.empty())
            textAt(m_list, *font, text(u8"NADA PARA DAR", "NOTHING TO GIVE"), 0.5f * w, 400.0f, 0.9f, 1200.0f, 1, Dim);
        }

        std::vector<Button> all = buttons();

        for (uint32_t k = 0; k < ItemsPerPage; k++) {
          size_t index = size_t(m_page) * ItemsPerPage + k;

          if (index >= m_items.size())
            break;

          const VrGiveItem& item = m_items[index];
          float x = ColumnLeft[k / ItemRows], top = ItemTop + float(k % ItemRows) * (ItemHeight + ItemGap);
          outline(m_list, x, top, x + CellWidth, top + ItemHeight, 10.0f, 2.0f, item.quest ? Lit : Dim, Black);

          if (!font)
            continue;

          float textRight = x + CellWidth - 12.0f - (item.quest ? 150.0f : (item.count > 1 ? 2.0f * ItemButton + 20.0f : ItemButton + 10.0f));
          std::string label = itemName(item);

          if (item.count > 1)
            label += str::format(" (", item.count, ")");

          textAt(m_list, *font, label, x + 18.0f, top + 0.5f * ItemHeight - (item.equipped ? 9.0f : 0.0f), 0.62f, textRight - x - 30.0f, 0,
            item.quest ? Dim : Green);

          if (item.equipped)
            textAt(m_list, *font, text(u8"EM USO", "EQUIPPED"), x + 18.0f, top + ItemHeight - 14.0f, 0.42f, 200.0f, 0, Dim);

          if (item.quest)
            textAt(m_list, *font, text(u8"MISSÃO", "QUEST"), x + CellWidth - 18.0f, top + 0.5f * ItemHeight, 0.55f, 140.0f, 2, Dim);
        }

        for (const Button& button : all) {
          if (button.target == CloseTarget || !font)
            continue;

          bool hovered = m_hover == button.target;
          bool page = button.target == PrevTarget || button.target == NextTarget;
          bool enabled = !page || pages() > 1;
          const VrColour& line = hovered && enabled ? Green : Dim;
          float radius = button.target < OneTargets ? 18.0f : 10.0f;
          outline(m_list, button.l, button.t, button.r, button.b, radius, 3.0f, line, hovered && enabled ? Lit : Black);
          std::string label = button.target == PrevTarget ? text(u8"< ANTERIOR", "< PREVIOUS")
                            : button.target == NextTarget ? text(u8"PRÓXIMA >", "NEXT >")
                            : button.target == BackTarget ? text(u8"VOLTAR", "BACK")
                            : button.target >= AllTargets ? text(u8"TUDO", "ALL")
                            : text(u8"DAR 1", "GIVE 1");
          float scale = button.target < OneTargets ? 0.9f : 0.6f;
          textAt(m_list, *font, label, 0.5f * (button.l + button.r), 0.5f * (button.t + button.b), scale, button.r - button.l - 20.0f, 1,
            enabled && !(busy && button.target >= OneTargets) ? Green : Dim);
        }

        if (font) {
          if (messageShown)
            textAt(m_list, *font, m_message, 0.5f * w, 654.0f, 0.75f, 1300.0f, 1, m_giveKind == 2 ? Warn : Green);
          else if (pages() > 1)
            textAt(m_list, *font, str::format(text(u8"PÁGINA ", "PAGE "), m_page + 1, text(u8" DE ", " OF "), pages()), 0.5f * w, 654.0f, 0.6f, 600.0f, 1, Dim);

          textAt(m_list, *font, text(u8"OU SOLTE O ITEM NA MÃO DELE (25 CM)  ·  B: VOLTAR", "OR LET GO OF THE ITEM AT HIS HAND (25 CM)  ·  B: BACK"),
            1500.0f, 850.0f, 0.6f, 1300.0f, 2, Dim);
        }

        if (!m_panel.paint(m_list)) {
          Logger::err("VR: Host panel: failed to draw it, closed");
          m_failed = true;
          close("failed to draw");
        }
      }

      void paint() {
        if (m_give) {
          paintGive();
          return;
        }

        const VrPaintFont* font = m_images.font();
        uint32_t now = GetTickCount();
        bool messageShown = !m_message.empty() && int32_t(m_messageUntil - now) > 0;
        bool kickWaits = m_confirm == Confirm::Kick && int32_t(m_confirmUntil - now) > 0;
        bool endWaits  = m_confirm == Confirm::End && int32_t(m_confirmUntil - now) > 0;

        // Drawn again only when something shown changed
        std::string state = str::format(m_hover, "|", m_hasApi ? 1 : 0, "|", m_info.role, "|", m_info.connected, "|", m_info.joining, "|",
          m_info.maxPlayers, "|", m_micOn ? 1 : 0, "|", m_hasMatch ? 1 : 0, "|", english() ? 1 : 0, "|", font ? 1 : 0, "|", messageShown ? m_message : std::string(), "|",
          kickWaits ? m_confirmId + 1 : 0, "|", endWaits ? 1 : 0);

        for (uint32_t i = 0; i < m_count && i < MostListed; i++)
          state += str::format("|", m_players[i].id, "/", m_players[i].flags, "/", m_players[i].pingMs, "/", m_players[i].name);

        if (m_hasMatch) {
          state += str::format("|match|", m_match.revision, "|", int(m_match.mode), "|", int(m_match.arena), "|", int(m_match.phase), "|",
            m_match.playerCount, "|", m_match.secondsLeft, "|", m_match.ncrScore, "|", m_match.legionScore);
          for (uint32_t i = 0; i < m_match.playerCount && i < VrMatchPlayerLimit; i++) {
            const VrMatchPlayer& player = m_match.players[i];
            state += str::format("|p|", player.id, "/", int(player.playerClass), "/", int(player.team), "/", player.kills, "/", player.deaths,
              "/", player.bot ? 1 : 0, "/", player.connected ? 1 : 0);
          }
        }

        if (state == m_drawn)
          return;

        m_drawn = state;
        float w = float(Width), h = float(Height);
        m_list.clear();
        outline(m_list, 0.0f, 0.0f, w, h, 24.0f, 4.0f, Dim, Black);

        if (font) {
          textAt(m_list, *font, "ROBCO INDUSTRIES (TM) TERMLINK PROTOCOL", 0.5f * w, 50.0f, 1.0f, 1300.0f, 1, Green);
          textAt(m_list, *font, "VAULT-TEC MULTIPLAYER", 0.5f * w, 100.0f, 0.85f, 1300.0f, 1, Dim);

          // The close button
          bool closeHover = m_hover == CloseTarget;
          outline(m_list, CloseLeft, CloseTop, CloseRight, CloseBottom, 12.0f, 3.0f, closeHover ? Green : Dim, closeHover ? Lit : Black);
          textAt(m_list, *font, "X", 0.5f * (CloseLeft + CloseRight), 0.5f * (CloseTop + CloseBottom), 0.9f, 50.0f, 1, Green);
        }

        m_list.fillRect(100.0f, 140.0f, 1500.0f, 142.0f, Dim);

        if (font) {
          // The status line
          std::string status;

          if (!m_hasApi) {
            status = text(u8"ATUALIZE O CO-OP", "UPDATE THE CO-OP");
          } else if (m_info.role == 1) {
            status = str::format(text(u8"HOSPEDANDO - ", "HOSTING - "), m_info.connected, text(u8" DE ", " OF "), m_info.maxPlayers,
              text(u8" JOGADORES", " PLAYERS"));

            if (m_info.joining)
              status += str::format("  (+", m_info.joining, text(u8" ENTRANDO)", " JOINING)"));
          } else if (m_info.role == 2) {
            const VrNvcoopPanelPlayer* host = hostEntry();
            status = str::format(text(u8"NA SALA DE ", "IN "), host ? nameOf(*host) : std::string("?"), text(u8" - ", "'S ROOM - "),
              m_info.connected, text(u8" DE ", " OF "), m_info.maxPlayers);
          } else {
            status = text(u8"SEM SALA", "NO ROOM");
          }

          textAt(m_list, *font, status, 0.5f * w, 190.0f, 1.0f, 1300.0f, 1, Green);

          if (m_hasMatch) {
            uint32_t matchBots = 0;
            for (uint32_t i = 0; i < m_match.playerCount && i < VrMatchPlayerLimit; i++)
              matchBots += m_match.players[i].bot ? 1u : 0u;
            std::string matchLine = str::format(matchModeName(m_match.mode), " - ", matchArenaName(m_match.arena), " - ", matchPhaseName(m_match.phase),
              " - ", uint32_t(m_match.playerCount), "/16 ", text(u8"PARTICIPANTES", "PLAYERS"), " (", uint32_t(m_match.playerCount) - matchBots,
              text(u8" HUMANOS + ", " HUMANS + "), matchBots, " ", text(u8"BOTS", "BOTS"), ")");
            if (m_match.phase == VrMatchPhase::Active) {
              matchLine += str::format(" - ", m_match.secondsLeft / 60, ":", (m_match.secondsLeft % 60 < 10 ? "0" : ""), m_match.secondsLeft % 60);
              if (vrMatchTeamMode(m_match.mode))
                matchLine += str::format(" - NCR ", m_match.ncrScore, " / ", matchTeamName(VrMatchTeam::Legion), " ", m_match.legionScore);
            }
            textAt(m_list, *font, matchLine, 0.5f * w, 218.0f, 0.66f, 1420.0f, 1, Green);
            if (vrMatchTeamMode(m_match.mode)) {
              // 16/11: each team's column with its total
              textAt(m_list, *font, str::format("NCR  -  ", m_match.ncrScore, text(u8" ABATES", " KILLS")),
                MatchColumnLeft[0] + 10.0f, 240.0f, 0.55f, 700.0f, 0, Green);
              textAt(m_list, *font, str::format(matchTeamName(VrMatchTeam::Legion), "  -  ", m_match.legionScore, text(u8" ABATES", " KILLS")),
                MatchColumnLeft[1] + 10.0f, 240.0f, 0.55f, 700.0f, 0, Green);
            } else {
              textAt(m_list, *font, text(u8"JOGADOR / CLASSE / E-M / PING", "PLAYER / CLASS / K-D / PING"),
                MatchColumnLeft[0] + 10.0f, 240.0f, 0.45f, 560.0f, 0, Dim);
              textAt(m_list, *font, text(u8"JOGADOR / CLASSE / E-M / PING", "PLAYER / CLASS / K-D / PING"),
                MatchColumnLeft[1] + 10.0f, 240.0f, 0.45f, 560.0f, 0, Dim);
            }
          }

          if (!m_hasApi) {
            m_list.drawTextBlock(*font, text(u8"ESTE PAINEL PRECISA DO NEW VEGAS CO-OP DO MCASSADOR VR MAIS NOVO (API 5). O MICROFONE AINDA FUNCIONA.",
              "THIS PANEL NEEDS THE NEWEST NEW VEGAS CO-OP FROM MCASSADOR VR (API 5). THE MICROPHONE STILL WORKS."), 0.5f * w, 380.0f, 1200.0f, 0.8f, 0.6f, 2, Dim);
          } else if (!m_hasMatch) {
            textAt(m_list, *font, text(u8"NOME", "NAME"), ColumnLeft[0] + 22.0f, 232.0f, 0.55f, 300.0f, 0, Dim);
            textAt(m_list, *font, "PING", ColumnLeft[0] + CellWidth - 22.0f, 232.0f, 0.55f, 200.0f, 2, Dim);

            if (m_count > 3) {
              textAt(m_list, *font, text(u8"NOME", "NAME"), ColumnLeft[1] + 22.0f, 232.0f, 0.55f, 300.0f, 0, Dim);
              textAt(m_list, *font, "PING", ColumnLeft[1] + CellWidth - 22.0f, 232.0f, 0.55f, 200.0f, 2, Dim);
            }
          }
        }

        // During a VR match, merge the FNVVR roster (bots/classes/team/K-D) with NVCoop's room
        // snapshot (human names/ping/host flags). The bottom host controls stay the same.
        if (m_hasMatch) {
          for (uint32_t i = 0; i < m_match.playerCount && i < VrMatchPlayerLimit; i++) {
            const VrMatchPlayer& matchPlayer = m_match.players[i];
            int32_t panelIndex = matchPlayer.bot ? -1 : panelIndexForMatchPlayer(matchPlayer.id);
            const VrNvcoopPanelPlayer* panelPlayer = panelIndex >= 0 ? &m_players[panelIndex] : nullptr;
            bool self = panelPlayer && (panelPlayer->flags & VrNvcoopPanelSelf);
            uint32_t column = 0, row = 0;
            if (!matchSlot(i, column, row))
              continue;
            float x = MatchColumnLeft[column], top = MatchCellTop + float(row) * (MatchCellHeight + MatchCellGap);
            outline(m_list, x, top, x + MatchCellWidth, top + MatchCellHeight, 9.0f, self ? 2.5f : 1.5f,
              self ? Green : Dim, Black);

            if (!font)
              continue;

            std::string name = matchPlayer.bot ? str::format("BOT ", uint32_t(matchPlayer.id - VrMatchBotIdFirst + 1))
              : self ? text(u8"VOCÊ", "YOU")
              : panelPlayer ? nameOf(*panelPlayer) : str::format(text(u8"JOGADOR ", "PLAYER "), uint32_t(matchPlayer.id));
            if (panelPlayer && (panelPlayer->flags & VrNvcoopPanelHost))
              name += str::format(" (", text(u8"ANFITRIÃO", "HOST"), ")");

            std::string details;
            details += str::format(matchClassName(matchPlayer.playerClass), " / ", matchPlayer.kills, "-", matchPlayer.deaths);
            if (panelPlayer && (panelPlayer->flags & VrNvcoopPanelDowned))
              details += str::format(" / ", text(u8"CAÍDO", "DOWN"));
            if (!matchPlayer.bot) {
              std::string ping = panelPlayer && panelPlayer->pingMs && !self ? str::format(panelPlayer->pingMs, " MS") : "--";
              details += str::format(" / ", ping);
            } else {
              details += str::format(" / ", text(u8"BOT", "BOT"));
            }
            if (!matchPlayer.connected && !matchPlayer.bot)
              details += str::format(" / ", text(u8"DESCONECTADO", "DISCONNECTED"));

            textAt(m_list, *font, name, x + 10.0f, top + 12.0f, 0.58f, 420.0f, 0, Green);
            textAt(m_list, *font, details, x + 10.0f, top + 32.0f, 0.43f, 430.0f, 0,
              matchPlayer.connected || matchPlayer.bot ? Dim : Warn);

            if (panelIndex >= 0) {
              for (const Button& button : buttons()) {
                if (button.target != KickTargets + panelIndex && button.target != GoTargets + panelIndex && button.target != GiveTargets + panelIndex)
                  continue;
                bool kick = button.target == KickTargets + panelIndex;
                bool give = button.target == GiveTargets + panelIndex;
                bool hovered = m_hover == button.target;
                bool waiting = kick && kickWaits && m_confirmId == panelPlayer->id;
                bool enabled = kick || give || (panelPlayer->flags & VrNvcoopPanelCanGoTo);
                const VrColour& line = waiting ? Warn : hovered ? Green : Dim;
                outline(m_list, button.l, button.t, button.r, button.b, 5.0f, 1.5f, line, waiting ? WarnLit : hovered ? Lit : Black);
                textAt(m_list, *font, waiting ? text(u8"CONFIRMAR", "CONFIRM") : kick ? text(u8"EXPULSAR", "KICK")
                  : give ? text(u8"DAR", "GIVE") : text(u8"IR ATÉ", "GO TO"),
                  0.5f * (button.l + button.r), 0.5f * (button.t + button.b), 0.37f, button.r - button.l - 6.0f, 1,
                  waiting ? Warn : enabled ? Green : Dim);
              }
            }
          }
        } else for (uint32_t i = 0; m_hasApi && i < m_count && i < RoomMostListed; i++) {
          const VrNvcoopPanelPlayer& player = m_players[i];
          bool self = (player.flags & VrNvcoopPanelSelf) != 0;
          float x = ColumnLeft[i / 3], top = CellTop + float(i % 3) * (CellHeight + CellGap);
          outline(m_list, x, top, x + CellWidth, top + CellHeight, 12.0f, self ? 3.0f : 2.0f, self ? Green : Dim, Black);

          if (!font)
            continue;

          // Line 1: the name and the ping ("--" when not known: a guest does not know the other guests' ping)
          std::string ping = player.pingMs && !self ? str::format(player.pingMs, " MS") : std::string("--");
          textAt(m_list, *font, nameOf(player), x + 22.0f, top + 30.0f, 0.85f, 430.0f, 0, Green);
          textAt(m_list, *font, ping, x + CellWidth - 22.0f, top + 30.0f, 0.8f, 180.0f, 2, Dim);

          // Line 2: what he is, then the buttons
          std::string badges;
          auto badge = [&] (const std::string& value) { badges += (badges.empty() ? "" : "  -  ") + value; };

          if (player.flags & VrNvcoopPanelHost)
            badge(text(u8"ANFITRIÃO", "HOST"));

          if (player.flags & VrNvcoopPanelDowned)
            badge(text(u8"CAÍDO", "DOWN"));

          if (player.flags & VrNvcoopPanelJoining)
            badge(text(u8"ENTRANDO...", "JOINING..."));

          if (self) {
            textAt(m_list, *font, text(u8"VOCÊ", "YOU"), x + CellWidth - 22.0f, top + 78.0f, 0.85f, 200.0f, 2, Green);

            if (!badges.empty())
              textAt(m_list, *font, badges, x + 22.0f, top + 78.0f, 0.6f, 330.0f, 0, Dim);

            continue;
          }

          std::vector<Button> mine;
          float firstButton = x + CellWidth - 22.0f;

          for (const Button& button : buttons()) {
            if (button.target == KickTargets + int32_t(i) || button.target == GoTargets + int32_t(i) || button.target == GiveTargets + int32_t(i)) {
              mine.push_back(button);
              firstButton = std::min(firstButton, button.l);
            }
          }

          if (!badges.empty())
            textAt(m_list, *font, badges, x + 22.0f, top + 78.0f, 0.6f, std::max(firstButton - x - 34.0f, 40.0f), 0, Dim);

          for (const Button& button : mine) {
            bool kick = button.target == KickTargets + int32_t(i), give = button.target == GiveTargets + int32_t(i);
            bool hovered = m_hover == button.target;
            bool waiting = kick && kickWaits && m_confirmId == player.id;
            bool enabled = kick || give || (player.flags & VrNvcoopPanelCanGoTo);
            const VrColour& line = waiting ? Warn : hovered ? Green : Dim;
            outline(m_list, button.l, button.t, button.r, button.b, 10.0f, 3.0f, line, waiting ? WarnLit : hovered ? Lit : Black);
            textAt(m_list, *font, waiting ? text(u8"CONFIRMAR?", "CONFIRM?") : kick ? text(u8"EXPULSAR", "KICK")
              : give ? text(u8"DAR ITEM", "GIVE ITEM") : text(u8"IR ATÉ", "GO TO"),
              0.5f * (button.l + button.r), 0.5f * (button.t + button.b), 0.7f, button.r - button.l - 24.0f, 1,
              waiting ? Warn : enabled ? Green : Dim);
          }
        }

        // The message (a second press waited for, what was done)
        if (font && messageShown)
          textAt(m_list, *font, m_message, 0.5f * w, 654.0f, 0.75f, 1300.0f, 1, (kickWaits || endWaits) ? Warn : Green);

        if (font) {
          // The bottom row: MIC and the end of the session
          bool micHover = m_hover == MicTarget;
          outline(m_list, ColumnLeft[0], BottomTop, ColumnLeft[0] + CellWidth, BottomBottom, 18.0f, 4.0f, micHover ? Green : Dim, micHover ? Lit : Black);
          textAt(m_list, *font, m_micOn ? text(u8"MIC: LIGADO", "MIC: ON") : text(u8"MIC: DESLIGADO", "MIC: OFF"),
            ColumnLeft[0] + 0.5f * CellWidth, 0.5f * (BottomTop + BottomBottom), 1.0f, CellWidth - 40.0f, 1, m_micOn ? Green : Dim);

          if (m_hasApi && m_info.role != 0) {
            bool endHover = m_hover == EndTarget;
            outline(m_list, ColumnLeft[1], BottomTop, ColumnLeft[1] + CellWidth, BottomBottom, 18.0f, 4.0f, endWaits ? Warn : endHover ? Green : Dim,
              endWaits ? WarnLit : endHover ? Lit : Black);
            textAt(m_list, *font, endWaits ? text(u8"CONFIRMAR?", "CONFIRM?")
              : isHost() ? text(u8"ENCERRAR SALA", "CLOSE ROOM") : text(u8"SAIR DA SALA", "LEAVE ROOM"),
              ColumnLeft[1] + 0.5f * CellWidth, 0.5f * (BottomTop + BottomBottom), 1.0f, CellWidth - 40.0f, 1, endWaits ? Warn : Green);
          }

          textAt(m_list, *font, text(u8"GATILHO: SELECIONAR  ·  B: FECHAR", "TRIGGER: SELECT  ·  B: CLOSE"), 1500.0f, 850.0f, 0.6f, 900.0f, 2, Dim);
        }

        if (!m_panel.paint(m_list)) {
          Logger::err("VR: Host panel: failed to draw it, closed");
          m_failed = true;
          close("failed to draw");
        }
      }

    };

    std::unique_ptr<HostPanel> g_panel;
    std::atomic<bool>          g_asked { false };
    std::atomic<bool>          g_askedGive { false };   // 13/11: opened on the give page (VR menu "Dar item")
    std::string                g_askedFrom;   // written before g_asked is set, read after it is taken (one frame thread)
    std::atomic<bool>          g_open  { false };
    uint32_t                   g_eat   = 0;

  }


  void vrHostPanelRequestGive(const char* from) {
    g_askedGive.store(true);
    vrHostPanelRequest(from);
  }


  void vrHostPanelRequest(const char* from) {
    g_askedFrom = from ? from : "?";
    g_asked.store(true);
    Logger::info(str::format("VR: Host panel: asked to open (", g_askedFrom, ")"));
  }


  bool vrHostPanelOpen() {
    return g_open.load();
  }


  bool vrHostPanelAvailable() {
    return vrNvcoopInSession();
  }


  void vrHostPanelFrame(VrPainter& painter, IVRBackend& backend, VrGameImages& images, VrInputState& input,
                        VrGameStateKind state, const std::function<void()>& closeOthers) {
    if (!g_panel) {
      g_panel = std::make_unique<HostPanel>(painter, backend, images);
      Logger::info("VR: Host panel: ready (the VR menu's Online tab opens it, \"Painel da sala\", while in a co-op session)");
    }

    bool inGame = state != VrGameStateKind::MainMenu && state != VrGameStateKind::Loading && state != VrGameStateKind::Unknown;

    if (g_asked.exchange(false)) {
      if (!input.isHeadTracked || !g_panel->usable() || !inGame || !vrNvcoopInSession()) {
        g_askedGive.store(false);
        Logger::warn(str::format("VR: Host panel: asked (", g_askedFrom, ") but it cannot be shown now (head tracked ", input.isHeadTracked ? 1 : 0,
          ", font and drawing ", g_panel->usable() ? 1 : 0, ", in game ", inGame ? 1 : 0, ", in a co-op session ", vrNvcoopInSession() ? 1 : 0, "): not opened"));
      } else {
        if (closeOthers)
          closeOthers();

        g_panel->open(input.headPose, g_askedFrom);

        if (g_askedGive.exchange(false))
          g_panel->startGive();
      }
    }

    // Loading a save or the main menu: closed
    if (g_panel->isOpen() && !inGame)
      g_panel->close("not in game any more");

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

      g_panel->update(aims, triggers, back);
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
