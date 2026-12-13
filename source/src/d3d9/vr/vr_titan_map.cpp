#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>

#include <windows.h>

#include "../../util/log/log.h"

#include "vr_menu_capture.h"
#include "vr_titan_map.h"

namespace dxvk {

  namespace {

    const VrColour Screen = { 0.01f, 0.025f, 0.02f, 1.0f };
    const VrColour Shadow = { 0.0f, 0.0f, 0.0f, 0.85f };

    // The Pip-Boy's tiles' size in its rendered menu
    constexpr uint32_t PipBoyMenuWidth  = 1024;
    constexpr uint32_t PipBoyMenuHeight = 768;

    // The map's brightness in the HUD's colour, and the screen's lines
    constexpr float MapBrightness = 1.15f;

    // The game's marker types drawn larger: cities and settlements
    constexpr uint32_t MarkerCity       = 1;
    constexpr uint32_t MarkerSettlement = 2;


    void paintFrame(VrPaintList& list, const VrColour& colour) {
      float width  = float(list.width());
      float height = float(list.height());

      // Its frame with Titanfall's corners (no screen lines: smaller in the cockpit, they made a moire)

      float t = 0.012f * height;
      float l = 0.14f * height;
      list.fillRect(0.0f, 0.0f, width, t, colour.faded(0.5f));
      list.fillRect(0.0f, height - t, width, height, colour.faded(0.5f));
      list.fillRect(0.0f, 0.0f, t, height, colour.faded(0.5f));
      list.fillRect(width - t, 0.0f, width, height, colour.faded(0.5f));

      float b = 2.5f * t;
      list.fillRect(0.0f, 0.0f, l, b, colour);
      list.fillRect(0.0f, 0.0f, b, l, colour);
      list.fillRect(width - l, 0.0f, width, b, colour);
      list.fillRect(width - b, 0.0f, width, l, colour);
      list.fillRect(0.0f, height - b, l, height, colour);
      list.fillRect(0.0f, height - l, b, height, colour);
      list.fillRect(width - l, height - b, width, height, colour);
      list.fillRect(width - b, height - l, width, height, colour);
    }

  }


  namespace {

    void paintPilot(VrPaintList& list, float px, float py, float fx, float fy, float a, const VrColour& colour) {
      float rx = -fy;
      float ry = fx;
      const VrColour white = { 1.0f, 1.0f, 1.0f, 1.0f };

      list.fillSector(px, py, 0.0f, 1.6f * a, 0.0f, 6.2832f, colour.faded(0.25f));
      list.fillTriangle(px + fx * 1.5f * a, py + fy * 1.5f * a, px - fx * a + rx * a, py - fy * a + ry * a,
        px - fx * a - rx * a, py - fy * a - ry * a, Shadow);
      list.fillTriangle(px + fx * 1.2f * a, py + fy * 1.2f * a, px - fx * 0.75f * a + rx * 0.75f * a,
        py - fy * 0.75f * a + ry * 0.75f * a, px - fx * 0.35f * a, py - fy * 0.35f * a, white);
      list.fillTriangle(px + fx * 1.2f * a, py + fy * 1.2f * a, px - fx * 0.35f * a, py - fy * 0.35f * a,
        px - fx * 0.75f * a - rx * 0.75f * a, py - fy * 0.75f * a - ry * 0.75f * a, white);
    }

