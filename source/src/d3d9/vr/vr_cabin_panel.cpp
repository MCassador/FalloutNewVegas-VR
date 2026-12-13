#include <algorithm>
#include <cmath>

#include "../../util/log/log.h"

#include "vr_cabin_layout.h"
#include "vr_cabin_panel.h"
#include "vr_menu_capture.h"
#include "vr_titan_map.h"

namespace dxvk {

  namespace {

    constexpr float Pi = 3.14159265f;
    constexpr const char* FacePicture = "XRocket\\FNVVR\\dash_face.dds";

    // Full scale of the dials
    constexpr float SpeedFull    = 120.0f;     // km/h; flat out it does about 60, with the boosters more
    constexpr float AltitudeFull = 500.0f;     // m
    constexpr float ClimbFull    = 8.0f;       // m/s, each way
    constexpr float PitchEdge    = 40.0f;      // degrees: the horizon at the dial's edge
    constexpr float RadarRange   = 200.0f;     // m

    const VrColour White  = { 0.94f, 0.94f, 0.88f, 1.0f };
    const VrColour Dark   = { 0.16f, 0.17f, 0.18f, 1.0f };
    const VrColour Yellow = { 0.96f, 0.82f, 0.22f, 1.0f };
    const VrColour Amber  = { 0.95f, 0.66f, 0.18f, 1.0f };
    const VrColour Green  = { 0.24f, 0.86f, 0.46f, 1.0f };
    const VrColour Red    = { 0.95f, 0.26f, 0.18f, 1.0f };
    const VrColour Sky    = { 0.24f, 0.46f, 0.76f, 1.0f };
    const VrColour Ground = { 0.46f, 0.32f, 0.17f, 1.0f };

    void thickLine(VrPaintList& list, float x0, float y0, float x1, float y1, float width, const VrColour& colour) {
      float dx = x1 - x0, dy = y1 - y0;
      float l  = std::sqrt(dx * dx + dy * dy);

      if (l < 1e-3f)
        return;

      float nx = -dy / l * width * 0.5f, ny = dx / l * width * 0.5f;
      list.fillTriangle(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, colour);
      list.fillTriangle(x0 + nx, y0 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, colour);
    }

    void needle(VrPaintList& list, const float* dial, float degrees, const VrColour& colour) {
      float a  = degrees * Pi / 180.0f;
      float dx = std::sin(a), dy = -std::cos(a);
      float cx = dial[0], cy = dial[1], r = dial[2];
      float w  = r * 0.05f;
      float tipX  = cx + dx * r * 0.86f, tipY  = cy + dy * r * 0.86f;
      float tailX = cx - dx * r * 0.18f, tailY = cy - dy * r * 0.18f;
      list.fillTriangle(tailX - dy * w, tailY + dx * w, tailX + dy * w, tailY - dx * w, tipX, tipY, colour);
      list.fillSector(cx, cy, 0.0f, r * 0.10f, 0.0f, 2.0f * Pi, Dark);
    }

    void dialValue(VrPaintList& list, const float* dial, float share, const VrColour& colour) {
      share = std::clamp(share, 0.0f, 1.0f);
      needle(list, dial, dial[3] + (dial[4] - dial[3]) * share, colour);
    }

    void paintAttitude(VrPaintList& list, const float* dial, float pitch, float roll) {
      float cx = dial[0], cy = dial[1], r = dial[2] - 1.0f;
      list.fillSector(cx, cy, 0.0f, r, 0.0f, 2.0f * Pi, Sky);

      // The ground on the side the horizon's normal points to: the nose up moves it down, the right wing down turns it left
      float phi = roll * Pi / 180.0f;
      float nx  = std::sin(phi), ny = std::cos(phi);
      float k   = r / PitchEdge;
      float d   = std::clamp(pitch * k, -r, r);
      float ang = std::atan2(ny, nx);
      float half = std::acos(std::clamp(d / r, -1.0f, 1.0f));
      float mx  = cx + nx * d, my = cy + ny * d;
      constexpr uint32_t Steps = 28;

      for (uint32_t i = 0; i < Steps; i++) {
        float a0 = ang - half + 2.0f * half * float(i) / float(Steps);
        float a1 = ang - half + 2.0f * half * float(i + 1) / float(Steps);
        list.fillTriangle(mx, my, cx + std::cos(a0) * r, cy + std::sin(a0) * r, cx + std::cos(a1) * r, cy + std::sin(a1) * r, Ground);
      }

      // The ladder, each 10 degrees, within the dial
      float tx = ny, ty = -nx;   // along the horizon

      for (int32_t p = -30; p <= 30; p += 10) {
        float along = d - float(p) * k;
        float half2 = (p == 0 ? 0.92f : (p % 20 == 0 ? 0.32f : 0.2f)) * r;
        float room  = std::sqrt(std::max(0.0f, r * r - along * along));
        half2 = std::min(half2, room * 0.96f);

        if (half2 <= 1.0f)
          continue;

        float lx = cx + nx * along, ly = cy + ny * along;
        thickLine(list, lx - tx * half2, ly - ty * half2, lx + tx * half2, ly + ty * half2, p == 0 ? r * 0.035f : r * 0.018f, White);
      }

      // The aircraft, fixed
      list.fillRect(cx - r * 0.55f, cy - r * 0.025f, cx - r * 0.16f, cy + r * 0.025f, Yellow);
      list.fillRect(cx + r * 0.16f, cy - r * 0.025f, cx + r * 0.55f, cy + r * 0.025f, Yellow);
      list.fillSector(cx, cy, 0.0f, r * 0.04f, 0.0f, 2.0f * Pi, Yellow);
    }

