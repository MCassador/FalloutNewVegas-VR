// 12/11 (user: a text chat in VR for the co-op; "paste text typed on the PC"): see vr_net_chat.h. Our own drawing on two
// panels, the lasers as the rooms' screen's (vr_net_lobby_screen.cpp); the lines go through our New Vegas Co-op fork's
// bridge (API 4: SendChat, ReadChat). Every step logged ("VR: Net: Chat: ...").
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include <windows.h>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_net_chat.h"
#include "vr_math.h"
#include "vr_nvcoop_bridge.h"
#include "vr_options_menu.h"
#include "vr_paint_panel.h"

namespace dxvk {

  namespace {

    // The screen: a terminal, about 16:9, in front of the head (as the rooms' screen)
    constexpr uint32_t Width      = 1600;
    constexpr uint32_t Height     = 900;
    constexpr float    PanelWidth = 1.6f;
    constexpr float    Ahead      = 1.15f;
    constexpr float    Below      = 0.10f;
    constexpr float    MaxPitch   = 1.05f;

    // The lines heard: a strip in front of the view, low
    constexpr uint32_t FeedWidth      = 1200;
    constexpr uint32_t FeedHeight     = 240;
    constexpr float    FeedPanelWidth = 0.62f;
    constexpr float    FeedAhead      = 0.9f;
    constexpr float    FeedBelow      = 0.36f;
    constexpr uint32_t FeedShowMs     = 8000;
    constexpr uint32_t FeedFadeMs     = 1500;
    constexpr uint32_t FeedLines      = 3;

    // The draft: what the co-op keeps (160 letters) and a little more for the accents' bytes
    constexpr size_t   MostDraft = 240;

    // Hover targets
    constexpr int32_t CloseTarget   = 1;
    constexpr int32_t TypeTarget    = 2;   // phrases: DIGITAR
    constexpr int32_t PasteTarget   = 3;   // phrases and keyboard: COLAR
    constexpr int32_t ShiftTarget   = 4;
    constexpr int32_t SpaceTarget   = 5;
    constexpr int32_t EraseTarget   = 6;
    constexpr int32_t SendTarget    = 7;
    constexpr int32_t BackTarget    = 8;   // keyboard: back to the phrases
    constexpr int32_t PhraseTargets = 100;
    constexpr int32_t KeyTargets    = 200;

    // The Pip-Boy's amber on black (the rooms' screen's)
    const VrColour Amber = { 1.0f, 0.714f, 0.259f, 1.0f };
    const VrColour Dim   = { 1.0f, 0.714f, 0.259f, 0.55f };
    const VrColour Black = { 0.0f, 0.0f, 0.0f, 1.0f };
    const VrColour Lit   = { 0.20f, 0.143f, 0.052f, 1.0f };

    // Phrases: 3 x 3
    constexpr float PhraseTop = 330.0f, PhraseHeight = 95.0f, PhraseGap = 15.0f;
    constexpr float PhraseLefts[3]  = { 120.0f, 580.0f, 1040.0f };
    constexpr float PhraseWidth     = 440.0f;
    constexpr float ButtonTop = 690.0f, ButtonBottom = 790.0f;
    constexpr float TypeLeft = 120.0f, TypeRight = 780.0f, PasteLeft = 820.0f, PasteRight = 1480.0f;
    constexpr float CloseLeft = 1500.0f, CloseRight = 1572.0f, CloseTop = 24.0f, CloseBottom = 92.0f;

