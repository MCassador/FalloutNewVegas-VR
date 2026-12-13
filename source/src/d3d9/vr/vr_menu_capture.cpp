#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"

#include <algorithm>

#include "vr_menu_capture.h"

namespace dxvk {

  bool g_vrNoteRenderTargets = false;

  namespace {

    VrMenuCapture::CopyFn   g_copy;
    VrMenuCapture::CopyFn   g_glassCopy;
    VrMenuCapture::CopyFn   g_netCopy;
    IDirect3DSurface9*      g_before = nullptr;
    IDirect3DSurface9*      g_last   = nullptr;
    RECT                    g_drawn  = { };
    bool                    g_hasDrawn = false;
    uint32_t                g_logs   = 0;

  }


  void vrNoteRenderTarget(IDirect3DSurface9* surface) {
    // The target bound before the menu is drawn is the one it is put back to
    if (surface && surface != g_before) {
      g_last     = surface;
      g_hasDrawn = false;
    }
  }


  void vrNoteViewport(const D3DVIEWPORT9* viewport) {
    if (!g_last || !viewport || !viewport->Width || !viewport->Height)
      return;

    g_drawn    = { LONG(viewport->X), LONG(viewport->Y), LONG(viewport->X + viewport->Width), LONG(viewport->Y + viewport->Height) };
    g_hasDrawn = true;
  }


  IDirect3DBaseTexture9* g_vrSwapFrom[VrSwapBlanks] = { };
  IDirect3DBaseTexture9* g_vrSwapTo   = nullptr;
  IDirect3DBaseTexture9* g_vrPanelSwapFrom[VrSwapBlanks] = { };
  IDirect3DBaseTexture9* g_vrPanelSwapTo   = nullptr;
  bool g_vrSwapActive = false;
  IDirect3DBaseTexture9* g_vrGlassWatch = nullptr;
  uint32_t g_vrGlassBinds = 0;

  namespace {

    // Kept, so that the address is not given to another texture while it is compared
    void keepBlank(IDirect3DBaseTexture9** blanks, IDirect3DTexture9* texture) {
      texture->AddRef();

      if (blanks[VrSwapBlanks - 1])
        blanks[VrSwapBlanks - 1]->Release();

      for (uint32_t i = VrSwapBlanks - 1; i > 0; i--)
        blanks[i] = blanks[i - 1];

      blanks[0] = texture;
    }

  }


  void vrNoteCreatedTexture(UINT width, UINT height, IDirect3DTexture9* texture) {
    if (!texture || width < 256)
      return;

    if (width == height * 256) {
      keepBlank(g_vrPanelSwapFrom, texture);
      Logger::info(str::format("VR: Aircraft: the panel's blank texture (", width, "x", height, ") was made"));
      return;
    }

    if (width != height * 128)
      return;

    keepBlank(g_vrSwapFrom, texture);
    Logger::info(str::format("VR: Titan: the map screen's blank texture (", width, "x", height, ") was made"));
  }


  void vrSetTitanMapTexture(IDirect3DTexture9* texture) {
    g_vrSwapTo = texture;
    g_vrSwapActive = g_vrSwapTo != nullptr || g_vrPanelSwapTo != nullptr;
  }


  void vrSetCabinPanelTexture(IDirect3DTexture9* texture) {
    g_vrPanelSwapTo = texture;
    g_vrSwapActive = g_vrSwapTo != nullptr || g_vrPanelSwapTo != nullptr;
  }


  void VrMenuCapture::setCopy(CopyFn copy) {
    g_copy = std::move(copy);
  }


  void VrMenuCapture::setGlassCopy(CopyFn copy) {
    g_glassCopy = std::move(copy);
  }


  void VrMenuCapture::setNetCopy(CopyFn copy) {
    g_netCopy = std::move(copy);
  }


  void VrMenuCapture::begin(IDirect3DDevice9* device) {
    g_last   = nullptr;
    g_before = nullptr;
    g_hasDrawn = false;

    if ((!g_copy && !g_glassCopy && !g_netCopy) || !device)
      return;

    Com<IDirect3DSurface9> before;

    if (SUCCEEDED(device->GetRenderTarget(0, &before)))
      g_before = before.ptr();

    g_vrNoteRenderTargets = true;
  }


  void VrMenuCapture::end(IDirect3DDevice9* device) {
    if (!g_vrNoteRenderTargets)
      return;

    g_vrNoteRenderTargets = false;

    if (!g_last || (!g_copy && !g_glassCopy && !g_netCopy))
      return;

    D3DSURFACE_DESC desc = { };
    g_last->GetDesc(&desc);

    RECT drawn = { 0, 0, LONG(desc.Width), LONG(desc.Height) };

    if (g_hasDrawn) {
      drawn.left   = std::max(g_drawn.left, 0L);
      drawn.top    = std::max(g_drawn.top, 0L);
      drawn.right  = std::min(g_drawn.right, LONG(desc.Width));
      drawn.bottom = std::min(g_drawn.bottom, LONG(desc.Height));

      if (drawn.right <= drawn.left || drawn.bottom <= drawn.top)
        drawn = { 0, 0, LONG(desc.Width), LONG(desc.Height) };
    }

    if (g_logs < 3) {
      g_logs++;
      Logger::info(str::format("VR: The rendered menu was drawn into a ", desc.Width, "x", desc.Height,
        " target (format ", uint32_t(desc.Format), "), in ", drawn.right - drawn.left, "x", drawn.bottom - drawn.top,
        " at ", drawn.left, ", ", drawn.top));
    }

    if (g_copy)
      g_copy(g_last, drawn);

    if (g_glassCopy)
      g_glassCopy(g_last, drawn);

    if (g_netCopy)
      g_netCopy(g_last, drawn);

    g_last = nullptr;
  }

}