    void paintMovingMap(VrPaintList& list, const VrTitanMapView& view, const VrImage* map, const VrColour& colour, const VrPaintFont* font) {
      float width  = float(list.width());
      float height = float(list.height());
      const float k = VrTitanMapLayout::Unit;

      list.fillRect(0.0f, 0.0f, width, height, { 0.0f, 0.0f, 0.0f, 1.0f });

      if (view.hasMap && map) {
        float spanV = std::clamp(view.span, 0.04f, 1.0f);
        float spanU = spanV * width / height;
        // Round the pilot, as far as the map goes
        float cu = spanU < 1.0f ? std::clamp(view.u, spanU * 0.5f, 1.0f - spanU * 0.5f) : 0.5f;
        float cv = spanV < 1.0f ? std::clamp(view.v, spanV * 0.5f, 1.0f - spanV * 0.5f) : 0.5f;
        float u0 = cu - spanU * 0.5f, v0 = cv - spanV * 0.5f;
        auto  toX = [=] (float u) { return (u - u0) / spanU * width; };
        auto  toY = [=] (float v) { return (v - v0) / spanV * height; };
        float iu0 = std::max(u0, 0.0f), iu1 = std::min(u0 + spanU, 1.0f);
        float iv0 = std::max(v0, 0.0f), iv1 = std::min(v0 + spanV, 1.0f);
        VrColour tint = { std::min(colour.r * MapBrightness, 1.0f), std::min(colour.g * MapBrightness, 1.0f),
                          std::min(colour.b * MapBrightness, 1.0f), 1.0f };

        list.drawImage(*map, VrPaintImageUse::Picture, toX(iu0), toY(iv0), toX(iu1), toY(iv1), iu0, iv0, iu1, iv1, tint);

        // The places found, named when the view is near enough
        uint32_t named = 0;

        for (const VrTitanMapMarker& marker : view.markers) {
          float mx = toX(marker.u), my = toY(marker.v);

          if (mx < 0.0f || mx > width || my < 0.0f || my > height)
            continue;

          float r = (marker.type == MarkerCity ? 5.5f : marker.type == MarkerSettlement ? 4.5f : 3.5f) * k;
          list.fillRect(mx - r - k, my - r - k, mx + r + k, my + r + k, Shadow);
          list.fillRect(mx - r, my - r, mx + r, my + r, marker.travel ? colour : colour.faded(0.6f));

          if (font && spanV < 0.6f && named < 16 && !marker.name.empty()) {
            list.drawText(*font, marker.name, mx + r + 3.0f * k + 1.0f, my + 4.0f * k + 1.0f, 1.25f * k, Shadow);
            list.drawText(*font, marker.name, mx + r + 3.0f * k, my + 4.0f * k, 1.25f * k, colour);
            named++;
          }
        }

        paintPilot(list, toX(view.u), toY(view.v), view.forwardX, -view.forwardY, 15.0f * k, colour);

        if (font && view.metres > 1.0f) {
          // North, and how far a bar is
          list.fillRect(width * 0.5f - 34.0f * k, 4.0f * k, width * 0.5f + 34.0f * k, 34.0f * k, Shadow);
          list.drawTextBlock(*font, "N", width * 0.5f, 20.0f * k, 60.0f * k, 1.7f * k, 0.8f, 1, colour);

          float perMetre = height / (view.metres * spanV);
          float length   = 100.0f;

          for (float option : { 200.0f, 500.0f, 1000.0f, 2000.0f, 5000.0f, 10000.0f }) {
            if (option * perMetre < 150.0f * k)
              length = option;
          }

          float bar = length * perMetre;
          float x1  = width - 16.0f * k, y1 = height - 16.0f * k;
          list.fillRect(x1 - bar - 8.0f * k, y1 - 34.0f * k, x1 + 6.0f * k, y1 + 8.0f * k, Shadow);
          list.fillRect(x1 - bar, y1 - 4.0f * k, x1, y1, colour);
          list.fillRect(x1 - bar, y1 - 12.0f * k, x1 - bar + 3.0f * k, y1, colour);
          list.fillRect(x1 - 3.0f * k, y1 - 12.0f * k, x1, y1, colour);
          std::string label = length >= 1000.0f ? str::format(int32_t(length / 1000.0f), " KM") : str::format(int32_t(length), " M");
          list.drawTextBlock(*font, label, x1 - bar * 0.5f, y1 - 22.0f * k, bar + 40.0f * k, 1.25f * k, 0.8f, 1, colour);
        }
      } else if (font) {
        list.drawTextBlock(*font, view.hasMap ? "MAPA NAO LIDO" : "SEM MAPA AQUI", width * 0.5f, height * 0.5f, 0.8f * width, 3.0f * k, 1.0f, 1, colour.faded(0.8f));
      }

      if (font && !view.nearby.empty()) {
        float y = height - 26.0f * k;
        float wide = VrPaintList::measureText(*font, view.nearby, 1.6f * k) + 24.0f * k;
        list.fillRect(12.0f * k, y - 20.0f * k, 12.0f * k + wide, y + 20.0f * k, Shadow);
        list.drawText(*font, view.nearby, 24.0f * k, y + 8.0f * k, 1.6f * k, colour);
      }

      if (view.pointed) {
        float cx = view.pointU * width, cy = view.pointV * height;
        const VrColour white = { 1.0f, 1.0f, 1.0f, 1.0f };

        if (font) {
          list.fillRect(width * 0.5f - 120.0f * k, height - 44.0f * k, width * 0.5f + 120.0f * k, height - 8.0f * k, Shadow);
          list.drawTextBlock(*font, "GATILHO: ABRIR PIP-BOY", width * 0.5f, height - 26.0f * k, 230.0f * k, 1.25f * k, 0.8f, 1, white);
        }

        list.fillSector(cx, cy, 9.0f * k, 13.0f * k, 0.0f, 6.2832f, Shadow);
        list.fillSector(cx, cy, 10.0f * k, 12.0f * k, 0.0f, 6.2832f, white);
        list.fillSector(cx, cy, 0.0f, 3.0f * k, 0.0f, 6.2832f, white);
      }

      paintFrame(list, colour);
    }

  }


