#pragma once

#include <cstdint>
#include <vector>

#include "../d3d9_include.h"
#include "../../util/com/com_pointer.h"

#include "vr_occlusion_rules.h"

namespace dxvk {

  /// 10/12 (cpu1012): d3d9.vrOcclusionGrid (default False) and d3d9.vrOcclusionGridNear (units, default 150), read by vr_system
  void vrOcclusionGridConfigure(bool on, float nearUnits);

  bool vrOcclusionGridWanted();

  float vrOcclusionGridNear();

  /**
   * \brief 10/12 (cpu1012): MODWVR's occlusion by a grid of the eye's depth (his bOcclusionCull + bSolidDepth), made in our renderer
   *
   * Right after the LEFT eye's opaque world (vr_render_passes' sceneDrawPreHook -> VrOcclusionCulling::afterOpaque, outside the
   * second-eye replay's recording) the eye's depth is copied by DXVK (resolved from its samples keeping the farthest of each pixel
   * when the game draws with MSAA) into an INTZ texture, reduced on the GPU to 128 x 96 tiles holding the FARTHEST depth of each
   * tile (MODWVR's helper: 128 x 96 tiles per eye, min and max), read back without waiting (an event query; a slot is locked only
   * once the GPU is done; 3 slots, a new grid skipped while all three wait: MODWVR's "read-backs full").
   *
   * Pixels nearer than vrOcclusionGridNear units never count as walls (they become "far"): the hands, the weapon, the body, a
   * vehicle's cabin, an NPC at arm's length (MODWVR leaves out the near draw and what moves; we have no motion picture there).
   *
   * An object is hidden only when EVERY tile its box covers (projected with the grid's own view, so turning the head changes
   * nothing; grown on screen by how far the eye has moved since, as seen at vrOcclusionGridNear) is wholly nearer than the box's
   * nearest corner, less a margin. A box reaching off the grid's view, behind the eye, or over too many tiles is drawn.
   */
  class VrOcclusionGrid {

  public:

    static constexpr uint32_t Cols  = 128;
    static constexpr uint32_t Rows  = 96;
    static constexpr uint32_t Slots = 3;

    enum class Answer : uint8_t {
      Covered,     // hidden behind the grid's walls
      Visible,     // a tile shows something as far as the box or farther
      Offscreen,   // the box reaches off the grid's view
      Behind,      // a corner behind the eye (or too near it)
      Big,         // over MaxTiles tiles: drawn without a look
      Guarded,     // the eye moved too far since the grid was made
    };

    struct Counters {
      uint64_t made = 0, published = 0, skippedFull = 0, refused = 0;
      uint64_t tests = 0, covered = 0, visible = 0, offscreen = 0, behind = 0, big = 0, guarded = 0;
      uint64_t usedAgeSum = 0, usedAgeCount = 0;
      double   makeUs = 0.0, pollUs = 0.0, testUs = 0.0;
      const char* lastRefusal = "-";
    };

    explicit VrOcclusionGrid(IDirect3DDevice9* device);

    ~VrOcclusionGrid();

    VrOcclusionGrid             (const VrOcclusionGrid&) = delete;
    VrOcclusionGrid& operator = (const VrOcclusionGrid&) = delete;

    /**
     * \brief Right after the left eye's opaque world: its depth into a grid, read back later
     * \param [in] view The eye's view (VrOcclusionCulling::readView)
     * \param [in] eye The eye's camera position (world)
     * \param [in] frame The occlusion culling's frame number
     */
    void make(const VrOcclusionView& view, const float* eye, uint32_t frame);

    /**
     * \brief The newest grid the GPU finished is made the one tested (before a walk)
     */
    void poll();

    /// A published grid at most MaxAge frames old
    bool usable(uint32_t frame) const;

    /// The published grid's number (changes with each new one)
    uint32_t sequence() const { return m_seq; }

    uint32_t age(uint32_t frame) const { return frame - m_pubFrame; }

    /**
     * \brief Tests a box against the published grid
     * \param [in] box World box (game units)
     * \param [in] eyeNow The eye walking now (world)
     * \param [in] extraLateral Units more of sideways move (the other eye of a shared walk)
     */
    Answer test(const VrOcclusionBox& box, const float* eyeNow, float extraLateral);

    void releaseAll();

    Counters& counters() { return m_counters; }

    bool failed() const { return m_failed; }

  private:

    struct Slot {
      Com<IDirect3DSurface9> memory;
      Com<IDirect3DQuery9>   done;
      bool                   pending = false;
      uint32_t               frame   = 0;
      VrOcclusionView        view;
      float                  eye[3]  = { };
    };

    IDirect3DDevice9* m_device;
    bool              m_failed = false;

    Com<IDirect3DVertexShader9>      m_vs;
    Com<IDirect3DPixelShader9>       m_psReduce[9];   // by samples per axis 1..8
    Com<IDirect3DPixelShader9>       m_psTile;
    Com<IDirect3DVertexDeclaration9> m_declaration;
    Com<IDirect3DStateBlock9>        m_state;

    Com<IDirect3DTexture9> m_depthCopy;
    UINT                   m_depthW = 0, m_depthH = 0;
    D3DFORMAT              m_depthFormat = D3DFMT_UNKNOWN;
    Com<IDirect3DTexture9> m_reduced;    // 1024 x 768
    Com<IDirect3DTexture9> m_tiles;      // 128 x 96

    Slot     m_slots[Slots];
    uint32_t m_madeCount = 0;
    uint32_t m_lastMadeFrame = 0;   // 10/12 (cpu1012b)

    // The published grid: the farthest distance (view depth, units) each tile shows; +inf = none (sky, near pixels, nothing)
    std::vector<float> m_far;
    VrOcclusionView    m_pubView;
    float              m_pubEye[3] = { };
    uint32_t           m_pubFrame  = 0;
    uint32_t           m_seq       = 0;
    bool               m_published = false;
    bool               m_growsWithDistance = true;
    float              m_axes[9]   = { };   // the grid view's right, up, forward (world)
    float              m_focal     = 0.0f;

    Counters m_counters;

    bool prepare();

    bool prepareTargets(const D3DSURFACE_DESC& depthDesc);

    IDirect3DPixelShader9* reduceShader(uint32_t samples);

    void publish(Slot& slot);

    void fail(const char* why);

  };

}