    const char* weaponName(int32_t weapon) {
      switch (weapon) {
        case 1:  return "70MM";
        case 2:  return "20MM GATLING";
        case 0:  return "SEM ARMA";
        default: return "ARMA EXTRA";
      }
    }

    const char* landingName(int32_t landing) {
      switch (landing) {
        case 1:
        case 2:  return "POUSANDO";
        case 3:  return "NO CHAO";
        default: return "EM VOO";
      }
    }

  }


  VrCabinPanel::VrCabinPanel(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
  : m_painter(painter),
    m_panel(painter, backend, VrPanelId::TitanMap),
    m_list(uint32_t(VrCabinLayout::ImageWidth), uint32_t(VrCabinLayout::ImageHeight)),
    m_images(images) { }


  VrCabinPanel::~VrCabinPanel() {
    vrSetCabinPanelTexture(nullptr);
  }


  void VrCabinPanel::hide() {
    vrSetCabinPanelTexture(nullptr);
  }


  void VrCabinPanel::draw(const VrCabinView& view) {
    if (m_failed)
      return;

    using namespace VrCabinLayout;
    VrPaintList& list = m_list;
    list.clear();

    if (const VrImage* face = m_images.picture(FacePicture))
      list.drawImage(*face, VrPaintImageUse::Picture, 0.0f, 0.0f, ImageWidth, ImageHeight, 0.0f, 0.0f, 1.0f, 1.0f, { 1.0f, 1.0f, 1.0f, 1.0f });
    else
      list.fillRect(0.0f, 0.0f, ImageWidth, ImageHeight, { 0.3f, 0.31f, 0.33f, 1.0f });

    // What he flies by
    paintAttitude(list, DialAttitude, view.pitch, view.roll);
    dialValue(list, DialSpeed, view.speed * 3.6f / SpeedFull, White);
    dialValue(list, DialAltitude, view.altitude / AltitudeFull, White);
    dialValue(list, DialThrottle, view.throttle, Amber);
    dialValue(list, DialVspeed, 0.5f + 0.5f * view.climb / ClimbFull, White);
    needle(list, DialCompass, view.heading, Yellow);

    const VrColour hud = Green;
    const VrPaintFont* font = m_images.font();

    // The radar: ahead is up
    {
      const float* s = ScreenRadar;
      float cx = s[0] + s[2] * 0.5f, cy = s[1] + s[3] * 0.5f, r = std::min(s[2], s[3]) * 0.5f - 6.0f;
      m_sweep = std::fmod(m_sweep + 0.05f, 2.0f * Pi);
      list.fillSector(cx, cy, 0.0f, r, m_sweep, m_sweep + 0.55f, hud.faded(0.28f));

      for (float k : { 0.33f, 0.66f, 1.0f })
        list.fillSector(cx, cy, r * k - 1.5f, r * k + 1.0f, 0.0f, 2.0f * Pi, hud.faded(0.55f));

      list.fillRect(cx - r, cy - 0.8f, cx + r, cy + 0.8f, hud.faded(0.3f));
      list.fillRect(cx - 0.8f, cy - r, cx + 0.8f, cy + r, hud.faded(0.3f));

      for (const VrCabinContact& contact : view.contacts) {
        float x = contact.x / RadarRange, y = contact.y / RadarRange;
        float l = std::sqrt(x * x + y * y);

        if (l > 1.0f) {
          x /= l;
          y /= l;
        }

        list.fillSector(cx + x * r, cy - y * r, 0.0f, 7.0f, 0.0f, 2.0f * Pi, contact.hostile ? Red : Green);
      }

      list.fillTriangle(cx, cy - 11.0f, cx - 8.0f, cy + 8.0f, cx + 8.0f, cy + 8.0f, White);

      if (font)
        list.drawTextBlock(*font, str::format(int32_t(RadarRange), " M"), cx, s[1] + s[3] - 18.0f, s[2], 1.0f, 0.7f, 1, hud.faded(0.8f));
    }

    // The state, as a list
    if (font) {
      const float* s = ScreenStatus;
      float cx = s[0] + s[2] * 0.5f, line = s[3] / 6.0f, y = s[1] + line * 0.55f;
      const float wide = s[2] * 0.96f;

      list.drawTextBlock(*font, "ARMA", cx, y, wide, 0.95f, 0.6f, 1, hud.faded(0.7f));
      y += line;
      list.drawTextBlock(*font, weaponName(view.weapon), cx, y, wide, 1.05f, 0.6f, 1, hud);
      y += line;
      list.drawTextBlock(*font, str::format("MUNICAO ", int32_t(view.ammo * 100.0f + 0.5f), "%"), cx, y, wide, 0.95f, 0.6f, 1, view.ammo < 0.15f ? Red : hud);
      y += line;
      list.drawTextBlock(*font, view.light ? "HOLOFOTE LIGADO" : "HOLOFOTE DESL.", cx, y, wide, 0.9f, 0.6f, 1, view.light ? Yellow : hud.faded(0.6f));
      y += line;
      list.drawTextBlock(*font, landingName(view.landing), cx, y, wide, 1.05f, 0.6f, 1, view.landing ? Amber : hud);
      y += line;
      list.drawTextBlock(*font, str::format(int32_t(view.altitude + 0.5f), " M  ", int32_t(view.speed * 3.6f + 0.5f), " KM/H"), cx, y, wide, 0.9f, 0.6f, 1, hud);
    }

    // The bars
    auto bar = [&] (const float* b, float share, const VrColour& colour) {
      share = std::clamp(share, 0.0f, 1.0f);
      list.fillRect(b[0] + 2.0f, b[1] + b[3] * (1.0f - share), b[0] + b[2] - 2.0f, b[1] + b[3] - 2.0f, share < 0.2f ? Red : colour);
    };
    bar(BarHull, view.hull, Green);
    bar(BarFuel, view.fuel, Amber);

    // The buttons: lit under a hand or when what they do is on
    uint32_t index = 0;

    for (const Button& button : Buttons) {
      bool on = (view.light && std::string(button.name) == "light") || (view.hud && std::string(button.name) == "hud")
             || (view.landing != 0 && std::string(button.name) == "land");

      if (int32_t(index) == view.pressed)
        list.fillRoundedRect(button.x + 2.0f, button.y + 2.0f, button.x + button.w - 2.0f, button.y + button.h - 2.0f, 5.0f, Amber.faded(0.55f));
      else if (int32_t(index) == view.hovered)
        list.fillRoundedRect(button.x + 2.0f, button.y + 2.0f, button.x + button.w - 2.0f, button.y + button.h - 2.0f, 5.0f, White.faded(0.22f));

      if (on)
        list.fillRect(button.x + button.w * 0.3f, button.y + button.h - 8.0f, button.x + button.w * 0.7f, button.y + button.h - 4.0f, Green);

      index++;
    }

    if (!m_panel.paint(list)) {
      Logger::err("VR: Aircraft: the Vertibird's panel could not be drawn, it stays blank");
      m_failed = true;
      hide();
      return;
    }

    IDirect3DDevice9* device = m_painter.device();
    IDirect3DTexture9* drawn = m_panel.texture();

    // As it was drawn, once a session, beside the game's executable: to tell what is drawn from what is shown
    if (drawn && !m_saved) {
      vrSavePanelImage(device, drawn, "fnvvr_cabin_panel.bmp");
      m_saved = true;
    }

    if (m_mipmapped == nullptr && drawn && FAILED(device->CreateTexture(uint32_t(ImageWidth), uint32_t(ImageHeight), 0,
        D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &m_mipmapped, nullptr)))
      m_mipmapped = nullptr;

    Com<IDirect3DSurface9> source;
    Com<IDirect3DSurface9> target;

    if (m_mipmapped != nullptr && drawn && SUCCEEDED(drawn->GetSurfaceLevel(0, &source))
     && SUCCEEDED(m_mipmapped->GetSurfaceLevel(0, &target))
     && SUCCEEDED(device->StretchRect(source.ptr(), nullptr, target.ptr(), nullptr, D3DTEXF_NONE))) {
      for (DWORD level = 1; level < m_mipmapped->GetLevelCount(); level++) {
        Com<IDirect3DSurface9> larger;
        Com<IDirect3DSurface9> smaller;

        if (FAILED(m_mipmapped->GetSurfaceLevel(level - 1, &larger)) || FAILED(m_mipmapped->GetSurfaceLevel(level, &smaller))
         || FAILED(device->StretchRect(larger.ptr(), nullptr, smaller.ptr(), nullptr, D3DTEXF_LINEAR)))
          break;
      }

      vrSetCabinPanelTexture(m_mipmapped.ptr());
    } else {
      vrSetCabinPanelTexture(drawn);
    }

    if (!m_logged) {
      Logger::info(str::format("VR: Aircraft: the Vertibird's panel is drawn, its plate ", m_images.picture(FacePicture) ? "read" : "missing, grey instead",
        ", ", font ? "with" : "without", " letters"));
      m_logged = true;
    }
  }

}