  void vrPaintTitanMap(VrPaintList& list, const VrTitanMapView& view, const VrImage* map,
      const VrColour& colour, const VrPaintFont* font) {
    float width  = float(list.width());
    float height = float(list.height());

    list.clear();
    list.fillRect(0.0f, 0.0f, width, height, Screen);

    if (view.moving && !view.menu) {
      paintMovingMap(list, view, map, colour, font);
      return;
    }

    // The Pip-Boy open here: its screen in the middle, what the hands do with it on the sides
    if (view.menu) {
      float l = VrTitanMapLayout::MenuLeft;
      float t = VrTitanMapLayout::MenuTop;
      float r = l + VrTitanMapLayout::MenuWidth;
      float b = t + VrTitanMapLayout::MenuHeight;

      const float k = VrTitanMapLayout::Unit;
      list.fillRect(l - 4.0f * k, t - 4.0f * k, r + 4.0f * k, b + 4.0f * k, colour.faded(0.35f));
      list.fillRect(l, t, r, b, { 0.0f, 0.0f, 0.0f, 1.0f });
      list.setBlend(VrPaintBlend::Add);
      list.drawImage(*view.menu, VrPaintImageUse::Picture, l, t, r, b, 0.0f, 0.0f, 1.0f, 1.0f, { 1.0f, 1.0f, 1.0f, 1.0f });
      list.setBlend(VrPaintBlend::Over);

      if (font) {
        float side = 0.5f * l;
        list.drawTextBlock(*font, "CLICAR", side, 0.22f * height, 0.9f * l, 1.8f * k, 0.8f, 1, colour);
        list.drawTextBlock(*font, "GATILHO", side, 0.42f * height, 0.9f * l, 1.5f * k, 0.8f, 1, colour.faded(0.85f));
        list.drawTextBlock(*font, "ZOOM", width - side, 0.22f * height, 0.9f * l, 1.8f * k, 0.8f, 1, colour);
        list.drawTextBlock(*font, "ANALOGICO", width - side, 0.42f * height, 0.9f * l, 1.5f * k, 0.8f, 1, colour.faded(0.85f));
        list.drawTextBlock(*font, "FECHAR", side, 0.70f * height, 0.9f * l, 1.8f * k, 0.8f, 1, colour);
        list.drawTextBlock(*font, "B", side, 0.86f * height, 0.9f * l, 1.8f * k, 0.8f, 1, colour.faded(0.85f));
      }

      paintFrame(list, colour);
      return;
    }

    // The world map whole, square, north up, between the side bars
    float s  = VrTitanMapLayout::MapSize;
    float x0 = VrTitanMapLayout::MapLeft;
    float y0 = VrTitanMapLayout::MapMargin;
    VrColour tint = { std::min(colour.r * MapBrightness, 1.0f), std::min(colour.g * MapBrightness, 1.0f),
                      std::min(colour.b * MapBrightness, 1.0f), 1.0f };

    const float k = VrTitanMapLayout::Unit;
    list.fillRect(x0 - 3.0f * k, y0 - 3.0f * k, x0 + s + 3.0f * k, y0 + s + 3.0f * k, colour.faded(0.35f));
    list.fillRect(x0, y0, x0 + s, y0 + s, { 0.0f, 0.0f, 0.0f, 1.0f });

    if (view.hasMap && map) {
      list.drawImage(*map, VrPaintImageUse::Picture, x0, y0, x0 + s, y0 + s, 0.0f, 0.0f, 1.0f, 1.0f, tint);

      // The places found, as small squares, the towns larger
      for (const VrTitanMapMarker& marker : view.markers) {
        float mx = x0 + marker.u * s;
        float my = y0 + marker.v * s;
        float r  = (marker.type == MarkerCity ? 4.5f : marker.type == MarkerSettlement ? 3.5f : 2.5f) * k;
        list.fillRect(mx - r - k, my - r - k, mx + r + k, my + r + k, Shadow);
        list.fillRect(mx - r, my - r, mx + r, my + r, marker.travel ? colour : colour.faded(0.6f));
      }

      // The pilot: an arrow the way the cockpit faces (north up the screen)
      paintPilot(list, x0 + std::clamp(view.u, 0.0f, 1.0f) * s, y0 + std::clamp(view.v, 0.0f, 1.0f) * s, view.forwardX, -view.forwardY, 11.0f * k, colour);
    } else if (font) {
      list.drawTextBlock(*font, "SEM MAPA", x0 + 0.5f * s, y0 + 0.5f * s, 0.8f * s, 1.2f, 0.6f, 1, colour.faded(0.8f));
    }

    // The side bars: where the pilot is, and how the Pip-Boy opens here (brighter while the left hand points)
    if (font) {
      float left  = 0.5f * x0;
      float right = width - 0.5f * x0;
      float wide  = 0.86f * x0;
      VrColour hint = view.pointed ? colour : colour.faded(0.7f);

      list.drawTextBlock(*font, "MAPA", left, 0.13f * height, wide, 1.9f * k, 0.8f, 1, colour);
      list.drawTextBlock(*font, view.hasMap ? "MOJAVE" : "INTERIOR", left, 0.28f * height, wide, 1.5f * k, 0.8f, 1,
        colour.faded(0.8f));

      if (!view.nearby.empty()) {
        list.drawTextBlock(*font, "PERTO DE", left, 0.52f * height, wide, 1.4f * k, 0.8f, 1, colour.faded(0.7f));
        list.drawTextBlock(*font, view.nearby, left, 0.70f * height, wide, 1.5f * k, 0.8f, 2, colour);
      }

      list.drawTextBlock(*font, "ABRIR", right, 0.13f * height, wide, 1.9f * k, 0.8f, 1, colour);
      list.drawTextBlock(*font, "APONTE", right, 0.34f * height, wide, 1.5f * k, 0.8f, 1, hint);
      list.drawTextBlock(*font, "E APERTE", right, 0.48f * height, wide, 1.5f * k, 0.8f, 1, hint);
      list.drawTextBlock(*font, "O GATILHO", right, 0.62f * height, wide, 1.5f * k, 0.8f, 1, hint);
      list.drawTextBlock(*font, "VIAGEM RAPIDA", right, 0.84f * height, wide, 1.3f * k, 0.8f, 1, colour.faded(0.7f));
    }

    // Where the left hand points: a ring and a dot, as the game's cursor
    if (view.pointed) {
      float cx = view.pointU * width;
      float cy = view.pointV * height;

      list.fillRect(0.0f, 0.0f, width, height, colour.faded(0.06f));
      const float k = VrTitanMapLayout::Unit;
      list.fillSector(cx, cy, 9.0f * k, 13.0f * k, 0.0f, 6.2832f, Shadow);
      list.fillSector(cx, cy, 10.0f * k, 12.0f * k, 0.0f, 6.2832f, { 1.0f, 1.0f, 1.0f, 1.0f });
      list.fillSector(cx, cy, 0.0f, 3.0f * k, 0.0f, 6.2832f, { 1.0f, 1.0f, 1.0f, 1.0f });
    }

    paintFrame(list, colour);
  }


