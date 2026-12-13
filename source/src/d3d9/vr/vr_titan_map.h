#pragma once

#include <string>
#include <vector>

#include "vr_game_images.h"
#include "vr_paint_panel.h"

namespace dxvk {

  /**
   * \brief Layout of the map screen on BT's left console
   *
   * 25/10 (user: the map just right and 3D in BT, not over the console): the image is drawn into the cockpit's own
   * TitanMapScreen (a quad over the left console's two screens, Meshes\fnvvr\titan_cockpit.nif), of its aspect.
   */
  struct VrTitanMapLayout {
    constexpr static uint32_t ImageWidth  = 1716;
    constexpr static uint32_t ImageHeight = 800;
    /// Pixels of the first layout (858 x 400) the sizes below were set in
    constexpr static float    Unit        = float(ImageHeight) / 400.0f;
    /// The world map, square, in the middle
    constexpr static float    MapMargin   = 12.0f * Unit;
    constexpr static float    MapSize     = float(ImageHeight) - 2.0f * MapMargin;
    constexpr static float    MapLeft     = (float(ImageWidth) - MapSize) * 0.5f;
    /// Where the Pip-Boy's screen (4:3) goes while it is open, in pixels: the middle, between the side bars
    constexpr static float    MenuTop     = 16.0f * Unit;
    constexpr static float    MenuHeight  = 368.0f * Unit;
    constexpr static float    MenuWidth   = MenuHeight * 4.0f / 3.0f;
    constexpr static float    MenuLeft    = (float(ImageWidth) - MenuWidth) * 0.5f;
  };

  /**
   * \brief A place on the map, as the Pip-Boy shows it once found
   */
  struct VrTitanMapMarker {
    /// On the map, from 0 to 1 (top left to bottom right)
    float    u      = 0.0f;
    float    v      = 0.0f;
    /// The game's marker type (1 a city, 2 a settlement, ...)
    uint32_t type   = 0;
    /// It can be travelled to
    bool     travel = false;
    /// Its name
    std::string name;
  };

  /**
   * \brief What the map screen shows: where the pilot is on the Pip-Boy's world map
   */
  struct VrTitanMapView {
    /// The worldspace has a map the screen can show
    bool        hasMap  = false;
    /// The world map's picture, relative to Data\Textures
    std::string texture;
    /// The pilot on the map, from 0 to 1 (top left to bottom right)
    float       u       = 0.0f;
    float       v       = 0.0f;
    /// The way the cockpit faces, level, in the game's axes (X east, Y north)
    float       forwardX = 0.0f;
    float       forwardY = 1.0f;
    /// The places found, and the name of the nearest
    std::vector<VrTitanMapMarker> markers;
    std::string nearby;
    /// The Pip-Boy is open on the screen: the image of its menu, drawn in the middle
    const VrImage* menu = nullptr;
    /// 08/11 (user: "leave the map open and running", the Vertibird's panel): the whole screen a window on the map that
    /// follows the pilot, this share of the map's height in it
    bool        moving   = false;
    float       span     = 0.25f;
    /// The map's height, m
    float       metres   = 0.0f;
    /// A colour of its own, not the HUD's
    bool        hasColour = false;
    VrColour    colour   = { };
    /// The left hand's laser is on the screen (it opens the Pip-Boy there), and where, from 0 to 1
    bool        pointed  = false;
    float       pointU   = 0.0f;
    float       pointV   = 0.0f;
  };

  /**
   * \brief Draws the map screen
   *
   * 25/10 (user: "uma telinha com mapa que ta no Pip-Boy" on BT's left console; then: the whole map, as the
   * Pip-Boy's): the Pip-Boy's world map whole, north up, in the HUD's colour, the places found on it and the pilot's
   * arrow, between side bars that say where he is and how the Pip-Boy opens there; without a map, "SEM MAPA". With
   * the Pip-Boy open there, its screen in the middle instead.
   *
   * \param [out] list Paint list of the layout's size
   * \param [in] view What is shown
   * \param [in] map The world map's picture, or \c nullptr
   * \param [in] colour The HUD's colour
   * \param [in] font Font of the text, or \c nullptr to draw no text
   */
  void vrPaintTitanMap(VrPaintList& list, const VrTitanMapView& view, const VrImage* map,
    const VrColour& colour, const VrPaintFont* font);

  /**
   * \brief Saves a drawn image as a bitmap beside the game's executable
   */
  void vrSavePanelImage(IDirect3DDevice9* device, IDirect3DTexture9* texture, const char* name);

  /**
   * \brief The map screen on BT's left console, while piloting
   */
  class VrTitanMap {

  public:

    VrTitanMap(VrPainter& painter, IVRBackend& backend, VrGameImages& images);

    ~VrTitanMap();

    /**
     * \brief Draws the map; the cockpit's screen shows it
     */
    void draw(const VrTitanMapView& view);

    /**
     * \brief The cockpit's screen shows its own blank texture again
     */
    void hide();

    /**
     * \brief While the Pip-Boy is open on the console, its menu's image is copied each time the game draws it
     */
    void captureMenu(bool capture);

    /// The copy of the Pip-Boy menu's image, or \c nullptr before one was made
    const VrImage* menuImage() const {
      return m_hasMenu ? &m_menuKey : nullptr;
    }

    /// The share of the menu's target, across and down, its copy is (from its top left)
    VrVector2 menuShare() const {
      return m_menuShare;
    }

    /**
     * \brief 29/10: the copy of the Pip-Boy menu's image on a panel of its own (in front of the player), framed in
     *    the HUD's colour; \c false before a copy was made
     */
    bool showFront(const VrPose& pose, float width);

    void hideFront();

  private:

    VrPainter&             m_painter;
    VrPaintPanel           m_panel;
    VrPaintList            m_list;
    VrPaintPanel           m_front;
    VrPaintList            m_frontList;
    VrGameImages&          m_images;
    bool                   m_failed = false;
    bool                   m_logged = false;

    bool                   m_capturing = false;
    bool                   m_hasMenu   = false;
    bool                   m_loggedCopy = false;
    VrImage                m_menuKey;
    VrVector2              m_menuShare = { 1.0f, 1.0f };
    Com<IDirect3DTexture9> m_menuCopy;

    // What the cockpit samples: the drawn image with its mipmaps
    Com<IDirect3DTexture9> m_mipmapped;
    bool                   m_loggedMips = false;

    void copyMenu(IDirect3DSurface9* menu, const RECT& drawn);

    bool                   m_savedMap  = false;
    bool                   m_savedMenu = false;

  };

}
