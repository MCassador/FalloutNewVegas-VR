#include <algorithm>
#include <cmath>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_net_lobby_screen.h"
#include "vr_nvcoop_bridge.h"
#include "vr_math.h"
#include "vr_options_menu.h"

namespace dxvk {

  namespace {

    // A terminal screen, about 16:9, big in front of the head
    constexpr uint32_t Width  = 1600;
    constexpr uint32_t Height = 900;
    constexpr float    PanelWidth = 1.75f;
    constexpr float    Ahead      = 1.25f;
    constexpr float    Below      = 0.05f;
    constexpr float    MaxPitch   = 1.05f;

    // The layout (pixels)
    constexpr float    Left = 120.0f, Right = 1480.0f;
    constexpr float    ListTop = 235.0f, RowHeight = 62.0f;
    constexpr uint32_t MostRows = 6;
    constexpr float    ButtonTop = 665.0f, ButtonBottom = 760.0f;
    constexpr float    HostLeft = 120.0f, HostRight = 545.0f;
    constexpr float    ModeLeft = 585.0f, ModeRight = 1015.0f;
    constexpr float    OtherLeft = 1055.0f, OtherRight = 1480.0f;
    constexpr float    CloseLeft = 1500.0f, CloseRight = 1572.0f, CloseTop = 24.0f, CloseBottom = 92.0f;

    // Hover targets: the buttons, then the rooms' rows from RowTargets
    constexpr int32_t HostTarget  = 10;
    constexpr int32_t OtherTarget = 11;
    constexpr int32_t CloseTarget = 12;
    // 15/11 (PvP stage 1): the middle button opens the PvP screen (its own rooms and matches; none here)
    constexpr int32_t PvpTarget   = 13;
    constexpr int32_t RowTargets  = 100;

    // The Pip-Boy's amber on black
    const VrColour Amber   = { 1.0f, 0.714f, 0.259f, 1.0f };
    const VrColour Dim     = { 1.0f, 0.714f, 0.259f, 0.55f };
    const VrColour Black   = { 0.0f, 0.0f, 0.0f, 1.0f };
    // Black lit by the amber (opaque: the outlines are a filled shape and a black one inside it)
    const VrColour Lit     = { 0.20f, 0.143f, 0.052f, 1.0f };

    bool english() {
      return vrOptionsMenuEnglish();
    }

    const char* tr(const char* portuguese, const char* englishText) {
      return english() ? englishText : portuguese;
    }

    std::string upper(std::string text) {
      for (char& c : text)
        if (c >= 'a' && c <= 'z')
          c = char(c - 'a' + 'A');
      return text;
    }

    std::string roomAddress(const VrNetRoom& room) {
      if (room.server)
        return "servidor";

      return room.port != 27960 ? room.address + ":" + std::to_string(room.port) : room.address;
    }

    // 11/11 (user: "take that IP stuff out"): what is shown for a room instead of its address: how it is reached
    std::string roomKind(const VrNetRoom& room) {
      if (room.server)
        return room.players ? str::format(tr("INTERNET - ", "INTERNET - "), room.players, room.players == 1 ? tr(" JOGADOR", " PLAYER") : tr(" JOGADORES", " PLAYERS"))
                            : std::string("INTERNET");

      uint32_t a = room.ip & 0xFFu, b = (room.ip >> 8) & 0xFFu;   // network order: the first octet lowest

      if (a == 10 || a == 127 || (a == 192 && b == 168) || (a == 172 && b >= 16 && b <= 31) || (a == 169 && b == 254))
        return tr("REDE LOCAL", "LOCAL NETWORK");

      if (a == 26 || a == 25)
        return "RADMIN";

      return room.ip ? std::string(tr("INTERNET (DIRETO)", "INTERNET (DIRECT)")) : std::string("INTERNET");
    }

    void outline(VrPaintList& list, float l, float t, float r, float b, float radius, float thick, const VrColour& line, const VrColour& inside) {
      list.fillRoundedRect(l, t, r, b, radius, line);
      list.fillRoundedRect(l + thick, t + thick, r - thick, b - thick, std::max(radius - thick, 0.0f), inside);
    }

    // One line of text from x (align 0), centred on x (1) or ending at x (2), its middle at cy, shrunk to fit maxWidth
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

  }