  VrTitanMap::VrTitanMap(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
  : m_painter(painter),
    m_panel(painter, backend, VrPanelId::TitanMap),
    m_list(VrTitanMapLayout::ImageWidth, VrTitanMapLayout::ImageHeight),
    m_front(painter, backend, VrPanelId::PipBoyFront),
    m_frontList(1024, 768),
    m_images(images) { }


  VrTitanMap::~VrTitanMap() {
    vrSetTitanMapTexture(nullptr);
    captureMenu(false);
  }


  void VrTitanMap::draw(const VrTitanMapView& view) {
    if (m_failed)
      return;

    const VrImage* map = nullptr;

    // 08/11: the moving map shows its picture larger: of the Mojave our own, sharper, if the cabin brought it
    if (view.hasMap && view.moving) {
      std::string lower = view.texture;
      std::transform(lower.begin(), lower.end(), lower.begin(), [] (unsigned char c) { return char(std::tolower(c)); });

      if (lower.find("wasteland_nv") != std::string::npos)
        map = m_images.picture("XRocket\\FNVVR\\map_mojave.dds");
    }

    if (view.hasMap && !map)
      map = m_images.picture(view.texture);

    vrPaintTitanMap(m_list, view, map, view.hasColour ? view.colour : VrGameImages::hudColour(), m_images.font());

    if (!m_panel.paint(m_list)) {
      Logger::err("VR: Titan: failed to draw the map screen, it is not shown");
      m_failed = true;
      hide();
      return;
    }

    // The cockpit's TitanMapScreen samples this image instead of its blank texture, with its mipmaps: it is drawn
    // far smaller than its pixels
    IDirect3DDevice9* device = m_painter.device();
    IDirect3DTexture9* drawn = m_panel.texture();

    // 25/10 (letters broken up in the cockpit): the image as drawn is saved once a session, with a map and with the
    // Pip-Boy, to <game>\fnvvr_titan_map.bmp and fnvvr_titan_menu.bmp
    if (drawn && ((!m_savedMap && !view.menu && map) || (!m_savedMenu && view.menu))) {
      vrSavePanelImage(device, drawn, view.menu ? "fnvvr_titan_menu.bmp" : "fnvvr_titan_map.bmp");
      (view.menu ? m_savedMenu : m_savedMap) = true;
    }

    if (m_mipmapped == nullptr && drawn && FAILED(device->CreateTexture(VrTitanMapLayout::ImageWidth,
        VrTitanMapLayout::ImageHeight, 0, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
        D3DPOOL_DEFAULT, &m_mipmapped, nullptr))) {
      m_mipmapped = nullptr;

      if (!m_loggedMips)
        Logger::warn("VR: Titan: the map screen's mipmapped copy could not be made, it is drawn without");

      m_loggedMips = true;
    }

    Com<IDirect3DSurface9> source;
    Com<IDirect3DSurface9> target;

    if (m_mipmapped != nullptr && drawn && SUCCEEDED(drawn->GetSurfaceLevel(0, &source))
     && SUCCEEDED(m_mipmapped->GetSurfaceLevel(0, &target))
     && SUCCEEDED(device->StretchRect(source.ptr(), nullptr, target.ptr(), nullptr, D3DTEXF_NONE))) {
      // Each smaller level from the one above, halved with a linear filter (2 x 2 texels averaged)
      for (DWORD level = 1; level < m_mipmapped->GetLevelCount(); level++) {
        Com<IDirect3DSurface9> larger;
        Com<IDirect3DSurface9> smaller;

        if (FAILED(m_mipmapped->GetSurfaceLevel(level - 1, &larger)) || FAILED(m_mipmapped->GetSurfaceLevel(level, &smaller))
         || FAILED(device->StretchRect(larger.ptr(), nullptr, smaller.ptr(), nullptr, D3DTEXF_LINEAR)))
          break;
      }

      vrSetTitanMapTexture(m_mipmapped.ptr());
    } else {
      vrSetTitanMapTexture(drawn);
    }

    if (!m_logged) {
      Logger::info(str::format("VR: Titan: the map screen is drawn on the left console, ",
        map ? "showing '" + view.texture + "'" : std::string("without a map"), ", ", view.markers.size(), " places found"));
      m_logged = true;
    }
  }


  void vrSavePanelImage(IDirect3DDevice9* device, IDirect3DTexture9* texture, const char* name) {
    char exe[MAX_PATH] = { };
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string path = exe;
    path = path.substr(0, path.find_last_of('\\') + 1) + name;

    // 11/11 (plano A: ~150 ms hitches boarding the aircraft): the read back from the GPU and the write cost a frame
    // each boarding (the panels are made again each time). Once a process per image, and not at all while the file
    // is already beside the game (delete it for a new one)
    static std::mutex savedLock;
    static std::unordered_map<std::string, int> saved;
    {
      std::lock_guard<std::mutex> lock(savedLock);

      if (!saved.emplace(path, 1).second)
        return;
    }

    if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
      Logger::info(str::format("VR: Titan: ", name, " is already beside the game: not saved again (no read back, no hitch)"));
      return;
    }

    D3DSURFACE_DESC desc = { };
    Com<IDirect3DSurface9> surface;
    Com<IDirect3DSurface9> copy;
    D3DLOCKED_RECT locked = { };

    if (FAILED(texture->GetSurfaceLevel(0, &surface)) || FAILED(surface->GetDesc(&desc))
     || FAILED(device->CreateOffscreenPlainSurface(desc.Width, desc.Height, desc.Format, D3DPOOL_SYSTEMMEM, &copy, nullptr))
     || FAILED(device->GetRenderTargetData(surface.ptr(), copy.ptr()))
     || FAILED(copy->LockRect(&locked, nullptr, D3DLOCK_READONLY)))
      return;

    // A 32-bit bottom-up BMP
    uint32_t size = desc.Width * desc.Height * 4;
    BITMAPFILEHEADER file = { };
    BITMAPINFOHEADER info = { };
    file.bfType    = 0x4D42;
    file.bfOffBits = sizeof(file) + sizeof(info);
    file.bfSize    = file.bfOffBits + size;
    info.biSize     = sizeof(info);
    info.biWidth    = LONG(desc.Width);
    info.biHeight   = LONG(desc.Height);
    info.biPlanes   = 1;
    info.biBitCount = 32;

    if (FILE* out = std::fopen(path.c_str(), "wb")) {
      std::fwrite(&file, sizeof(file), 1, out);
      std::fwrite(&info, sizeof(info), 1, out);

      for (UINT y = desc.Height; y-- > 0;)
        std::fwrite(static_cast<const uint8_t*>(locked.pBits) + y * locked.Pitch, 4, desc.Width, out);

      std::fclose(out);
      Logger::info(str::format("VR: Titan: the map screen's image was saved to ", path));
    }

    copy->UnlockRect();
  }


