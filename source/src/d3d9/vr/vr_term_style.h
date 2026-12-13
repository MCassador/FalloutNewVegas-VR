#pragma once

#include <string>
#include <utility>
#include <vector>

#include "vr_paint.h"
#include "vr_types.h"

namespace dxvk {

  /**
   * 04/12 (user: the vehicle menu (Y+A) and the VR menu (Y+B) to look like New Vegas Drivables' F10 menu: a Pip-Boy green terminal):
   * the shared drawing of both, our own (nothing of that mod's files): a dark see-through panel with faint scan lines, a bright
   * 1-px border with notched corners, a big title at the top left, tabs at the top right (the chosen one boxed), sub-tabs under the
   * title, a list on the left (the chosen row filled darker green with a bright border), the details on the right, stat boxes, and
   * a bar of key hints at the bottom. The game's Monofonto (VrGameImages::font). Sizes are the capitals' height in pixels.
   */
  namespace VrTerm {

    extern const VrColour Bright;   // the lines and the chosen text
    extern const VrColour Text;     // ordinary text
    extern const VrColour Dim;      // captions, hints
    extern const VrColour Faint;    // thin lines, empty boxes
    extern const VrColour Back;     // the panel
    extern const VrColour Fill;     // a chosen row / tab
    extern const VrColour Hover;    // a row under the laser
    extern const VrColour Warn;     // a refusal, red-orange

    /// UTF-8 in the font's code page (Windows-1252); what it lacks as '?'. Text already in the code page passes unchanged
    std::string codePage(const std::string& text);

    /// Upper case in Windows-1252
    std::string upper(std::string text);

    /// Background, scan lines, border and notched corners over the whole list
    void frame(VrPaintList& list);

    /// A square box: \p thick px line, filled inside
    void box(VrPaintList& list, float l, float t, float r, float b, float thick, const VrColour& line, const VrColour& inside);

    /// A horizontal rule
    void rule(VrPaintList& list, float l, float r, float y, const VrColour& colour);

    /// One line of text, its capitals \p cap px high (shrunk to \p maxWidth), vertically centred on \p cy; align 0 left, 1 centre, 2 right.
    /// Returns the width drawn
    float text(VrPaintList& list, const VrPaintFont& font, const std::string& cp, float x, float cy, float cap, float maxWidth,
      uint32_t align, const VrColour& colour);

    /// Wrapped text from (l, t) down, at most \p maxLines lines (the last one ending "..."); returns the bottom
    float block(VrPaintList& list, const VrPaintFont& font, const std::string& cp, float l, float t, float cap, float maxWidth,
      uint32_t maxLines, const VrColour& colour);

    /// A tab: the chosen one boxed and filled, one under the laser underlined
    void tab(VrPaintList& list, const VrPaintFont* font, float l, float t, float r, float b, const std::string& label, float cap,
      bool chosen, bool hovered);

    /// A list row: the chosen one filled with a bright border; \p right is drawn at its right end (dim)
    void row(VrPaintList& list, const VrPaintFont* font, float l, float t, float r, float b, const std::string& label,
      const std::string& right, float cap, bool chosen, bool hovered);

    /// A stat box: small caption, the value under it
    void stat(VrPaintList& list, const VrPaintFont* font, float l, float t, float r, float b, const std::string& caption,
      const std::string& value, const VrColour& valueColour);

    /// A button (boxed text), lit when \p hovered, greyed when not \p enabled
    void button(VrPaintList& list, const VrPaintFont* font, float l, float t, float r, float b, const std::string& label, float cap,
      bool enabled, bool hovered);

    /// The bottom bar: "[KEY] WHAT" pairs left to right between \p l and \p r, centred on \p cy; the footer note under it
    void hints(VrPaintList& list, const VrPaintFont* font, float l, float r, float cy, const std::vector<std::pair<std::string, std::string>>& keys,
      const std::string& footer, float footerY);

    /// A thin scroll bar: \p first of \p total rows shown, \p shown at once
    void scrollBar(VrPaintList& list, float x, float t, float b, uint32_t first, uint32_t shown, uint32_t total);

    /// A laser on a panel (\p pose, \p width m wide, \p w x \p h px): the spot in pixels and the laser's length
    bool hitPanel(const VrPose& aim, const VrPose& pose, float width, uint32_t w, uint32_t h, float& px, float& py, float& t);

    /// A panel pose in front of the head, level, \p below m low, facing the eyes
    VrPose placeAhead(const VrPose& head, float ahead, float below, float maxPitch);

    /**
     * \brief One stick axis made into steps: one on the push, then repeating while it is held
     */
    class StickSteps {

    public:

      /// -1, 0 or +1 this frame
      int32_t step(float axis, float dt);

      void reset() {
        m_dir = 0;
        m_wait = 0.0f;
      }

    private:

      int32_t m_dir  = 0;
      float   m_wait = 0.0f;

    };

  }

}
