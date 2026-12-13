#pragma once

#include <string>
#include <vector>

#include "vr_game_images.h"
#include "vr_paint_panel.h"

namespace dxvk {

  /**
   * \brief A contact on the Vertibird's radar, in metres from the aircraft: x to its right, y ahead of it
   */
  struct VrCabinContact {
    float x       = 0.0f;
    float y       = 0.0f;
    bool  hostile = false;
  };

  /**
   * \brief What the Vertibird's instrument panel shows
   */
  struct VrCabinView {
    /// Over the ground, m/s
    float    speed    = 0.0f;
    /// Up, m/s
    float    climb    = 0.0f;
    /// Over the floor, m
    float    altitude = 0.0f;
    /// Of its most, 0 to 1
    float    throttle = 0.0f;
    /// Clockwise from north, nose up and right wing down, degrees
    float    heading  = 0.0f;
    float    pitch    = 0.0f;
    float    roll     = 0.0f;
    /// 0 to 1
    float    hull     = 1.0f;
    float    fuel     = 1.0f;
    float    ammo     = 1.0f;
    int32_t  weapon   = 0;
    bool     light    = false;
    bool     hud      = true;
    /// Its landing: 0 none, 1 and 2 going down, 3 on the ground
    int32_t  landing  = 0;
    std::vector<VrCabinContact> contacts;
    /// The button a hand is on, and the one just pressed, or -1
    int32_t  hovered  = -1;
    int32_t  pressed  = -1;
  };

  /**
   * \brief 08/11 (user: "on the panel put some menu, see the Titanfall mod"): the panel of our cabin: its plate and dials
   *    (a picture, dash_face.dds), live needles, the horizon, the radar, the state and the buttons' lights. Drawn into an
   *    image the panel's mesh samples in place of its blank texture, as BT's map screen.
   */
  class VrCabinPanel {

  public:

    VrCabinPanel(VrPainter& painter, IVRBackend& backend, VrGameImages& images);

    ~VrCabinPanel();

    void draw(const VrCabinView& view);

    void hide();

  private:

    VrPainter&             m_painter;
    VrPaintPanel           m_panel;
    VrPaintList            m_list;
    VrGameImages&          m_images;
    Com<IDirect3DTexture9> m_mipmapped;
    bool                   m_failed = false;
    bool                   m_logged = false;
    bool                   m_saved  = false;
    float                  m_sweep  = 0.0f;

  };

}
