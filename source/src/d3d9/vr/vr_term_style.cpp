// 04/12 (user: the vehicle menu and the VR menu in New Vegas Drivables' F10 look): see vr_term_style.h. Drawn with our own paint lists only.
#include <algorithm>
#include <cmath>

#include "vr_math.h"
#include "vr_term_style.h"

namespace dxvk {

  namespace VrTerm {

    const VrColour Bright = { 0.42f, 1.00f, 0.52f, 1.00f };
    const VrColour Text   = { 0.36f, 0.90f, 0.46f, 1.00f };
    const VrColour Dim    = { 0.30f, 0.72f, 0.38f, 0.80f };
    const VrColour Faint  = { 0.30f, 0.80f, 0.40f, 0.30f };
    const VrColour Back   = { 0.010f, 0.045f, 0.020f, 0.86f };
    const VrColour Fill   = { 0.06f, 0.30f, 0.12f, 0.92f };
    const VrColour Hover  = { 0.05f, 0.18f, 0.08f, 0.85f };
    const VrColour Warn   = { 1.00f, 0.50f, 0.32f, 1.00f };

    namespace {

      constexpr float Notch = 22.0f;   // the corners' cut
      constexpr float Line  = 2.0f;    // the border (1 px shimmers in the headset)

      // A thick straight line between two points (two triangles)
      void segment(VrPaintList& list, float x0, float y0, float x1, float y1, float thick, const VrColour& colour) {
        float dx = x1 - x0, dy = y1 - y0, length = std::sqrt(dx * dx + dy * dy);

        if (length < 1e-3f)
          return;

        float nx = -dy / length * 0.5f * thick, ny = dx / length * 0.5f * thick;
        list.fillTriangle(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, colour);
        list.fillTriangle(x0 + nx, y0 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, colour);
      }

