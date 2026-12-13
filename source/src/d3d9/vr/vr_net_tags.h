#pragma once

#include <functional>
#include <memory>
#include <string>

#include "vr_game_images.h"
#include "vr_paint_panel.h"

namespace dxvk {

  /**
   * \brief 12/11 (co-op, the audit fnvvr16: New Vegas Co-op's names over the heads, its "DOWNED" countdown and its revive
   *        text are drawn on the flat HUD through Johnny Guitar's WorldToScreen, wrong in VR): FNVVR's own, in the world
   *
   * Over each other player's head (up to three), facing us, a small plate with his name (the VR menu's Online tab
   * "Nome em cima do outro"), faded from 30 to 40 m and under 2 m, hidden while New Vegas Co-op hides him (a cutscene),
   * his character is hidden or dead. Down: always shown (the option off too), "CAÍDO" and his bleed-out countdown under
   * his name, and our revive's progress (A held) as a bar. We are down: a plate in front of us with our countdown, the
   * hint for the friend (hold A near) and his revive's progress as his FNVVR sends it.
   */
  class VrNetTags {

  public:

    VrNetTags(VrPainter& painter, IVRBackend& backend, VrGameImages& images);

    /**
     * \param [in] head Our head in tracking space
     * \param [in] toTracking A point of the game's world (its units) into tracking space
     * \param [in] english The VR menu's language
     * \param [in] names The name tags on (the menu); off, only a downed player's plate
     */
    void update(const VrPose& head, const std::function<VrVector3(const VrVector3&)>& toTracking, bool english, bool names);

    void hide();

  private:

    static constexpr uint32_t MostTags = 3;

    struct Plate {
      std::unique_ptr<VrPaintPanel> panel;
      std::string drawn;
      bool        failed = false;
    };

    VrGameImages& m_images;
    VrPaintList   m_list;
    VrPaintList   m_downList;
    Plate         m_tags[MostTags];
    Plate         m_down;
    bool          m_saidHidden = false;
    uint32_t      m_shownSaid = 0;
    int           m_downSaid = -1;
    uint32_t      m_pvpDownAt = 0;   ///< 17/11: when we went down in a PvP match (its respawn countdown)

    bool paint(Plate& plate, VrPaintList& list, const std::string& key);

  };

}
