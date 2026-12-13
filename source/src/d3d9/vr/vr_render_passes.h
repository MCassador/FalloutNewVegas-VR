#pragma once

#include <functional>
#include <memory>

#include "../../util/util_time.h"

#include "vr_game_camera.h"
#include "vr_render_profile.h"

namespace dxvk {

  /**
   * \brief How the game's render passes are drawn per eye
   *
   * Set by \c d3d9.vrShareShadows and \c d3d9.vrHandsDepthTest.
   */
  struct VrRenderPassConfig {
    /// Shadow maps are drawn for the left eye only and reused by the right
    bool shareShadows = true;
    /// 31/10 (user: more FPS; the log: the water's reflection 1.3 to 3.3 ms of the game's thread per eye): the water's
    /// reflection drawn once a frame, for the left eye, and reused by the right eye
    bool shareWater = true;
    /// The hands and the weapon are hidden by the world in front of them
    bool handsDepthTest = true;
    /// 18/11 (FPS limited by the game's thread; fps-cpu-decomp.md): the world scene culled once a frame, by the left eye
    /// from the view of both eyes, and the right eye draws the same list of objects (d3d9.vrCullOnce, off by default)
    bool cullOnce = false;
    /// 24/11 (user: a first single-pass test, separate and switchable): the world scene's culling walked once a frame, by the left eye
    /// with its own camera and the planes of a view holding both eyes, its list registered again by the right eye (d3d9.vrSinglePass,
    /// off by default; the VR menu's Tests row flips it live)
    bool singlePass = false;
  };

  /**
   * \brief Times the game's render passes per eye and shares some of them
   *
   * The game draws a whole frame per eye (see VrStereoRenderer), so every
   * pass of its world render runs twice, including the ones that do not
   * depend on the eye (findings/render.md, "Passes drawn per eye"):
   *
   * - the actors' shadow maps are drawn from the lights; the eye only
   *   decides which shadows are kept, so they are drawn once, for the left
   *   eye, with the world camera moved to the head and widened to the view
   *   of both eyes, and the right eye uses the same maps;
   * - water reflections are not shared: the water shader reads them at the
   *   pixel's position on the eye's screen, so each eye needs its own.
   *
   * The main loop's calls to the shadow and water passes, the scene, the
   * first-person model and the image space effects are redirected and
   * timed; a summary per eye is logged every few hundred frames.
   *
   * The game clears the depth buffer before it draws the first-person
   * model, so the arms and the weapon are drawn over everything. In VR
   * they sit at the controllers in the world, so the clear is skipped: an
   * object held in the hand hides the fingers behind it, and a wall hides
   * a hand pushed into it.
   *
   * Only used on the game's main thread.
   */
  /// 28/10: whether the first-person gun and arms go into the world's depth (d3d9.vrFirstPersonDepth)
  void vrSetFirstPersonDepth(bool enabled);

  class VrRenderPasses {

  public:

    /**
     * \brief Gives the view the shared passes are drawn for
     *
     * Returns \c false to keep the left eye's camera.
     */
    using ViewFn = std::function<bool (VrGameCameraPose& pose, VrGameFrustum& frustum)>;

    static constexpr uint32_t NoEye = ~0u;

    ~VrRenderPasses();

    /**
     * \brief Redirects the world render's calls
     * \returns \c nullptr if the executable is not the supported version
     */
    static std::unique_ptr<VrRenderPasses> install(const VrRenderPassConfig& config, ViewFn view);

    /**
     * \brief Starts drawing an eye
     * \param [in] eye 0 for the left eye, 1 for the right eye
     */
    void beginEye(uint32_t eye);

    /**
     * \brief Ends the eye started by beginEye
     */
    void endEye();

    /**
     * \brief 20/11: d3d9.vrScopeCleanPass: the scope's own view as a pass of its own after both eyes (as MODWVR draws its scope), not a
     *    second right eye: no eye identity, its own shadow maps and water reflection, the cull-once record and the eyes' counters untouched,
     *    the shadow lights' clip planes cleared before and after it. With the key off, the old second right eye (beginEye(1))
     */
    void beginScopePass(bool clean);
    void endScopePass();