      float capitals(const VrPaintFont& font) {
        float a = font.metrics.glyph('A').ascent;
        return a > 1.0f ? a : 20.0f;
      }

    }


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
        } else if ((p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
          // the few three-byte letters the menus use: the middle dot's cousins, the dash, the arrows
          uint32_t cp = ((p[0] & 0x0Fu) << 12) | ((p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
          out += cp == 0x2013 || cp == 0x2014 ? '-' : cp == 0x2192 ? '>' : cp == 0x2190 ? '<' : cp == 0x2022 ? char(0xB7) : '?';
          p += 3;
        } else {
          // a byte already in the code page (the menus' "\xE7" texts)
          out += char(*p++);
        }
      }

      return out;
    }


    std::string upper(std::string text) {
      for (char& c : text) {
        unsigned char u = static_cast<unsigned char>(c);

        if (u >= 'a' && u <= 'z')
          c = char(u - 'a' + 'A');
        else if (u >= 0xE0 && u <= 0xFE && u != 0xF7)
          c = char(u - 0x20);
      }

      return text;
    }


    void frame(VrPaintList& list) {
      float w = float(list.width()), h = float(list.height()), n = Notch;

      // The panel with its corners cut
      list.fillRect(n, 0.0f, w - n, h, Back);
      list.fillRect(0.0f, n, n, h - n, Back);
      list.fillRect(w - n, n, w, h - n, Back);
      list.fillTriangle(0.0f, n, n, 0.0f, n, n, Back);
      list.fillTriangle(w - n, 0.0f, w, n, w - n, n, Back);
      list.fillTriangle(0.0f, h - n, n, h - n, n, h, Back);
      list.fillTriangle(w - n, h - n, w, h - n, w - n, h, Back);

      // Faint scan lines
      const VrColour scan = { 0.35f, 1.0f, 0.5f, 0.035f };

      for (float y = 4.0f; y < h - 4.0f; y += 4.0f) {
        float inset = std::max(2.0f, y < n ? n - y : y > h - n ? y - (h - n) : 2.0f);
        list.fillRect(inset, y, w - inset, y + 1.0f, scan);
      }

      // The border, notched
      float e = 0.5f * Line;
      list.fillRect(n, 0.0f, w - n, Line, Bright);
      list.fillRect(n, h - Line, w - n, h, Bright);
      list.fillRect(0.0f, n, Line, h - n, Bright);
      list.fillRect(w - Line, n, w, h - n, Bright);
      segment(list, e, n, n, e, Line, Bright);
      segment(list, w - n, e, w - e, n, Line, Bright);
      segment(list, e, h - n, n, h - e, Line, Bright);
      segment(list, w - e, h - n, w - n, h - e, Line, Bright);

      // An inner hairline, as the terminal's double frame
      const VrColour inner = Faint;
      list.fillRect(n + 8.0f, 8.0f, w - n - 8.0f, 9.0f, inner);
      list.fillRect(n + 8.0f, h - 9.0f, w - n - 8.0f, h - 8.0f, inner);
    }


    void box(VrPaintList& list, float l, float t, float r, float b, float thick, const VrColour& line, const VrColour& inside) {
      if (inside.a > 0.0f)
        list.fillRect(l, t, r, b, inside);

      list.fillRect(l, t, r, t + thick, line);
      list.fillRect(l, b - thick, r, b, line);
      list.fillRect(l, t + thick, l + thick, b - thick, line);
      list.fillRect(r - thick, t + thick, r, b - thick, line);
    }


    void rule(VrPaintList& list, float l, float r, float y, const VrColour& colour) {
      list.fillRect(l, y, r, y + 2.0f, colour);
    }


    float text(VrPaintList& list, const VrPaintFont& font, const std::string& cp, float x, float cy, float cap, float maxWidth,
               uint32_t align, const VrColour& colour) {
      float a = capitals(font);
      float scale = cap / a;
      float width = VrPaintList::measureText(font, cp, 1.0f);

      if (width <= 0.0f)
        return 0.0f;

      if (maxWidth > 0.0f)
        scale = std::min(scale, maxWidth / width);

      float left = align == 0 ? x : align == 1 ? x - 0.5f * width * scale : x - width * scale;
      list.drawText(font, cp, left, cy + 0.5f * a * scale, scale, colour);
      return width * scale;
    }


    float block(VrPaintList& list, const VrPaintFont& font, const std::string& cp, float l, float t, float cap, float maxWidth,
                uint32_t maxLines, const VrColour& colour) {
      float scale = cap / capitals(font);
      float step = cap * 1.75f;
      float y = t + 0.5f * cap;
      std::vector<std::string> lines;

      // Line breaks of the text kept, each part wrapped
      size_t start = 0;

      while (start <= cp.size()) {
        size_t end = cp.find('\n', start);
        std::string part = cp.substr(start, end == std::string::npos ? std::string::npos : end - start);

        for (const std::string& line : vrWrapText(font, part, scale, maxWidth))
          lines.push_back(line);

        if (end == std::string::npos)
          break;

        start = end + 1;
      }

      for (uint32_t i = 0; i < lines.size() && i < maxLines; i++) {
        std::string line = lines[i];

        if (i + 1 == maxLines && lines.size() > maxLines)
          line += "...";

        text(list, font, line, l, y, cap, maxWidth, 0, colour);
        y += step;
      }

      return y - 0.5f * cap;
    }


    void tab(VrPaintList& list, const VrPaintFont* font, float l, float t, float r, float b, const std::string& label, float cap,
             bool chosen, bool hovered) {
      if (chosen)
        box(list, l, t, r, b, 2.0f, Bright, Fill);
      else if (hovered)
        box(list, l, t, r, b, 2.0f, Faint, Hover);

      if (font)
        text(list, *font, upper(label), 0.5f * (l + r), 0.5f * (t + b), cap, r - l - 16.0f, 1, chosen ? Bright : hovered ? Text : Dim);
    }


    void row(VrPaintList& list, const VrPaintFont* font, float l, float t, float r, float b, const std::string& label,
             const std::string& right, float cap, bool chosen, bool hovered) {
      if (chosen)
        box(list, l, t, r, b, 2.0f, Bright, Fill);
      else if (hovered)
        box(list, l, t, r, b, 1.0f, Faint, Hover);

      if (!font)
        return;

      float middle = 0.5f * (t + b);
      float rightWidth = 0.0f;

      if (!right.empty())
        rightWidth = text(list, *font, right, r - 14.0f, middle, cap * 0.8f, 0.45f * (r - l), 2, chosen ? Bright : Dim);

      text(list, *font, label, l + 16.0f, middle, cap, r - l - 40.0f - rightWidth, 0, chosen ? Bright : Text);
    }


    void stat(VrPaintList& list, const VrPaintFont* font, float l, float t, float r, float b, const std::string& caption,
              const std::string& value, const VrColour& valueColour) {
      box(list, l, t, r, b, 2.0f, Faint, VrColour { 0.0f, 0.0f, 0.0f, 0.35f });

      if (!font)
        return;

      float h = b - t;
      text(list, *font, upper(caption), l + 14.0f, t + 0.30f * h, 0.17f * h, r - l - 28.0f, 0, Dim);
      text(list, *font, value, l + 14.0f, t + 0.68f * h, 0.24f * h, r - l - 28.0f, 0, valueColour);
    }


    void button(VrPaintList& list, const VrPaintFont* font, float l, float t, float r, float b, const std::string& label, float cap,
                bool enabled, bool hovered) {
      const VrColour line = enabled ? Bright : Faint;
      const VrColour inside = enabled && hovered ? VrColour { 0.10f, 0.45f, 0.18f, 0.95f } : enabled ? Fill : VrColour { 0.0f, 0.0f, 0.0f, 0.4f };
      box(list, l, t, r, b, enabled && hovered ? 3.0f : 2.0f, line, inside);

      if (font)
        text(list, *font, upper(label), 0.5f * (l + r), 0.5f * (t + b), cap, r - l - 24.0f, 1, enabled ? Bright : Dim);
    }


    void hints(VrPaintList& list, const VrPaintFont* font, float l, float r, float cy, const std::vector<std::pair<std::string, std::string>>& keys,
               const std::string& footer, float footerY) {
      rule(list, l, r, cy - 30.0f, Faint);

      if (!font)
        return;

      float cap = 17.0f;
      float x = l;
      float room = r - l;
      // Each pair "[KEY] WHAT", spaced evenly when they fit, else squeezed
      std::vector<std::string> parts;
      float total = 0.0f;

      for (const auto& k : keys) {
        parts.push_back("[" + upper(k.first) + "] " + upper(k.second));
        total += VrPaintList::measureText(*font, parts.back(), cap / capitals(*font));
      }

      float gap = keys.size() > 1 ? std::max(24.0f, (room - total) / float(keys.size() - 1)) : 0.0f;
      gap = std::min(gap, 60.0f);
      float squeeze = total + gap * float(keys.size() > 0 ? keys.size() - 1 : 0) > room ? room / (total + gap * float(keys.size() - 1)) : 1.0f;

      for (size_t i = 0; i < parts.size(); i++) {
        // the key bright, its deed dim
        std::string key = upper(keys[i].first);
        float kw = text(list, *font, "[" + key + "]", x, cy, cap * squeeze, 0.0f, 0, Bright);
        float dw = text(list, *font, " " + upper(keys[i].second), x + kw, cy, cap * squeeze, 0.0f, 0, Dim);
        x += kw + dw + gap * squeeze;
      }

      if (!footer.empty())
        text(list, *font, footer, l, footerY, 13.0f, room, 0, Faint.faded(2.4f));
    }


    void scrollBar(VrPaintList& list, float x, float t, float b, uint32_t first, uint32_t shown, uint32_t total) {
      if (total <= shown || total == 0)
        return;

      list.fillRect(x, t, x + 4.0f, b, Faint);
      float h = b - t;
      float top = t + h * float(first) / float(total);
      float bottom = t + h * float(std::min(total, first + shown)) / float(total);
      list.fillRect(x - 2.0f, top, x + 6.0f, bottom, Bright);
    }


    bool hitPanel(const VrPose& aim, const VrPose& pose, float width, uint32_t w, uint32_t h, float& px, float& py, float& t) {
      float height = width * float(h) / float(w);
      VrVector3 right  = vrRotate(pose.orientation, VrVector3 { 1.0f, 0.0f, 0.0f });
      VrVector3 up     = vrRotate(pose.orientation, VrVector3 { 0.0f, 1.0f, 0.0f });
      VrVector3 normal = vrRotate(pose.orientation, VrVector3 { 0.0f, 0.0f, 1.0f });
      VrVector3 way = vrRotate(aim.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
      float facing = vrDot(way, normal);

      if (std::fabs(facing) <= 1e-4f)
        return false;

      t = vrDot(pose.position - aim.position, normal) / facing;

      if (t <= 0.0f || t >= 5.0f)
        return false;

      VrVector3 at = aim.position + way * t;
      float x = vrDot(at - pose.position, right), y = vrDot(at - pose.position, up);

      if (std::fabs(x) > 0.5f * width || std::fabs(y) > 0.5f * height)
        return false;

      px = (x / width + 0.5f) * float(w);
      py = (0.5f - y / height) * float(h);
      return true;
    }


    VrPose placeAhead(const VrPose& head, float ahead, float below, float maxPitch) {
      VrVector3 forward = vrRotate(head.orientation, VrVector3 { 0.0f, 0.0f, -1.0f });
      forward.y = 0.0f;
      float length = vrLength(forward);
      forward = length > 1e-3f ? forward * (1.0f / length) : VrVector3 { 0.0f, 0.0f, -1.0f };
      VrVector3 centre = head.position + forward * ahead - VrVector3 { 0.0f, below, 0.0f };
      VrPose pose = vrComputePanelPoseTowards(head, centre, vrLength(centre - head.position), maxPitch);
      pose.position = centre;
      return pose;
    }


    int32_t StickSteps::step(float axis, float dt) {
      int32_t dir = axis > 0.6f ? 1 : axis < -0.6f ? -1 : 0;

      // let go: ready again (a little hysteresis)
      if (dir == 0) {
        if (std::fabs(axis) < 0.35f)
          m_dir = 0;

        return 0;
      }

      if (dir != m_dir) {
        m_dir = dir;
        m_wait = 0.45f;
        return dir;
      }

      m_wait -= dt;

      if (m_wait <= 0.0f) {
        m_wait = 0.16f;
        return dir;
      }

      return 0;
    }

  }

}
