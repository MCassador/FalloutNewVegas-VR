#pragma once

#include <string>

#include "vr_game_images.h"
#include "vr_paint_panel.h"

namespace dxvk {

  /**
   * \brief 02/11 (user: the marks as V.A.T.S.'s, the head's showing the limb's name and the hit chance): the label of
   *    the limb aimed at in the bullet time, as V.A.T.S. draws it: the limb's name over a box with its chance's bar and
   *    percentage, in the HUD's colour, beside the limb
   */
  class VrVatsLabel {

  public:

    VrVatsLabel(VrPainter& painter, IVRBackend& backend, VrGameImages& images);

    /**
     * \brief Shows the label
     *
     * \param [in] head Head pose in tracking space
     * \param [in] at The limb, in tracking space
     * \param [in] name The limb's name
     * \param [in] percent Its hit chance (0 to 100)
     */
    void show(const VrPose& head, const VrVector3& at, const std::string& name, int32_t percent);

    void hide();

  private:

    VrPaintPanel   m_panel;
    VrPaintList    m_list;
    VrGameImages&  m_images;
    std::string    m_name;
    int32_t        m_percent = -1;
    bool           m_drawn   = false;
    bool           m_failed  = false;

  };

}