    // The keyboard: 4 rows of 10 keys, then SHIFT, SPACE, ERASE, PASTE, SEND
    constexpr float KeyLeft = 105.0f, KeyWidth = 130.0f, KeyGap = 10.0f;
    constexpr float KeyTop = 240.0f, KeyHeight = 95.0f, KeyRowGap = 12.0f;
    constexpr float BottomTop = 680.0f, BottomBottom = 780.0f;
    struct Span { float left, right; int32_t target; };
    constexpr Span BottomKeys[] = {
      { 105.0f, 305.0f, ShiftTarget }, { 315.0f, 815.0f, SpaceTarget }, { 825.0f, 1035.0f, EraseTarget },
      { 1045.0f, 1255.0f, PasteTarget }, { 1265.0f, 1495.0f, SendTarget } };
    constexpr float BackLeft = 105.0f, BackRight = 405.0f, BackTop = 800.0f, BackBottom = 870.0f;
    const char* const KeyRows[4] = { "1234567890", "qwertyuiop", "asdfghjkl?", "zxcvbnm,.!" };

    bool english() {
      return vrOptionsMenuEnglish();
    }

    const char* tr(const char* portuguese, const char* englishText) {
      return english() ? englishText : portuguese;
    }

    const char* phrase(uint32_t i) {
      static const char* const Portuguese[9] = { u8"Vem aqui", u8"Espera", u8"Bora", u8"Cuidado!", u8"Me ajuda", u8"Valeu",
        u8"Vou pilotar", u8"Sobe na nave", u8"Tô caído" };
      static const char* const English[9] = { "Come here", "Wait", "Let's go", "Careful!", "Help me", "Thanks",
        "I'll fly", "Get in the aircraft", "I'm down" };
      return i < 9 ? (english() ? English[i] : Portuguese[i]) : "";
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
          // Three or four bytes (or bad ones): one '?' for the letter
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

    // The Windows clipboard's text as UTF-8, its line breaks and tabs as spaces; empty when there is none
    std::string clipboardText(std::string& why) {
      std::string out;

      if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        why = "no text on the clipboard";
        return out;
      }

      if (!OpenClipboard(nullptr)) {
        why = str::format("the clipboard could not be opened (error ", GetLastError(), ")");
        return out;
      }

      HANDLE data = GetClipboardData(CF_UNICODETEXT);
      const wchar_t* text = data ? static_cast<const wchar_t*>(GlobalLock(data)) : nullptr;

      if (text) {
        size_t length = wcsnlen(text, 4096);
        int bytes = WideCharToMultiByte(CP_UTF8, 0, text, int(length), nullptr, 0, nullptr, nullptr);

        if (bytes > 0) {
          out.resize(size_t(bytes));
          WideCharToMultiByte(CP_UTF8, 0, text, int(length), &out[0], bytes, nullptr, nullptr);
        }

        GlobalUnlock(data);
      } else {
        why = "the clipboard's text could not be read";
      }

      CloseClipboard();

      for (char& c : out)
        if (c == '\r' || c == '\n' || c == '\t')
          c = ' ';

      return out;
    }

    // Drops the last letter of a UTF-8 text (its continuation bytes with it)
    void eraseLast(std::string& text) {
      while (!text.empty() && (uint8_t(text.back()) & 0xC0) == 0x80)
        text.pop_back();

      if (!text.empty())
        text.pop_back();
    }

    // Cuts a UTF-8 text to at most \p most bytes, not in the middle of a letter
    void cutTo(std::string& text, size_t most) {
      if (text.size() <= most)
        return;

      text.resize(most);

      while (!text.empty() && (uint8_t(text.back()) & 0xC0) == 0x80)
        text.pop_back();

      if (!text.empty() && (uint8_t(text.back()) & 0x80))
        text.pop_back();
    }

    std::atomic<bool> g_asked { false };
    std::string       g_askedFrom;   // written before g_asked is set, read after it is taken (one frame thread)

    // ------------------------------------------------------------------ the chat screen
    class ChatScreen {

    public:

      ChatScreen(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
      : m_panel(painter, backend, VrPanelId::NetChat), m_list(Width, Height), m_backend(backend), m_images(images) { }

      bool isOpen() const {
        return m_open;
      }

      bool usable() {
        return !m_failed && m_images.font() != nullptr;
      }

      void open(const VrPose& head, const std::string& from, bool inGame) {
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
        m_typing = false;
        m_triggerWas[0] = m_triggerWas[1] = true;
        m_backWas = true;
        m_hover = -1;
        m_message.clear();
        m_drawn.clear();
        Logger::info(str::format("VR: Net: Chat: screen opened (from ", from, "), in a co-op session ", vrNvcoopInSession() ? 1 : 0,
          ", the bridge's chat ", vrNvcoopHasChat() ? "there" : "not there (an NVCoop.dll older than fnvvr17 or none)", ", in game ", inGame ? 1 : 0));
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

        Logger::info(str::format("VR: Net: Chat: screen closed (", why, ")", m_draft.empty() ? "" : ", the draft kept"));
      }

      void update(const VrPose* const aims[VrHandCount], const bool triggers[VrHandCount], bool back) {
        if (!m_open || m_failed)
          return;

        bool backPressed = back && !m_backWas;
        m_backWas = back;

        if (backPressed) {
          if (m_typing) {
            m_typing = false;
            m_message.clear();
            Logger::info("VR: Net: Chat: B: back to the phrases");
          } else {
            close("B");
            return;
          }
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
      bool        m_typing  = false;   // the keyboard (else the phrases)
      bool        m_shift   = false;
      bool        m_triggerWas[VrHandCount] = { true, true };
      bool        m_backWas = true;
      bool        m_laser[VrHandCount] = { false, false };
      uint32_t    m_hand    = uint32_t(VrHand::Right);
      int32_t     m_hover   = -1;
      std::string m_draft;             // UTF-8
      std::string m_message;
      uint32_t    m_messageUntil = 0;
      std::string m_drawn;

      void say(const std::string& message, uint32_t ms) {
        m_message = message;
        m_messageUntil = GetTickCount() + ms;
      }

      int32_t hitAt(float x, float y) const {
        if (x >= CloseLeft && x <= CloseRight && y >= CloseTop && y <= CloseBottom)
          return CloseTarget;

        if (!m_typing) {
          for (uint32_t i = 0; i < 9; i++) {
            float left = PhraseLefts[i % 3], top = PhraseTop + float(i / 3) * (PhraseHeight + PhraseGap);

            if (x >= left && x <= left + PhraseWidth && y >= top && y <= top + PhraseHeight)
              return PhraseTargets + int32_t(i);
          }

          if (y >= ButtonTop && y <= ButtonBottom) {
            if (x >= TypeLeft && x <= TypeRight)
              return TypeTarget;
            if (x >= PasteLeft && x <= PasteRight)
              return PasteTarget;
          }

          return -1;
        }

        for (uint32_t row = 0; row < 4; row++) {
          float top = KeyTop + float(row) * (KeyHeight + KeyRowGap);

          if (y < top || y > top + KeyHeight)
            continue;

          for (uint32_t k = 0; k < 10; k++) {
            float left = KeyLeft + float(k) * (KeyWidth + KeyGap);

            if (x >= left && x <= left + KeyWidth)
              return KeyTargets + int32_t(row * 10 + k);
          }
        }

        if (y >= BottomTop && y <= BottomBottom) {
          for (const Span& s : BottomKeys)
            if (x >= s.left && x <= s.right)
              return s.target;
        }

        if (x >= BackLeft && x <= BackRight && y >= BackTop && y <= BackBottom)
          return BackTarget;

        return -1;
      }

      // Sends a line through the bridge; true sent (queued by the co-op)
      bool send(const std::string& line, const char* what) {
        if (!vrNvcoopHasChat()) {
          say(tr("SEM CHAT: ATUALIZE O NEW VEGAS CO-OP (FNVVR17)", "NO CHAT: UPDATE NEW VEGAS CO-OP (FNVVR17)"), 6000);
          Logger::info(str::format("VR: Net: Chat: ", what, " \"", line, "\" not sent: the bridge has no SendChat (an NVCoop.dll older than fnvvr17, or none)"));
          return false;
        }

        if (!vrNvcoopInSession()) {
          say(tr("FORA DE UMA SESSAO CO-OP: NADA ENVIADO", "NOT IN A CO-OP SESSION: NOTHING SENT"), 6000);
          Logger::info(str::format("VR: Net: Chat: ", what, " \"", line, "\" not sent: not in a co-op session"));
          return false;
        }

        int result = vrNvcoopSendChat(line.c_str());
        Logger::info(str::format("VR: Net: Chat: ", what, " \"", line, "\" ", result > 0 ? "sent (queued by the co-op)" : "refused by the co-op"));

        if (result <= 0) {
          say(tr("O CO-OP RECUSOU A LINHA (VAZIA OU MUITAS DE UMA VEZ)", "THE CO-OP REFUSED THE LINE (EMPTY OR TOO MANY AT ONCE)"), 6000);
          return false;
        }

        return true;
      }

      void paste(bool fromPhrases) {
        std::string why;
        std::string text = clipboardText(why);

        if (text.empty()) {
          say(tr("NADA DE TEXTO PARA COLAR (COPIE NO PC)", "NO TEXT TO PASTE (COPY IT ON THE PC)"), 5000);
          Logger::info(str::format("VR: Net: Chat: COLAR: nothing pasted (", why.empty() ? std::string("empty text") : why, ")"));
          m_typing = m_typing || fromPhrases;
          return;
        }

        size_t before = m_draft.size();
        m_draft += text;
        cutTo(m_draft, MostDraft);
        m_typing = true;
        Logger::info(str::format("VR: Net: Chat: COLAR: ", text.size(), " bytes from the clipboard, ", m_draft.size() - std::min(before, m_draft.size()),
          " kept in the draft (", m_draft.size(), " bytes now)"));
      }

      void press(int32_t target) {
        if (target == CloseTarget) {
          close("the close button");
          return;
        }

        if (target >= PhraseTargets && target < PhraseTargets + 9) {
          std::string line = phrase(uint32_t(target - PhraseTargets));

          if (send(line, "quick phrase"))
            close("a quick phrase sent");

          return;
        }

        if (target == TypeTarget) {
          m_typing = true;
          m_message.clear();
          Logger::info("VR: Net: Chat: DIGITAR: the keyboard");
          return;
        }

        if (target == PasteTarget) {
          paste(!m_typing);
          return;
        }

        if (target == BackTarget) {
          m_typing = false;
          m_message.clear();
          Logger::info("VR: Net: Chat: back to the phrases (the draft kept)");
          return;
        }

        if (target == ShiftTarget) {
          m_shift = !m_shift;
          return;
        }

        if (target == SpaceTarget) {
          if (!m_draft.empty() && m_draft.back() != ' ' && m_draft.size() < MostDraft)
            m_draft += ' ';
          return;
        }

        if (target == EraseTarget) {
          eraseLast(m_draft);
          return;
        }

        if (target == SendTarget) {
          std::string line = m_draft;

          while (!line.empty() && line.back() == ' ')
            line.pop_back();

          if (line.empty()) {
            say(tr("ESCREVA ALGO PRIMEIRO", "TYPE SOMETHING FIRST"), 3000);
            return;
          }

          if (send(line, "typed line")) {
            m_draft.clear();
            close("a typed line sent");
          }

          return;
        }

        if (target >= KeyTargets && target < KeyTargets + 40) {
          uint32_t index = uint32_t(target - KeyTargets);
          char c = KeyRows[index / 10][index % 10];

          if (m_shift && c >= 'a' && c <= 'z')
            c = char(c - 'a' + 'A');

          if (m_draft.size() < MostDraft)
            m_draft += c;

          // One capital, as a phone's keyboard
          if (m_shift && c >= 'A' && c <= 'Z')
            m_shift = false;
        }
      }

      void paint() {
        const VrPaintFont* font = m_images.font();
        uint32_t now = GetTickCount();
        bool message = !m_message.empty() && int32_t(m_messageUntil - now) > 0;
        bool blink = (now / 500) % 2 == 0;

        std::string state = str::format(m_hover, "|", m_typing ? 1 : 0, "|", m_shift ? 1 : 0, "|", m_draft, "|", message ? m_message : std::string(),
          "|", blink && m_typing ? 1 : 0, "|", english() ? 1 : 0, "|", font ? 1 : 0, "|", vrNvcoopInSession() ? 1 : 0);

        for (const std::string& line : m_history)
          state += "|" + line;

        if (state == m_drawn)
          return;

        m_drawn = state;
        float w = float(Width), h = float(Height);
        m_list.clear();
        outline(m_list, 0.0f, 0.0f, w, h, 24.0f, 4.0f, Dim, Black);

        if (font) {
          textAt(m_list, *font, tr("CHAT DE TEXTO - CO-OP", "TEXT CHAT - CO-OP"), 0.5f * w, 52.0f, 1.0f, 1300.0f, 1, Amber);
          outline(m_list, CloseLeft, CloseTop, CloseRight, CloseBottom, 12.0f, 3.0f, m_hover == CloseTarget ? Amber : Dim, m_hover == CloseTarget ? Lit : Black);
          textAt(m_list, *font, "X", 0.5f * (CloseLeft + CloseRight), 0.5f * (CloseTop + CloseBottom), 0.9f, 50.0f, 1, Amber);
        }

        m_list.fillRect(120.0f, 100.0f, 1480.0f, 102.0f, Dim);

        if (!font) {
          finish();
          return;
        }

        std::string status = message ? m_message
          : !vrNvcoopInSession() ? std::string(tr("FORA DE UMA SESSAO CO-OP", "NOT IN A CO-OP SESSION"))
          : m_typing ? std::string(tr("DIGITE E APERTE ENVIAR", "TYPE AND PRESS SEND"))
                     : std::string(tr("ESCOLHA UMA FRASE: ENVIA NA HORA", "PICK A PHRASE: SENT AT ONCE"));

        if (!m_typing) {
          textAt(m_list, *font, status, 0.5f * w, 145.0f, 0.75f, 1300.0f, 1, message ? Amber : Dim);

          // The last lines (ours and heard)
          float y = 195.0f;

          for (const std::string& line : m_history) {
            textAt(m_list, *font, line, 130.0f, y, 0.62f, 1340.0f, 0, Dim);
            y += 38.0f;
          }

          for (uint32_t i = 0; i < 9; i++) {
            float left = PhraseLefts[i % 3], top = PhraseTop + float(i / 3) * (PhraseHeight + PhraseGap);
            bool hovered = m_hover == PhraseTargets + int32_t(i);
            outline(m_list, left, top, left + PhraseWidth, top + PhraseHeight, 16.0f, 3.0f, hovered ? Amber : Dim, hovered ? Lit : Black);
            textAt(m_list, *font, upper(codePage(phrase(i))), left + 0.5f * PhraseWidth, top + 0.5f * PhraseHeight, 0.9f, PhraseWidth - 40.0f, 1, Amber);
          }

          bool typeHover = m_hover == TypeTarget, pasteHover = m_hover == PasteTarget;
          outline(m_list, TypeLeft, ButtonTop, TypeRight, ButtonBottom, 18.0f, 4.0f, typeHover ? Amber : Dim, typeHover ? Lit : Black);
          outline(m_list, PasteLeft, ButtonTop, PasteRight, ButtonBottom, 18.0f, 4.0f, pasteHover ? Amber : Dim, pasteHover ? Lit : Black);
          float middle = 0.5f * (ButtonTop + ButtonBottom);
          textAt(m_list, *font, tr("DIGITAR", "TYPE"), 0.5f * (TypeLeft + TypeRight), middle, 1.0f, TypeRight - TypeLeft - 40.0f, 1, Amber);
          textAt(m_list, *font, tr("COLAR DO PC", "PASTE FROM THE PC"), 0.5f * (PasteLeft + PasteRight), middle, 1.0f, PasteRight - PasteLeft - 40.0f, 1, Amber);
          textAt(m_list, *font, tr("GATILHO: ESCOLHER     B: FECHAR", "TRIGGER: SELECT     B: CLOSE"), 1480.0f, 845.0f, 0.6f, 900.0f, 2, Dim);
        } else {
          // The draft, its end shown when it is long
          outline(m_list, 105.0f, 120.0f, 1495.0f, 200.0f, 12.0f, 3.0f, Dim, Black);
          std::string shown = codePage(m_draft) + (blink ? "_" : " ");
          float most = 1350.0f;

          while (shown.size() > 2 && VrPaintList::measureText(*font, shown, 0.85f) > most)
            shown.erase(0, 1);

          textAt(m_list, *font, shown, 125.0f, 160.0f, 0.85f, most, 0, Amber);
          textAt(m_list, *font, status, 0.5f * w, 222.0f, 0.6f, 1300.0f, 1, message ? Amber : Dim);

          for (uint32_t row = 0; row < 4; row++) {
            float top = KeyTop + float(row) * (KeyHeight + KeyRowGap);

            for (uint32_t k = 0; k < 10; k++) {
              float left = KeyLeft + float(k) * (KeyWidth + KeyGap);
              bool hovered = m_hover == KeyTargets + int32_t(row * 10 + k);
              char c = KeyRows[row][k];

              if (m_shift && c >= 'a' && c <= 'z')
                c = char(c - 'a' + 'A');

              outline(m_list, left, top, left + KeyWidth, top + KeyHeight, 12.0f, 3.0f, hovered ? Amber : Dim, hovered ? Lit : Black);
              textAt(m_list, *font, std::string(1, c), left + 0.5f * KeyWidth, top + 0.5f * KeyHeight, 1.0f, KeyWidth - 20.0f, 1, Amber);
            }
          }

          for (const Span& s : BottomKeys) {
            bool hovered = m_hover == s.target;
            bool lit = s.target == ShiftTarget && m_shift;
            outline(m_list, s.left, BottomTop, s.right, BottomBottom, 14.0f, 3.0f, hovered || lit ? Amber : Dim, hovered ? Lit : Black);
            const char* label = s.target == ShiftTarget ? (m_shift ? "ABC" : "abc")
                              : s.target == SpaceTarget ? tr("ESPACO", "SPACE")
                              : s.target == EraseTarget ? tr("APAGAR", "ERASE")
                              : s.target == PasteTarget ? tr("COLAR", "PASTE")
                                                        : tr("ENVIAR", "SEND");
            textAt(m_list, *font, label, 0.5f * (s.left + s.right), 0.5f * (BottomTop + BottomBottom), 0.9f, s.right - s.left - 30.0f, 1, Amber);
          }

          bool backHover = m_hover == BackTarget;
          outline(m_list, BackLeft, BackTop, BackRight, BackBottom, 12.0f, 3.0f, backHover ? Amber : Dim, backHover ? Lit : Black);
          textAt(m_list, *font, tr("< FRASES", "< PHRASES"), 0.5f * (BackLeft + BackRight), 0.5f * (BackTop + BackBottom), 0.75f, BackRight - BackLeft - 30.0f, 1, Amber);
          textAt(m_list, *font, tr("COLAR: O TEXTO COPIADO NO PC     B: VOLTAR", "PASTE: THE TEXT COPIED ON THE PC     B: BACK"), 1495.0f, 835.0f, 0.6f, 1000.0f, 2, Dim);
        }

        finish();
      }

      void finish() {
        if (!m_panel.paint(m_list)) {
          Logger::err("VR: Net: Chat: failed to draw the screen, closed (not opened again this session)");
          m_failed = true;
          close("failed to draw");
        }
      }

    public:

      // The last lines for the phrases' page (code page text), newest last
      std::deque<std::string> m_history;

    };

    // ------------------------------------------------------------------ the lines heard, low in front of the view
    class ChatFeed {

    public:

      ChatFeed(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
      : m_panel(painter, backend, VrPanelId::NetChatFeed), m_list(FeedWidth, FeedHeight), m_images(images) { }

      void add(const std::string& line) {
        m_lines.push_back(line);

        while (m_lines.size() > FeedLines)
          m_lines.pop_front();

        m_newestAt = GetTickCount();
        m_drawn = ~0u;
      }

      void update(const VrInputState& input, bool hide) {
        uint32_t age = GetTickCount() - m_newestAt;

        if (hide || m_lines.empty() || !input.isHeadTracked || age >= FeedShowMs || m_failed) {
          if (m_panel.shown())
            m_panel.hide();

          if (age >= FeedShowMs && !m_lines.empty()) {
            m_lines.clear();
            m_placed = false;
          }

          return;
        }

        const VrPaintFont* font = m_images.font();

        if (!font)
          return;

        // The fade's last 1.5 s, in steps (drawn again only when a step changes)
        uint32_t step = age + FeedFadeMs > FeedShowMs ? (FeedShowMs - age) * 10 / FeedFadeMs : 10;

        if (step != m_drawn) {
          m_drawn = step;
          float alpha = float(step) / 10.0f;
          VrColour back  = { 0.0f, 0.0f, 0.0f, 0.62f * alpha };
          VrColour amber = { Amber.r, Amber.g, Amber.b, alpha };
          m_list.clear();
          m_list.fillRoundedRect(0.0f, 0.0f, float(FeedWidth), float(FeedHeight), 20.0f, back);
          float y = 48.0f;

          for (const std::string& line : m_lines) {
            textAt(m_list, *font, line, 30.0f, y, 0.8f, float(FeedWidth) - 60.0f, 0, amber);
            y += 72.0f;
          }

          if (!m_panel.paint(m_list)) {
            Logger::err("VR: Net: Chat: failed to draw the lines heard: not shown from now on (still logged)");
            m_failed = true;
            m_panel.hide();
            return;
          }
        }

        // In front of the view, low, level; it follows the head's turn smoothly
        const VrPose& head = input.headPose;
        VrVector3 forward = vrRotate(head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
        forward.y = 0.0f;
        float length = vrLength(forward);
        forward = length > 1e-3f ? forward * (1.0f / length) : VrVector3 { 0.0f, 0.0f, -1.0f };
        VrVector3 target = head.position + forward * FeedAhead - VrVector3 { 0.0f, FeedBelow, 0.0f };
        m_at = m_placed ? m_at + (target - m_at) * 0.12f : target;
        m_placed = true;
        VrPose pose = vrComputePanelPoseTowards(head, m_at, vrLength(m_at - head.position), MaxPitch);
        pose.position = m_at;
        m_panel.show(pose, FeedPanelWidth);
      }

    private:

      VrPaintPanel  m_panel;
      VrPaintList   m_list;
      VrGameImages& m_images;
      std::deque<std::string> m_lines;
      uint32_t  m_newestAt = 0;
      uint32_t  m_drawn    = ~0u;
      bool      m_failed   = false;
      bool      m_placed   = false;
      VrVector3 m_at       = { };

    };

    std::unique_ptr<ChatScreen> g_screen;
    std::unique_ptr<ChatFeed>   g_feed;
    std::atomic<bool>           g_screenOpen { false };
    uint32_t                    g_eat     = 0;
    uint32_t                    g_lastSeq = 0;
    bool                        g_saidNoChat = false;

    // The bridge's new lines: logged, to the feed and the screen's history
    void readLines(bool inGame) {
      if (!vrNvcoopHasChat()) {
        if (!g_saidNoChat && vrNvcoopInSession()) {
          g_saidNoChat = true;
          Logger::info("VR: Net: Chat: the bridge has no ReadChat/SendChat (an NVCoop.dll older than fnvvr17): no VR chat, the co-op's own as before");
        }

        return;
      }

      // Asked only in a session: while we ask, the co-op leaves its own chat over heads and notes to us
      if (!vrNvcoopInSession())
        return;

      uint32_t now = GetTickCount();

      for (uint32_t n = 0; n < 8; n++) {
        VrNvcoopChat line = { };
        uint32_t seq = vrNvcoopReadChat(g_lastSeq, line);

        if (!seq)
          break;

        g_lastSeq = seq;
        line.name[sizeof(line.name) - 1] = 0;
        line.text[sizeof(line.text) - 1] = 0;
        bool ours = (line.flags & VrNvcoopChatOurs) != 0;
        uint32_t age = now - line.tick;
        std::string who = ours ? std::string(tr(u8"Você", "You")) : std::string(line.name[0] ? line.name : "?");
        std::string shown = codePage(who) + ": " + codePage(line.text);
        Logger::info(str::format("VR: Net: Chat: ", ours ? "we said" : "heard from", " ", ours ? std::string() : std::string(line.name), ours ? "" : " ",
          "(player ", line.playerId, ", line ", seq, ", ", age, " ms ago): \"", line.text, "\""));

        if (g_screen) {
          g_screen->m_history.push_back(shown);

          while (g_screen->m_history.size() > 3)
            g_screen->m_history.pop_front();
        }

        // Old lines kept from before (a first read): logged and listed, not popped up
        if (g_feed && inGame && age < 10000)
          g_feed->add(shown);
      }
    }

  }


  void vrNetChatRequest(const char* from) {
    g_askedFrom = from ? from : "?";
    g_asked.store(true);
    Logger::info(str::format("VR: Net: Chat: screen asked to open (", g_askedFrom, ")"));
  }


  bool vrNetChatScreenOpen() {
    return g_screenOpen.load();
  }


  void vrNetChatFrame(VrPainter& painter, IVRBackend& backend, VrGameImages& images, VrInputState& input,
                      VrGameStateKind state, const std::function<void()>& closeOthers) {
    if (!g_screen) {
      g_screen = std::make_unique<ChatScreen>(painter, backend, images);
      g_feed   = std::make_unique<ChatFeed>(painter, backend, images);
      Logger::info("VR: Net: Chat: ready (the VR menu's Online tab opens the screen; the lines heard shown low in front of the view)");
    }

    bool inGame = state != VrGameStateKind::MainMenu && state != VrGameStateKind::Loading && state != VrGameStateKind::Unknown;

    // Our names / DOWNED over the players (the VR menu's "Nome em cima do outro"): the co-op's flat ones hidden while on
    // (vr_nvcoop_bridge.cpp sends it when it changes; logged there)
    vrNvcoopSetDrawsTags(vrOptionsNetNameTags());

    if (g_asked.exchange(false)) {
      if (!input.isHeadTracked || !g_screen->usable()) {
        Logger::warn(str::format("VR: Net: Chat: screen asked (", g_askedFrom, ") but it cannot be shown now (head tracked ", input.isHeadTracked ? 1 : 0,
          ", font and drawing ", g_screen->usable() ? 1 : 0, "): not opened"));
      } else {
        if (closeOthers)
          closeOthers();

        g_screen->open(input.headPose, g_askedFrom, inGame);
      }
    }

    readLines(inGame);

    bool wasOpen = g_screen->isOpen();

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

      g_screen->update(aims, triggers, back);
    }

    // While it is open every control is its own; once it closes, what was held stays away from the game until let go
    if (wasOpen || g_screen->isOpen()) {
      g_eat = input.actions.pressed;
      input.actions = VrActionState();
    } else if (g_eat) {
      g_eat &= input.actions.pressed;
      input.actions.pressed &= ~g_eat;
    }

    g_screenOpen.store(g_screen->isOpen());
    g_feed->update(input, g_screen->isOpen() || !inGame);
  }

}