  void VrTitanMap::hide() {
    vrSetTitanMapTexture(nullptr);
  }


  bool VrTitanMap::showFront(const VrPose& pose, float width) {
    if (!m_hasMenu)
      return false;

    float w = float(m_frontList.width());
    float h = float(m_frontList.height());
    float edge = 4.0f;
    VrColour colour = VrGameImages::hudColour().faded(0.6f);

    // The copy is added to black, as on the console: whatever its alpha, the screen is opaque
    m_frontList.clear();
    m_frontList.fillRect(0.0f, 0.0f, w, h, { 0.0f, 0.0f, 0.0f, 1.0f });
    m_frontList.setBlend(VrPaintBlend::Add);
    m_frontList.drawImage(m_menuKey, VrPaintImageUse::Picture, edge, edge, w - edge, h - edge, 0.0f, 0.0f, 1.0f, 1.0f,
      { 1.0f, 1.0f, 1.0f, 1.0f });
    m_frontList.setBlend(VrPaintBlend::Over);
    m_frontList.fillRect(0.0f, 0.0f, w, edge, colour);
    m_frontList.fillRect(0.0f, h - edge, w, h, colour);
    m_frontList.fillRect(0.0f, edge, edge, h - edge, colour);
    m_frontList.fillRect(w - edge, edge, w, h - edge, colour);

    if (!m_front.paint(m_frontList))
      return false;

    return m_front.show(pose, width);
  }