    /**
     * \brief Ends a frame in which both eyes were drawn
     */
    void endFrame();

  private:

    VrRenderPasses(const VrRenderPassConfig& config, ViewFn view);

    VrRenderPassConfig m_config;
    ViewFn             m_view;
    VrGameCamera       m_camera;
    VrRenderProfile    m_profile;

    uint32_t m_eye = NoEye;
    bool     m_scopeClean = false;   // 20/11: inside a clean scope pass (d3d9.vrScopeCleanPass)
    high_resolution_clock::time_point m_eyeStart;

    bool     m_shadowsDrawnForLeft = false;
    uint32_t m_shadowsReused       = 0;
    bool     m_waterDrawnForLeft   = false;
    uint32_t m_waterReused         = 0;

    template<typename Fn>
    uintptr_t runPass(VrRenderPass pass, Fn&& fn);

    template<typename Fn>
    uintptr_t runShadows(Fn&& fn);

    template<typename Fn>
    uintptr_t runWater(Fn&& fn);

    bool sharesShadows() const;

    void logWindow();

    static uintptr_t __fastcall waterHook(void* main, void* unused);

    static uintptr_t __fastcall shadowsHook(void* main, void* unused);

    static uintptr_t __fastcall sceneHook(void* main, void* unused,
      uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d);

    static uintptr_t __fastcall firstPersonHook(void* main, void* unused,
      uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d);

    static uintptr_t __fastcall imageSpaceHook(void* main, void* unused,
      uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d);

    static void __fastcall firstPersonClearHook(void* renderer, void* unused,
      const void* rect, uint32_t flags);

    // 18/11: the scene pass's culling and drawing timed per eye ("VR: Perf:"), and d3d9.vrCullOnce
    static void __cdecl sceneCullHook(void* camera, void* scene, void* culler);
    static void __cdecl sceneDrawPreHook(void* camera, void* accumulator, uint32_t spu);
    static void __cdecl sceneDrawPostHook(void* camera, void* accumulator, uint32_t spu);

    void cullScene(void* camera, void* scene, void* culler);
    void logPerf();

  };

  /// 16/11: d3d9.vrPvpShadows ("off" / "low" / "on"), and on/off with vrPvpPerf in a PvP session (vr_net)
  void vrRenderPvpShadowsConfigure(const std::string& mode);
  void vrRenderPvpShadows(bool on);

  /// 24/11: d3d9.vrSinglePass, live (the VR menu's Tests row); \p by is logged
  void vrSinglePassSet(bool on, const char* by);

  /// 25/11: the scene's culling and opaque calls are ours (d3d9.vrOcclusionCulling works inside them)
  bool vrRenderPassesSceneHooked();
  bool vrSinglePassOn();

  /// 25/11: d3d9.vrSinglePassBillboards (True): with single pass, the billboards the left eye's walk turned (the sun's disc and
  /// glare among them) turned again to the right eye's camera before it draws the shared list
  void vrSinglePassBillboardsConfigure(bool on);

  /// 24/11 (the left eye's hitches): d3d9.vrPassSpikeMs, an eye pass (or the rest of an eye) over it logged with what happened in it; 0 = off
  void vrPassSpikeConfigure(float ms);

  /// 05/12 (perf-0512): d3d9.vrSpikeRestNoPresent (default True): the rest of an eye logged as a spike only for its CPU time (the present's
  /// frame-latency wait for the GPU left out)
  void vrSpikeRestNoPresentConfigure(bool on);

  /// 24/11: the stereo frame's number (the left eye's count), for lines that must be matched with the spikes' ("Slow frame")
  uint64_t vrStereoFrameNumber();

  /// 25/11 (the flight's stutters): the game's part between our frames (OnIdle: AI, physics, scripts, loading), begun at our frame's
  /// end and ended at the next frame's start with its time; over 8 ms and 5 over its usual, a "VR: Spike: the game's part" line
  void vrGamePartBegin();
  void vrGamePartEnd(double ms);

}
