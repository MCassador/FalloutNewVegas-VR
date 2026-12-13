#pragma once

#include <cstdint>

#include "vr_paint.h"

namespace dxvk {

  /**
   * 04/12 (user: the vehicle menu with a tab that SHOWS THE CONTROLS, the buttons for driving / flying and every function): the
   * pages of the vehicle menu's CONTROLES tab (vr_vehicle_menu.cpp), read from the code of each vehicle (04/12; where a doc and
   * the code disagree the code is written here), and the drawing of the two Touch controllers with the buttons of a page lit.
   */

  /// The Touch's buttons, as bits
  namespace VrPadBit {
    constexpr uint32_t LT = 1u << 0, LG = 1u << 1, X = 1u << 2, Y = 1u << 3, LS = 1u << 4, LSC = 1u << 5;
    constexpr uint32_t RT = 1u << 6, RG = 1u << 7, A = 1u << 8, B = 1u << 9, RS = 1u << 10, RSC = 1u << 11;
  }

  struct VrControlRow {
    uint32_t    buttons;
    const char* keyPt;
    const char* keyEn;
    const char* whatPt;
    const char* whatEn;
  };

  struct VrControlPage {
    const char*         tabPt;
    const char*         tabEn;
    const char*         titlePt;
    const char*         titleEn;
    const char*         notePt;
    const char*         noteEn;
    const VrControlRow* rows;
    uint32_t            count;
  };

  /// The pages, in their tabs' order (UTF-8 texts)
  const VrControlPage* vrVehicleControlPages(uint32_t& count);

  /// The two controllers in (l, t, r, b): \p lit the page's buttons, \p strong the row pointed at's
  void vrDrawTouchControllers(VrPaintList& list, const VrPaintFont* font, float l, float t, float r, float b, uint32_t lit, uint32_t strong,
    bool english);

}