  void VrTitanMap::hideFront() {
    m_front.hide();
  }


  void VrTitanMap::captureMenu(bool capture) {
    if (capture == m_capturing)
      return;

    m_capturing = capture;

    if (capture)
      VrMenuCapture::setCopy([this] (IDirect3DSurface9* menu, const RECT& drawn) { copyMenu(menu, drawn); });
    else
      VrMenuCapture::setCopy(VrMenuCapture::CopyFn());
  }


  void VrTitanMap::copyMenu(IDirect3DSurface9* menu, const RECT& drawn) {
    D3DSURFACE_DESC desc = { };

    if (!menu || FAILED(menu->GetDesc(&desc)) || !desc.Width || !desc.Height)
      return;

    // Only the part the menu was drawn in: the copy is its size. The Pip-Boy's tiles take at most 1024 x 768 from
    // its top left, however large the target is (it is the screen's size)
    RECT part = drawn;
    part.right  = std::min(part.right,  part.left + LONG(PipBoyMenuWidth));
    part.bottom = std::min(part.bottom, part.top  + LONG(PipBoyMenuHeight));
    m_menuShare = { float(part.right - part.left) / float(std::max(drawn.right - drawn.left, 1L)),
                    float(part.bottom - part.top) / float(std::max(drawn.bottom - drawn.top, 1L)) };
    desc.Width  = UINT(part.right - part.left);
    desc.Height = UINT(part.bottom - part.top);

    IDirect3DDevice9* device = m_painter.device();

    if (m_menuCopy != nullptr && (m_menuKey.width != desc.Width || m_menuKey.height != desc.Height)) {
      m_painter.setExternal(m_menuKey, nullptr);
      m_menuCopy = nullptr;
      m_hasMenu  = false;
    }

    if (m_menuCopy == nullptr && FAILED(device->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET,
        D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &m_menuCopy, nullptr))) {
      m_menuCopy = nullptr;
      return;
    }

    Com<IDirect3DSurface9> target;

    if (FAILED(m_menuCopy->GetSurfaceLevel(0, &target))
     || FAILED(device->StretchRect(menu, &part, target.ptr(), nullptr, D3DTEXF_LINEAR))) {
      if (!m_loggedCopy)
        Logger::warn("VR: Titan: the Pip-Boy's menu could not be copied to the console");

      m_loggedCopy = true;
      return;
    }

    m_menuKey.width  = desc.Width;
    m_menuKey.height = desc.Height;
    m_painter.setExternal(m_menuKey, m_menuCopy.ptr());

    if (!m_hasMenu && !m_loggedCopy) {
      Logger::info(str::format("VR: Titan: the Pip-Boy's menu (", desc.Width, "x", desc.Height, ") is copied to the console"));
      m_loggedCopy = true;
    }

    m_hasMenu = true;
  }

}
