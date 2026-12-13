#include <algorithm>
#include <cmath>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_net_tags.h"
#include "vr_net.h"
#include "vr_nvcoop_bridge.h"
#include "vr_math.h"

namespace dxvk {

  namespace {

    constexpr uint32_t TagWidth  = 512;
    constexpr uint32_t TagHeight = 192;
    constexpr uint32_t DownWidth  = 512;
    constexpr uint32_t DownHeight = 256;

    // Steepest the plates tilt to face the eyes (60 degrees)
    constexpr float MaxPitch = 1.05f;

    // A name: shown from 1 m (full from 2 m) to 40 m (full to 30 m); a downed player's plate to 60 m
    constexpr float NearGone = 1.0f, NearFull = 2.0f, FarFull = 30.0f, FarGone = 40.0f, DownFar = 60.0f;

    const VrColour NameBack  = { 0.0f, 0.0f, 0.0f, 0.65f };
    const VrColour DownPlate = { 0.16f, 0.02f, 0.02f, 0.78f };
    const VrColour DownText  = { 1.0f, 0.38f, 0.32f, 1.0f };
    const VrColour BarBack   = { 1.0f, 1.0f, 1.0f, 0.22f };
    const VrColour BarFill   = { 0.35f, 0.95f, 0.45f, 1.0f };

    // UTF-8 (the co-op's names, our words) to the font's one byte per character (Latin-1)
    std::string oneByte(const std::string& text) {
      std::string out;
      const unsigned char* p = reinterpret_cast<const unsigned char*>(text.c_str());

      for (; *p; p++) {
        if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
          out += char(((p[0] & 0x1F) << 6) | (p[1] & 0x3F));
          p++;
        } else if (p[0] >= 0x80) {
          // Longer sequences: one '?' for the character
          if ((p[0] & 0xF0) == 0xE0 && p[1] && p[2]) p += 2;
          else if ((p[0] & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) p += 3;
          out += '?';
        } else {
          out += char(*p);
        }
      }

      return out;
    }

    std::string clock(float seconds) {
      int s = std::max(0, int(std::ceil(seconds)));
      return str::format(s / 60, ":", s % 60 < 10 ? "0" : "", s % 60);
    }

  }