  VrNetLobbyScreen::VrNetLobbyScreen(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
  : m_panel(painter, backend, VrPanelId::LobbyScreen),
    m_list(Width, Height),
    m_backend(backend),
    m_images(images) { }


  bool VrNetLobbyScreen::usable() {
    return !m_failed && m_images.font() != nullptr;
  }


  void VrNetLobbyScreen::open(const VrPose& head, const std::string& from) {
    if (m_open)
      return;

    // In front of the head, level, facing it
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
    m_drawn.clear();

    // A fresh look for rooms each time it opens
    vrNetLobbyStart();
    vrNetLobbySearch();
    refresh(true);
    Logger::info(str::format("VR: Net: Lobby screen: opened (from ", from, "), ", m_rooms.size(), " rooms known, my address '", m_myAddress,
      "', hosting ", m_hosting ? 1 : 0, ", a new look for rooms asked"));
  }


  void VrNetLobbyScreen::close(const char* why) {
    if (!m_open)
      return;

    m_open = false;
    m_panel.hide();

    for (uint32_t i = 0; i < VrHandCount; i++) {
      if (m_laser[i])
        m_backend.hidePointer(VrHand(i));

      m_laser[i] = false;
    }

    Logger::info(str::format("VR: Net: Lobby screen: closed (", why, ")"));
  }


  void VrNetLobbyScreen::refresh(bool force) {
    uint32_t now = GetTickCount();

    if (!force && int32_t(now - m_refreshAt) < 0)
      return;

    m_refreshAt = now + 1000;
    size_t before = m_rooms.size();
    m_rooms = vrNetLobbyRooms();

    if (m_rooms.size() > MostRows)
      m_rooms.resize(MostRows);

    m_myAddress = vrNetPublicAddress();
    m_hosting   = vrNetLobbyIsHosting();
    bool searching = vrNetLobbySearching();
    std::string why, address;
    bool joining = vrNetLobbyJoinUnderWay(why, address);

    if (searching != m_searching && !force)
      Logger::info(str::format("VR: Net: Lobby screen: ", searching ? "looking for rooms" : "the look for rooms ended", " (", m_rooms.size(), " rooms listed)"));

    if (joining != m_joining && !force)
      Logger::info(str::format("VR: Net: Lobby screen: ", joining ? "a join under way (" + why + ")" : std::string("no join under way any more")));

    if (m_rooms.size() != before && !force)
      Logger::info(str::format("VR: Net: Lobby screen: the list now ", m_rooms.size(), " rooms"));

    m_searching = searching;
    m_joining   = joining;
    m_joinWhy   = joining ? address : std::string();

    // The room picked gone from the list: nothing picked
    if (!m_picked.empty() && !pickedRoom()) {
      Logger::info(str::format("VR: Net: Lobby screen: the room picked (", m_picked, ") is no longer listed"));
      m_picked.clear();
    }
  }


  const VrNetRoom* VrNetLobbyScreen::pickedRoom() const {
    for (const VrNetRoom& room : m_rooms)
      if (roomAddress(room) == m_picked)
        return &room;

    return nullptr;
  }


  void VrNetLobbyScreen::say(const std::string& message, uint32_t ms) {
    m_message = message;
    m_messageUntil = GetTickCount() + ms;
  }


  std::string VrNetLobbyScreen::status() const {
    if (!m_message.empty() && int32_t(m_messageUntil - GetTickCount()) > 0)
      return m_message;

    if (m_joining)
      return str::format(tr("ENTRANDO EM ", "JOINING "), m_joinWhy.empty() ? std::string("...") : m_joinWhy + "...");

    if (m_searching)
      return tr("PROCURANDO SALAS...", "LOOKING FOR ROOMS...");

    if (m_hosting)
      return tr("VOCE ESTA HOSPEDANDO: SUA SALA APARECE PARA OS OUTROS", "YOU ARE HOSTING: YOUR ROOM SHOWS UP FOR THE OTHERS");

    if (m_rooms.empty())
      return tr("NENHUMA SALA ACHADA", "NO ROOMS FOUND");

    return m_picked.empty()
      ? str::format(m_rooms.size(), tr(" SALA(S) ACHADA(S) - ESCOLHA UMA", " ROOM(S) FOUND - PICK ONE"))
      : str::format(tr("SALA ESCOLHIDA: ", "ROOM PICKED: "), m_picked);
  }


  int32_t VrNetLobbyScreen::hitAt(float x, float y) const {
    if (x >= CloseLeft && x <= CloseRight && y >= CloseTop && y <= CloseBottom)
      return CloseTarget;

    if (y >= ButtonTop && y <= ButtonBottom) {
      if (x >= HostLeft && x <= HostRight)
        return HostTarget;
      if (x >= ModeLeft && x <= ModeRight && vrNetMatchEnabled())
        return PvpTarget;
      if (x >= OtherLeft && x <= OtherRight)
        return OtherTarget;
    }

    if (x >= Left && x <= Right && y >= ListTop && y < ListTop + RowHeight * float(MostRows)) {
      int32_t row = int32_t((y - ListTop) / RowHeight);

      if (row >= 0 && row < int32_t(m_rooms.size()))
        return RowTargets + row;
    }

    return -1;
  }


  void VrNetLobbyScreen::press(int32_t target) {
    if (target == CloseTarget) {
      Logger::info("VR: Net: Lobby screen: the close button pressed");
      close("the close button");
      return;
    }

    if (target >= RowTargets) {
      uint32_t row = uint32_t(target - RowTargets);

      if (row >= m_rooms.size())
        return;

      std::string address = roomAddress(m_rooms[row]);

      // The one picked pressed again: nothing picked (the right button looks for rooms again)
      if (address == m_picked) {
        m_picked.clear();
        Logger::info(str::format("VR: Net: Lobby screen: room '", m_rooms[row].name, "' at ", address, " no longer picked"));
      } else {
        m_picked = address;
        Logger::info(str::format("VR: Net: Lobby screen: room '", m_rooms[row].name, "' at ", address, " picked"));
      }

      m_message.clear();
      return;
    }

    if (target == HostTarget) {
      Logger::info(str::format("VR: Net: Lobby screen: HOSPEDAR pressed (at the main menu ", m_atMainMenu ? 1 : 0, ", hosting ", m_hosting ? 1 : 0, ")"));

      if (!m_atMainMenu) {
        say(tr("PARA HOSPEDAR, VOLTE AO MENU PRINCIPAL", "TO HOST, GO BACK TO THE MAIN MENU"), 6000);
        return;
      }

      // 15/11 (PvP stage 1): co-op is never a match: the larger VR match capacity is never asked from here
      vrNvcoopSetMatchCapacity(false);

      if (vrNetLobbyHost()) {
        close("Host Co-op run");
        return;
      }

      say(tr("HOST CO-OP DO NEW VEGAS CO-OP NAO ACHADO NO MENU", "NEW VEGAS CO-OP'S HOST CO-OP NOT FOUND ON THE MENU"), 8000);
      return;
    }

    if (target == PvpTarget) {
      Logger::info("VR: Net: Lobby screen: PVP pressed: the PvP screen instead");
      close("the PvP screen asked");
      vrNetPvpScreenRequest("the rooms screen's PVP button");
      return;
    }

    if (target == OtherTarget) {
      const VrNetRoom* room = pickedRoom();

      // 11/11 (user: "if my host by IP fails, can we still play over the VPN or Steam?"; Join Co-op is off the main menu):
      // no room picked: New Vegas Co-op's own Join Co-op (a Steam friend's game, by IP (Radmin's 26.x), the last IP)
      if (!room) {
        Logger::info(str::format("VR: Net: Lobby screen: ENTRAR POR STEAM / IP pressed (at the main menu ", m_atMainMenu ? 1 : 0, ")"));

        if (!m_atMainMenu) {
          say(tr("ENTRAR SO NO MENU PRINCIPAL", "JOIN ONLY AT THE MAIN MENU"), 6000);
          return;
        }

        if (vrNetLobbyJoinDialog()) {
          close("Join Co-op run (Steam / IP)");
          return;
        }

        say(tr("JOIN CO-OP DO NEW VEGAS CO-OP NAO ACHADO", "NEW VEGAS CO-OP'S JOIN CO-OP NOT FOUND"), 8000);
        return;
      }

      VrNetRoom chosen = *room;
      Logger::info(str::format("VR: Net: Lobby screen: ENTRAR pressed for '", chosen.name, "' at ", roomAddress(chosen), " (at the main menu ", m_atMainMenu ? 1 : 0, ")"));

      if (!m_atMainMenu && chosen.server) {
        say(tr("ENTRAR NUMA SALA DO SERVIDOR SO NO MENU PRINCIPAL", "JOIN A SERVER ROOM ONLY AT THE MAIN MENU"), 8000);
        return;
      }

      if (!m_atMainMenu) {
        vrNetCoopJoinSet(roomAddress(chosen));
        say(tr("SALA GRAVADA: ENTRE PELO MENU PRINCIPAL", "ROOM SET: JOIN FROM THE MAIN MENU"), 8000);
        Logger::info("VR: Net: Lobby screen: not at the main menu: JoinAddress set, Join Co-op not run");
        return;
      }

      std::string why;
      vrNvcoopSetMatchCapacity(false);
      int result = vrNetLobbyJoin(chosen, why);

      if (result == 0) {
        close("Join Co-op run");
        return;
      }

      if (result == 1) {
        say(tr("JA ENTRANDO EM UMA SALA: ESPERE", "ALREADY JOINING A ROOM: WAIT"), 8000);
        return;
      }

      say(tr("JOIN CO-OP NAO ACHADO NO MENU: CLIQUE NELE (SALA GRAVADA)", "JOIN CO-OP NOT FOUND ON THE MENU: CLICK IT (ROOM SET)"), 8000);
    }
  }


  void VrNetLobbyScreen::paint() {
    const VrPaintFont* font = m_images.font();
    uint32_t now = GetTickCount();
    std::string line = status();
    bool blink = (m_searching || m_joining) && (now / 500) % 2 == 0;
    bool joinable = pickedRoom() != nullptr;
    bool pvp = vrNetMatchEnabled();

    // Drawn again only when something shown changed (the ages each second, the cursor's blink)
    std::string state = str::format(m_hover, "|", m_picked, "|", m_myAddress, "|", m_hosting ? 1 : 0, "|", line, "|", blink ? 1 : 0, "|",
      english() ? 1 : 0, "|", m_atMainMenu ? 1 : 0, "|", pvp ? 1 : 0, "|", font ? 1 : 0);

    for (const VrNetRoom& room : m_rooms)
      state += str::format("|", room.name, "@", roomAddress(room), "@", (now - room.seen) / 1000);

    if (state == m_drawn)
      return;

    m_drawn = state;
    float w = float(Width), h = float(Height);
    m_list.clear();
    outline(m_list, 0.0f, 0.0f, w, h, 24.0f, 4.0f, Dim, Black);

    if (font) {
      // The heading
      textAt(m_list, *font, "MCASSADOR VR (TM) - TERMINAL MULTIPLAYER", 0.5f * w, 52.0f, 1.0f, 1300.0f, 1, Amber);
      textAt(m_list, *font, tr("SALAS ONLINE (CO-OP) - FNVVR", "ONLINE ROOMS (CO-OP) - FNVVR"), 0.5f * w, 102.0f, 0.9f, 1300.0f, 1, Dim);
      // 11/11 (user: no IPs): hosting or not only
      textAt(m_list, *font, str::format(tr("HOSPEDANDO: ", "HOSTING: "), m_hosting ? tr("SIM", "YES") : tr("NAO", "NO")),
        0.5f * w, 147.0f, 0.65f, 1300.0f, 1, Dim);

      // The close button
      outline(m_list, CloseLeft, CloseTop, CloseRight, CloseBottom, 12.0f, 3.0f, m_hover == CloseTarget ? Amber : Dim,
        m_hover == CloseTarget ? Lit : Black);
      textAt(m_list, *font, "X", 0.5f * (CloseLeft + CloseRight), 0.5f * (CloseTop + CloseBottom), 0.9f, 50.0f, 1, Amber);
    }

    m_list.fillRect(Left, 176.0f, Right, 178.0f, Dim);

    std::string shownStatus = line + (blink ? "_" : "");

    if (m_rooms.empty()) {
      // The middle: the status big, the hint under it
      if (font) {
        textAt(m_list, *font, shownStatus, 0.5f * w, 370.0f, 1.4f, 1300.0f, 1, Amber);
        m_list.drawTextBlock(*font, tr("AS SALAS DOS AMIGOS (INTERNET E REDE LOCAL) APARECEM AQUI - OU HOSPEDE A SUA",
          "YOUR FRIENDS' ROOMS (INTERNET AND LAN) SHOW UP HERE - OR HOST ONE"), 0.5f * w, 450.0f, 1300.0f, 0.75f, 0.6f, 2, Dim);
      }
    } else {
      if (font) {
        textAt(m_list, *font, tr("SALA", "ROOM"), Left + 40.0f, 205.0f, 0.6f, 400.0f, 0, Dim);
        textAt(m_list, *font, tr("CONEXAO", "CONNECTION"), 760.0f, 205.0f, 0.6f, 400.0f, 0, Dim);
        textAt(m_list, *font, tr("VISTA HA", "SEEN"), Right - 30.0f, 205.0f, 0.6f, 300.0f, 2, Dim);
      }

      for (uint32_t r = 0; r < m_rooms.size(); r++) {
        const VrNetRoom& room = m_rooms[r];
        std::string address = roomAddress(room);
        float top = ListTop + RowHeight * float(r), bottom = top + RowHeight - 8.0f, middle = 0.5f * (top + bottom);
        bool picked = address == m_picked, hovered = m_hover == RowTargets + int32_t(r);

        if (picked || hovered)
          outline(m_list, Left, top, Right, bottom, 10.0f, picked ? 3.0f : 2.0f, picked ? Amber : Dim, hovered ? Lit : Black);

        if (!font)
          continue;

        uint32_t age = (now - room.seen) / 1000;
        std::string seen = english() ? str::format(age, " S AGO") : str::format(age, " S");
        textAt(m_list, *font, (picked ? "> " : "  ") + upper(room.name.empty() ? std::string("?") : room.name), Left + 10.0f, middle, 0.85f, 600.0f, 0, Amber);
        textAt(m_list, *font, roomKind(room), 760.0f, middle, 0.85f, 440.0f, 0, Amber);
        textAt(m_list, *font, seen, Right - 30.0f, middle, 0.75f, 220.0f, 2, Dim);
      }

      if (font)
        textAt(m_list, *font, shownStatus, 0.5f * w, 630.0f, 0.8f, 1300.0f, 1, Amber);
    }

    bool hostHover = m_hover == HostTarget, pvpHover = m_hover == PvpTarget, otherHover = m_hover == OtherTarget;
    outline(m_list, HostLeft, ButtonTop, HostRight, ButtonBottom, 18.0f, 4.0f, hostHover ? Amber : Dim, hostHover ? Lit : Black);
    if (pvp)
      outline(m_list, ModeLeft, ButtonTop, ModeRight, ButtonBottom, 18.0f, 4.0f, pvpHover ? Amber : Dim, pvpHover ? Lit : Black);
    outline(m_list, OtherLeft, ButtonTop, OtherRight, ButtonBottom, 18.0f, 4.0f, otherHover ? Amber : Dim, otherHover ? Lit : Black);

    if (font) {
      float middle = 0.5f * (ButtonTop + ButtonBottom);
      textAt(m_list, *font, tr("HOSPEDAR", "HOST"), 0.5f * (HostLeft + HostRight), middle, 0.9f, HostRight - HostLeft - 28.0f, 1,
        m_atMainMenu ? Amber : Dim);
      if (pvp)
        textAt(m_list, *font, tr("PVP (PARTIDAS)", "PVP (MATCHES)"), 0.5f * (ModeLeft + ModeRight), middle, 0.85f,
          ModeRight - ModeLeft - 28.0f, 1, Amber);
      textAt(m_list, *font, joinable ? tr("ENTRAR", "JOIN") : tr("ENTRAR PELA STEAM", "JOIN BY STEAM"), 0.5f * (OtherLeft + OtherRight), middle, 0.78f,
        OtherRight - OtherLeft - 28.0f, 1, Amber);

      textAt(m_list, *font, m_atMainMenu
          ? tr("HOSPEDAR: CRIA A SUA SALA.   ESCOLHA A SALA DO AMIGO E APERTE ENTRAR.",
               "HOST: MAKES YOUR ROOM.   PICK YOUR FRIEND'S ROOM AND PRESS JOIN.")
          : tr("PARA HOSPEDAR OU ENTRAR, VOLTE AO MENU PRINCIPAL.",
               "TO HOST OR JOIN, GO BACK TO THE MAIN MENU."),
        Left, 805.0f, 0.6f, Right - Left, 0, Dim);
      textAt(m_list, *font, tr("GATILHO: ESCOLHER     B: FECHAR", "TRIGGER: SELECT     B: CLOSE"), Right, 855.0f, 0.6f, 900.0f, 2, Dim);
    }

    if (!m_panel.paint(m_list)) {
      Logger::err("VR: Net: Lobby screen: failed to draw it, closed (the main menu's button shows the message box from now on)");
      m_failed = true;
      close("failed to draw");
    }
  }


  void VrNetLobbyScreen::update(const VrPose* const aims[VrHandCount], const bool triggers[VrHandCount], bool back, bool atMainMenu) {
    if (!m_open || m_failed)
      return;

    if (atMainMenu != m_atMainMenu && m_open)
      Logger::info(str::format("VR: Net: Lobby screen: ", atMainMenu ? "at the main menu" : "away from the main menu", " now"));

    m_atMainMenu = atMainMenu;

    // B closes it
    bool backPressed = back && !m_backWas;
    m_backWas = back;

    if (backPressed) {
      Logger::info("VR: Net: Lobby screen: B pressed");
      close("B");
      return;
    }

    refresh(false);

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

}
