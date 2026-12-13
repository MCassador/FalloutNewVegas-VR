#pragma once

#include <functional>

#include "../d3d9_include.h"

namespace dxvk {

  /// Set while the render targets the game binds are noted (read by the device on each SetRenderTarget)
  extern bool g_vrNoteRenderTargets;

  /**
   * \brief Called by the device for render target 0 while targets are noted
   */
  void vrNoteRenderTarget(IDirect3DSurface9* surface);

  /**
   * \brief Called by the device for each viewport set while targets are noted
   */
  void vrNoteViewport(const D3DVIEWPORT9* viewport);

  /**
   * \brief 25/10 (user: the Pip-Boy's map whole on BT's left console, zoomed and picked with the hand): the image
   *    of the game's rendered menu (the Pip-Boy's screen), handed over right after the game draws it
   *
   * The game draws the open Pip-Boy's menu into a rendered texture of its interface outside its frame
   * (UpdateOffscreenInterface, see VrConsoleScreen); the render target it binds there for it is noted, and the
   * callback set here is called with it while its image is the menu's, to copy it.
   */
  /**
   * \brief 25/10 (user: the map just right and 3D in BT): the cockpit's TitanMapScreen samples an image the layer
   *    draws
   *
   * Its blank texture (textures\fnvvr\titancockpit\titan_map_d.dds) is 128 times as wide as it is high, which no
   * other texture of the game is: the device notes it when it is made, and binds the image set here wherever the
   * game binds it.
   */
  /// 08/11: the game makes each blank texture twice (the log of the Vertibird's panel: the last made was not the one drawn):
  /// all those of a screen are kept
  constexpr uint32_t VrSwapBlanks = 4;
  extern IDirect3DBaseTexture9* g_vrSwapFrom[VrSwapBlanks];
  extern IDirect3DBaseTexture9* g_vrSwapTo;
  extern IDirect3DBaseTexture9* g_vrPanelSwapFrom[VrSwapBlanks];
  extern IDirect3DBaseTexture9* g_vrPanelSwapTo;
  extern bool g_vrSwapActive;

  /// 12/11: the Pip-Boy glass's kept image (vr_pipboy_glass.cpp): counted when bound, during the first-person pass only
  extern IDirect3DBaseTexture9* g_vrGlassWatch;
  extern uint32_t g_vrGlassBinds;

  /// What a sampler gets in place of a texture, while a screen is drawn
  inline IDirect3DBaseTexture9* vrSwappedTexture(IDirect3DBaseTexture9* texture) {
    for (uint32_t i = 0; i < VrSwapBlanks; i++) {
      if (texture == g_vrSwapFrom[i])
        return g_vrSwapTo ? g_vrSwapTo : texture;

      if (texture == g_vrPanelSwapFrom[i])
        return g_vrPanelSwapTo ? g_vrPanelSwapTo : texture;
    }

    return texture;
  }

  /**
   * \brief Called by the device for each 2D texture it makes
   */
  void vrNoteCreatedTexture(UINT width, UINT height, IDirect3DTexture9* texture);

  /**
   * \brief The image the map screen shows, or \c nullptr for its blank texture
   */
  void vrSetTitanMapTexture(IDirect3DTexture9* texture);

  /// 08/11: the Vertibird's panel: its image in place of its blank texture (256 times wider than high)
  void vrSetCabinPanelTexture(IDirect3DTexture9* texture);

  class VrMenuCapture {

  public:

    /// The target, and the part of it the menu was drawn in (the last viewport set on it)
    using CopyFn = std::function<void (IDirect3DSurface9* menu, const RECT& drawn)>;

    /// The callback, or an empty function to stop
    static void setCopy(CopyFn copy);

    /// 12/11: a second one, the Pip-Boy glass's (vr_pipboy_glass.cpp), given the same target
    static void setGlassCopy(CopyFn copy);

    /// 12/11: a third, the other players' live copy of our Pip-Boy's screen (vr_pipboy_remote.cpp), called last
    static void setNetCopy(CopyFn copy);

    /// Before the game draws its rendered menu
    static void begin(IDirect3DDevice9* device);

    /// After: the target it drew into, if one was bound, goes to the callback
    static void end(IDirect3DDevice9* device);

  };

}