  VrNetTags::VrNetTags(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
  : m_images(images), m_list(TagWidth, TagHeight), m_downList(DownWidth, DownHeight) {
    const VrPanelId ids[MostTags] = { VrPanelId::NetTag1, VrPanelId::NetTag2, VrPanelId::NetTag3 };

    for (uint32_t i = 0; i < MostTags; i++)
      m_tags[i].panel = std::make_unique<VrPaintPanel>(painter, backend, ids[i]);

    m_down.panel = std::make_unique<VrPaintPanel>(painter, backend, VrPanelId::NetDown);
  }


  bool VrNetTags::paint(Plate& plate, VrPaintList& list, const std::string& key) {
    if (plate.drawn == key)
      return true;

    if (!plate.panel->paint(list)) {
      Logger::err("VR: Net: tags: a co-op plate could not be drawn, not shown any more");
      plate.failed = true;
      plate.panel->hide();
      return false;
    }

    plate.drawn = key;
    return true;
  }


  void VrNetTags::update(const VrPose& head, const std::function<VrVector3(const VrVector3&)>& toTracking, bool english, bool names) {
    const VrPaintFont* font = m_images.font();

    if (!font) {
      hide();
      return;
    }

    VrColour hud = VrGameImages::hudColour();
    VrNetTag tags[MostTags];
    uint32_t count = std::min(vrNetTags(tags, MostTags), MostTags);
    uint32_t shown = 0;

    for (uint32_t i = 0; i < MostTags; i++) {
      Plate& plate = m_tags[i];

      if (plate.failed || i >= count || (!names && !tags[i].downed)) {
        plate.panel->hide();
        continue;
      }

      const VrNetTag& t = tags[i];
      VrVector3 at = toTracking(t.head);
      float distance = vrLength(at - head.position);

      if (!std::isfinite(distance)) {
        plate.panel->hide();
        continue;
      }

      float alpha = t.downed ? (distance < DownFar ? 1.0f : 0.0f)
        : std::clamp((distance - NearGone) / (NearFull - NearGone), 0.0f, 1.0f) * std::clamp((FarGone - distance) / (FarGone - FarFull), 0.0f, 1.0f);

      if (alpha < 0.05f) {
        plate.panel->hide();
        continue;
      }

      // The fade in eight steps (a new picture for each), the bar in 2 % steps
      int step = std::max(1, int(std::lround(alpha * 8.0f)));
      int bar  = t.reviving >= 0.0f ? int(std::clamp(t.reviving, 0.0f, 1.0f) * 50.0f) : -1;
      std::string status = !t.downed ? std::string()
        : t.dragged ? std::string(english ? "DOWN, dragged" : u8"CAÍDO, arrastado")
        : str::format(english ? "DOWN " : u8"CAÍDO ", t.bleedLeft >= 0.0f ? clock(t.bleedLeft) : std::string());
      std::string key = str::format(t.name, "|", status, "|", bar, "|", step, "|", english ? 1 : 0, "|", hud.r, hud.g, hud.b);

      if (plate.drawn != key) {
        float a = float(step) / 8.0f;
        float w = float(TagWidth), h = float(TagHeight);
        m_list.clear();

        if (!t.downed) {
          m_list.fillRoundedRect(16.0f, 0.62f * h, w - 16.0f, h - 4.0f, 0.16f * h, NameBack.faded(a));
          m_list.drawTextBlock(*font, oneByte(t.name), 0.5f * w, 0.81f * h, w - 64.0f, 1.6f, 0.7f, 1, hud.faded(a));
        } else {
          m_list.fillRoundedRect(16.0f, 4.0f, w - 16.0f, h - 4.0f, 0.16f * h, DownPlate);
          m_list.drawTextBlock(*font, oneByte(t.name), 0.5f * w, 0.2f * h, w - 64.0f, 1.5f, 0.7f, 1, hud);
          m_list.drawTextBlock(*font, oneByte(status), 0.5f * w, 0.48f * h, w - 64.0f, 1.5f, 0.7f, 1, DownText);

          if (bar >= 0) {
            float left = 48.0f, right = w - 48.0f, top = 0.7f * h, bottom = 0.86f * h;
            m_list.fillRoundedRect(left, top, right, bottom, 0.5f * (bottom - top), BarBack);

            if (bar > 0)
              m_list.fillRoundedRect(left, top, left + (right - left) * float(bar) / 50.0f, bottom, 0.5f * (bottom - top), BarFill);
          } else if (!vrNvcoopInPvp()) {   // 17/11: no revive in PvP: no hint
            m_list.drawTextBlock(*font, oneByte(english ? "Hold A near to revive" : "Segure A perto para levantar"), 0.5f * w, 0.78f * h,
              w - 64.0f, 1.1f, 0.6f, 1, hud.faded(0.8f));
          }
        }

        if (!paint(plate, m_list, key))
          continue;
      }

      // Its foot 15 cm over his head, the size growing with the distance (as read at 2 m when far)
      float width = std::clamp(0.03f * distance, 0.3f, 1.4f);
      float height = width * float(TagHeight) / float(TagWidth);
      VrVector3 centre = at + VrVector3 { 0.0f, 0.15f + 0.5f * height, 0.0f };
      VrPose pose = vrComputePanelPoseTowards(head, centre, vrLength(centre - head.position), MaxPitch);
      pose.position = centre;
      plate.panel->show(pose, width);
      shown++;
    }

    if (shown != m_shownSaid) {
      m_shownSaid = shown;
      Logger::info(str::format("VR: Net: tags: ", shown, " co-op plate(s) over the other players' heads (", count, " known, the names ", names ? "on" : "off: only a downed one's", ")"));
    }

    // We are down: in front of us
    VrNetOwnDown own;
    bool down = !m_down.failed && vrNetOwnDownState(own);

    if (int(down) != m_downSaid) {
      m_downSaid = int(down);
      Logger::info(down ? str::format("VR: Net: tags: we are down: our plate in front of us (", own.bleedLeft >= 0.0f ? clock(own.bleedLeft) : std::string("no countdown"), " left)")
                        : "VR: Net: tags: our down plate hidden");
    }

    if (!down) {
      m_pvpDownAt = 0;
      m_down.panel->hide();
      return;
    }

    // 17/11 (user: the co-op's "VOCÊ CAIU / Sangrando / Amigo: segure A" in PvP): in a running PvP match our own clean panel:
    // Elimination / Horde "ELIMINADO" + who we watch (his side's colour) + the trigger; the other modes "RENASCE EM n S"
    {
      VrMatchSnapshot match;
      bool pvp = vrNvcoopInPvp() && vrNetMatchSnapshot(match) && match.phase == VrMatchPhase::Active;
      if (pvp) {
        uint32_t now = GetTickCount();
        if (!m_pvpDownAt)
          m_pvpDownAt = now ? now : 1;
        bool out = match.mode == VrMatchMode::Elimination || match.mode == VrMatchMode::Horde;
        uint32_t gone = now - m_pvpDownAt;
        uint32_t left = gone >= 3000 ? 0 : (3000 - gone + 999) / 1000;
        std::string watched;
        uint8_t team = 0;
        bool watching = vrNetSpectated(watched, team);
        std::string title = out ? (match.mode == VrMatchMode::Horde ? std::string(english ? "DOWN - BACK AT THE WAVE'S END" : u8"CAÍDO - VOLTA NO FIM DA ONDA")
                                                                    : std::string(english ? "ELIMINATED" : "ELIMINADO"))
                                : (left ? str::format(english ? "RESPAWN IN " : "RENASCE EM ", left, " S") : std::string(english ? "RESPAWNING..." : "RENASCENDO..."));
        std::string line2 = watching ? str::format(english ? "WATCHING " : "ASSISTINDO ", watched) : std::string(out ? (english ? "NO TEAMMATE STANDING" : u8"NENHUM ALIADO DE PÉ") : "");
        std::string line3 = watching ? std::string(english ? "TRIGGER: NEXT TEAMMATE" : u8"GATILHO: PRÓXIMO ALIADO") : std::string();
        std::string key = str::format("pvp|", title, "|", line2, "|", line3, "|", uint32_t(team));
        if (m_down.drawn != key) {
          float w = float(DownWidth), h = float(DownHeight);
          const VrColour back = { 0.04f, 0.045f, 0.05f, 0.82f };
          const VrColour side = team ? VrColour { 1.0f, 0.45f, 0.38f, 1.0f } : VrColour { 0.5f, 0.72f, 1.0f, 1.0f };
          m_downList.clear();
          m_downList.fillRoundedRect(8.0f, 8.0f, w - 8.0f, h - 8.0f, 0.12f * h, back);
          m_downList.fillRoundedRect(8.0f, 8.0f, w - 8.0f, 0.06f * h + 8.0f, 0.03f * h, watching ? side : hud.faded(0.6f));
          m_downList.drawTextBlock(*font, oneByte(title), 0.5f * w, 0.22f * h, w - 48.0f, 1.8f, 0.75f, 1, out ? DownText : hud);
          if (!line2.empty())
            m_downList.drawTextBlock(*font, oneByte(line2), 0.5f * w, 0.52f * h, w - 48.0f, 1.8f, 0.75f, 1, watching ? side : hud.faded(0.8f));
          if (!line3.empty())
            m_downList.drawTextBlock(*font, oneByte(line3), 0.5f * w, 0.78f * h, w - 48.0f, 1.2f, 0.55f, 1, hud.faded(0.8f));
          static uint32_t pvpPanelLogs = 0;
          if (pvpPanelLogs++ < 30)
            Logger::info(str::format("VR: Net: tags: PvP: nosso painel de caido: ", title, line2.empty() ? std::string() : " / " + line2));
          if (!paint(m_down, m_downList, key))
            return;
        }
        // 17/11 (user: the panel in the middle of the view hid who he watched): small and low, ~28 degrees under the view
        VrPose pose = vrComputePanelPose(head, 1.1f);
        pose.position.y -= 0.58f;
        m_down.panel->show(pose, 0.3f);
        return;
      }
      m_pvpDownAt = 0;
    }

    int bar = own.friendProgress >= 0.0f ? int(std::clamp(own.friendProgress, 0.0f, 1.0f) * 50.0f) : -1;
    std::string line2 = own.bleedLeft >= 0.0f ? str::format(english ? "Bleeding out: " : "Sangrando: ", clock(own.bleedLeft)) : std::string();
    std::string who = !own.friendName.empty() ? own.friendName : std::string(english ? "Your friend" : "Seu amigo");
    std::string line3 = bar >= 0 ? (english ? who + " is reviving you" : who + u8" está te levantando")
                                 : std::string(english ? "Friend: hold A near you" : u8"Amigo: segure A perto de você");
    std::string key = str::format(line2, "|", line3, "|", bar, "|", english ? 1 : 0);

    if (m_down.drawn != key) {
      float w = float(DownWidth), h = float(DownHeight);
      m_downList.clear();
      m_downList.fillRoundedRect(8.0f, 8.0f, w - 8.0f, h - 8.0f, 0.12f * h, DownPlate);
      m_downList.drawTextBlock(*font, oneByte(english ? "YOU ARE DOWN" : u8"VOCÊ CAIU"), 0.5f * w, 0.17f * h, w - 48.0f, 2.0f, 0.8f, 1, DownText);

      if (!line2.empty())
        m_downList.drawTextBlock(*font, oneByte(line2), 0.5f * w, 0.4f * h, w - 48.0f, 1.6f, 0.7f, 1, hud);

      m_downList.drawTextBlock(*font, oneByte(line3), 0.5f * w, 0.62f * h, w - 48.0f, 1.2f, 0.6f, 1, hud.faded(0.9f));

      if (bar >= 0) {
        float left = 40.0f, right = w - 40.0f, top = 0.76f * h, bottom = 0.88f * h;
        m_downList.fillRoundedRect(left, top, right, bottom, 0.5f * (bottom - top), BarBack);

        if (bar > 0)
          m_downList.fillRoundedRect(left, top, left + (right - left) * float(bar) / 50.0f, bottom, 0.5f * (bottom - top), BarFill);
      }

      if (!paint(m_down, m_downList, key))
        return;
    }

    // 1.1 m ahead along the head's heading, 20 cm under the eyes
    VrPose pose = vrComputePanelPose(head, 1.1f);
    pose.position.y -= 0.2f;
    m_down.panel->show(pose, 0.42f);
  }


  void VrNetTags::hide() {
    for (Plate& plate : m_tags)
      plate.panel->hide();

    m_down.panel->hide();
  }

}
