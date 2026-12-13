#pragma once

#include "../d3d9_include.h"

#include "vr_game_camera.h"
#include "vr_math.h"

namespace dxvk {

  /**
   * \brief 27/10 (user, from FNVR's see-through scopes: "make the scopes work when aiming"): the held gun's scope
   *
   * Set by the weapon hand for each eye once its model is placed, in the world's frame.
   */
  struct VrScopeSight {
    bool      valid   = false;
    /// The scope's eyepiece (game units, the world's frame)
    VrVector3 lens    = { };
    /// Where the barrel points, and the gun's up (unit)
    VrVector3 forward = { };
    VrVector3 up      = { };
    /// The tube's opening (game units)
    float     radius  = 0.0f;
    float     zoom    = 1.0f;
    /// 27/10: no eyepiece in the model (a scope in the gun's own mesh): sighted with the eye at the stock, over the
    /// barrel; the gun's node (its grip, the world's frame)
    bool      cheek   = false;
    VrVector3 grip    = { };
    /// 27/10: the gun (its form), whose chosen zoom is kept
    const void* gun   = nullptr;
    /// 27/10: the muzzle the shots leave from (the world's frame), for d3d9.vrScopeDebug
    bool      hasMuzzle = false;
    VrVector3 muzzle  = { };
    /// 27/10: its reticle (New Vegas True Scopes'): mil-dot, German, laser, military (VrScopeReticle)
    uint32_t  reticle = 0;
    /// 01/12 (MODWVR 1.2's lens table, d3d9.vrScopeModwvr12): a rectangular eyepiece, its half width (along the gun's right) and half height
    /// (along its up) and its corners' radius as shares of \c radius (his 0x1041ffc6: clamped 0.05..1, the corner 0..the smaller half)
    bool      rect    = false;
    float     rectX   = 1.0f;
    float     rectY   = 1.0f;
    float     rectCorner = 0.0f;
    /// 01/12 (MODWVR 1.2 twin: the binoculars): a second eyepiece (the world's frame, game units); each eye looks through the one paired with it
    bool      twin    = false;
    VrVector3 lens2   = { };
    /// 01/12 (MODWVR 1.2 plain): no reticle and no crosshair on the glass
    bool      plain   = false;
    /// 05/12 (weapons.d scopereticle=, vr_weapon_tables, d3d9.vrScopeTableReticle): the weapon's own reticle, a path under Data drawn over the
    /// whole glass (its centre the aim point); nothing = True Scopes' (\c reticle)
    const char* reticlePath = nullptr;
    /// 05/12 (weapons.d scopereticle=none): clean glass, no reticle and no crosshair
    bool      reticleNone = false;
    /// 05/12 (weapons.d scopecone=): the cone the scope is seen through from (radians, the eye off the lens axis); 0 = MODWVR's 14 degrees
    float     cone    = 0.0f;
    /// 05/12: the binoculars' glass (vrScopeSetBinocularPanel): its zoom is the binoculars' own (their sight FOV), not MODWVR's 2x / 4x / 8x
    bool      binocular = false;
  };

  /**
   * \brief 05/12 (user: "the binoculars don't work: they should open so I can see what's ahead"; d3d9.vrBinocularsPanel)
   *
   * The power armour's head-locked glass (vrScopeSetPanel) for the binoculars: a binocular-shaped glass (two overlapping circles) in front of
   * the eyes, black around, the scope's own view inside from \p viewFrom along \p sight's forward (the head's), magnified by \p sight's zoom
   * (the binoculars' sight FOV). Asked every frame while raised; the power armour's panel comes first. Logs: 'VR: Binoculars:'.
   */
  void vrScopeSetBinocularPanelEnabled(bool on);
  bool vrScopeBinocularPanelEnabled();
  void vrScopeSetBinocularPanel(bool on, const VrScopeSight& sight, const VrVector3& viewFrom);
  /// The glass shown now is the binoculars'
  bool vrScopeBinocularActive();

  enum VrScopeReticle : uint32_t {
    VrScopeReticleMilDot   = 0,
    VrScopeReticleGerman   = 1,
    VrScopeReticleLaser    = 2,
    VrScopeReticleMilitary = 3,
    VrScopeReticleCount    = 4,
  };

  /**
   * \brief 27/10: the scopes' picture: 0 normal, 1 night vision, 2 blue, 3 amber (the options page's Scope view)
   */
  void vrScopeSetTint(uint32_t tint);

  /**
   * \brief Scopes seen through: the eye behind a scoped gun's eyepiece, looking down its barrel, sees in it a
   *    magnified picture of what the barrel points at, with a crosshair
   *
   * As FNVR draws it: before the game's first-person pass of an eye, the world without the gun and the arms is still
   * the whole picture; a square of it around where the barrel points is kept, and after that pass it is drawn
   * magnified inside the eyepiece's circle on the eye's picture (before the image space effects, which then treat it
   * as the rest of the picture).
   */
  void vrScopeSetEnabled(bool enabled, float maxZoom, bool debug);

  /**
   * \brief 16/11 (user: "replace our scope with MODWVR's, exactly"): d3d9.vrScopeModwvr (scope, modwvr-exato-luneta.md)
   *
   * On: the cone of 14 degrees behind the lens, the zoom 2x / 4x / 8x, the picture 512 px, the night vision of the game refused on
   * the screen and shown on the glass. Off: the scope as before.
   */
  void vrScopeSetModwvr(bool on);
  /// 19/11: on (d3d9.vrScopeModwvr): the lens of a gun in MODWVR's table is taken from it (vr_scope_table.h ModwvrScopeLenses)
  bool vrScopeModwvrOn();
  /// 01/12 (MODWVR 1.2's "fixes for broken scopes": the Red Glare, the laser rifles, the binoculars): his 1.2 lens rows first, rectangular glass,
  /// the binoculars' two eyepieces, no reticle where his row says plain (d3d9.vrScopeModwvr12, True; the VR menu's Visual row for the session)
  void vrScopeSetModwvr12(bool on, const char* by);
  bool vrScopeModwvr12On();
  /// 02/12 (user: "the weapon pack has several wrong scopes"; wotnm-scopes.md): FNVVR's own lens rows (vr_scope_table.h OwnScopeLenses, Another
  /// Millenia's guns measured on their NIFs) after MODWVR's (d3d9.vrScopeOwnRows, True; False = the eyepiece found as before)
  void vrScopeSetOwnRows(bool on);
  bool vrScopeOwnRowsOn();
  /// 19/11: d3d9.vrScopeDumpImage: the 3rd own view of the session dumped as PNGs to the folder fnvvr/scope-dump of the game
  void vrScopeSetDumpImage(bool on);
  /// 20/11: d3d9.vrScopeCleanPass (default True): the scope's own view as a pass of its own after both eyes, not a second right eye
  void vrScopeSetCleanPass(bool on);
  bool vrScopeCleanPass();
  /// 20/11: d3d9.vrScopeFirst (default True): the scope's own view drawn first in the frame, before the left eye
  void vrScopeSetFirst(bool on);
  bool vrScopeFirst();
  /// 20/11: d3d9.vrScopeHealPass (default True): after the scope's own view, the culling-only pass from the left eye's camera
  void vrScopeSetHealPass(bool on);
  bool vrScopeHealPass();
  void vrScopeHealBegin();
  void vrScopeHealEnd();
  bool vrScopeHealing();
  /// 20/11: d3d9.vrScopeRunFirstPerson (default True): the scope's own view runs the game's first-person pass, its model culled
  void vrScopeSetRunFirstPerson(bool on);
  bool vrScopeRunFirstPerson();
  /// 20/11: d3d9.vrScopeLightReset (default True): where the scope pass skips the first-person pass, its lighting tail done
  void vrScopeSetLightReset(bool on);
  bool vrScopeLightReset();
  /// 20/11: d3d9.vrScopeCloseFrame (default True): the renderer's open frame closed before the scope pass and the first eye after it
  void vrScopeSetCloseFrame(bool on);
  bool vrScopeCloseFrame();
  /// 20/11: d3d9.vrScopeSkinKey (default True): the skin matrices' key raised right before and after the scope pass
  void vrScopeSetSkinKey(bool on);
  bool vrScopeSkinKey();
  /// 19/11: while the dump's frames run (the lights logged at each pass's end)
  bool vrScopeDiagWindow();
  /// 19/11: d3d9.vrScopeDumpImage on; the left eye's dump stage (1 A, 2 B, 3 C, 0 none)
  bool vrScopeDumpOn();
  uint32_t vrScopeLeftStage();
  /// 20/11: d3d9.vrScopeDumpImage: the running scope pass's kind (0 full, 2 culling only, 3 with the first-person pass, 4 with the image space)
  uint32_t vrScopeDiagVariant();
  /// 19/11: d3d9.vrScopeDumpImage: the left eye's picture after its image space (A, B without the scope pass before it, C)
  void vrScopeLeftEyeDiag(bool after);
  /// 19/11: the scope's own view camera of this frame (vrScopeViewWanted): its place and its way (the world's frame)
  bool vrScopeOwnViewCamera(VrVector3& at, VrVector3& forward);
  /// 19/11: the scope's own view's half height as a tangent (vrScopeViewWanted)
  float vrScopeOwnViewTan();

  /// The game's night vision call and the scope HUD constant, once (needs the key on)
  void vrScopeInstallGameHooks();
  void vrScopeSetDevice(IDirect3DDevice9* device);
  void vrScopeSetSight(const VrScopeSight& sight);
  /**
   * \brief 18/11 (vr_power_armor.cpp, d3d9.vrPowerArmorThirdScope; user: "the game's scope in the third person", print 308): while on, the
   *        scope is this sight alone (the gun's own sights from the weapon hand ignored): its glass head-locked in front of the eyes, always
   *        seen through (no eye-at-the-eyepiece test), all around it black, and its own view drawn from \p viewFrom (past the character, on
   *        the aim's line) instead of from the glass
   */
  void vrScopeSetPanel(bool on, const VrScopeSight& sight, const VrVector3& viewFrom);
  /// 18/11: the panel is on (vr_render_passes draws it at the image space / the eye's end: in the third person the game skips the first-person pass)
  bool vrScopePanelActive();
  /// 17/11 (a pistol with a scope mod, held braced at arm's length): the scope's view and the steadied aim only with the eye
  /// within 30 cm behind its lens
  void vrScopeSetHandgun(bool handgun);

  /**
   * \brief 27/10: a frame starts, its eyes find the scope again (a sighting is kept while a scope is found)
   */
  void vrScopeNewFrame();

  /**
   * \brief 27/10: whether an eye sights through a scope, and the right stick's zoom while it does (up zooms in)
   */
  bool vrScopeSighting();

  /**
   * \brief 01/11 (user: sniper stabilizer / hold breath with left trigger): stabilizes aim completely without trembling
   */
  void vrScopeHoldBreath(bool hold, float dt);
  bool vrScopeIsHoldingBreath();

  /**
   * \brief 27/10: the sight the last frame's eyes sighted through (false while none is), the shots zeroed at its line
   */
  bool vrScopeLastSight(VrScopeSight& sight);

  /**
   * \brief 27/10: the trigger's state each frame (the line just before it was pressed kept for the shot), and the
   *    sight a shot is fired along: the first after a press the line from just before it, else the last frame's
   */
  bool vrScopeNoteTrigger(bool pressed, float indexCurl = -1.0f);

  /**
   * \brief 27/10: the zoom of the scope sighted through last frame (1 when none)
   */
  float vrScopeZoomNow();
  bool vrScopeShotSight(VrScopeSight& sight, bool* atPress = nullptr);

  /**
   * \brief 27/10: the line kept at the last press (false when none)
   */
  bool vrScopePressSight(VrScopeSight& sight);
  void vrScopeAdjustZoom(float stick, float dt);

  /**
   * \brief 27/10: the scope's own view (d3d9.vrScopeView): while an eye sights, the game draws the world once more for
   *    the next frame from the eyepiece along the barrel, as narrow as the zoom
   *
   * vrScopeViewWanted gives its camera, vrScopeViewBegin/End wrap its drawing, vrScopeViewTake keeps its middle at the
   * first-person pass (the world without the gun).
   */
  void vrScopeSetViewEnabled(bool enabled);
  bool vrScopeViewWanted(VrGameCameraPose& pose, VrGameFrustum& frustum);

  /**
   * \brief 28/10 (a render crash sighting right after a reload): the scope's own view not drawn for a while
   */
  void vrScopeViewPause(float seconds);
  void vrScopeViewBegin(uint32_t square);

  /**
   * \brief 27/10: whether the view is drawn into the target's middle square only (false once the game's viewport
   *    was not that square)
   */
  bool vrScopeViewPortUsable();

  /**
   * \brief 27/10: set while the scope's view is drawn into the middle square: the game's viewports are passed to
   *    vrScopeNoteViewport (D3D9DeviceEx::SetViewport)
   */
  extern bool g_vrScopeWatchViewports;
  void vrScopeNoteViewport(const D3DVIEWPORT9* viewport);

  /**
   * \brief 02/11 (user: the scope must not touch the world past its own size): while the scope's own view is drawn,
   *    a viewport over the whole picture made its middle square (the game ignored the camera's port)
   * \returns Whether \p viewport was changed
   */
  bool vrScopeClampViewport(D3DVIEWPORT9& viewport);

  /**
   * \brief 02/11 (user: the scope held to the eye and taken away, its glow stays over the world): the scope's picture
   *    drawn after the game's image space (its exposure, bloom and what keeps the frames before), into the picture
   *    those made, so they never see it; into the scene's picture as before if that one is not the same size
   */
  void vrScopeAfterImageSpace(uint32_t eye);

  /// 02/11: the size of the picture the scope's own view is drawn into
  void vrScopeViewTarget(uint32_t width, uint32_t height);
  void vrScopeViewEnd();
  bool vrScopeViewDrawing();
  /// 05/12: the target's square the scope's own view was just kept from (this pass's take only; vr_thermal_heat.cpp's scope mask copies the same)
  bool vrScopeOwnViewSource(RECT& source);
  void vrScopeViewTake();
  /// 18/11: whether this drawing of the scope's own view kept its picture (the third-person panel: the game skips the first-person pass
  /// the picture is kept at, so the image space or the pass's end keeps it)
  bool vrScopeViewTaken();
  /// 18/11: a drawing of the scope's own view ended (kept or not, where): counted, said once a second while the third-person panel is up
  void vrScopeNoteOwnTaken(bool kept, const char* where);

  /**
   * \brief Whether a scope may be seen through this eye (scopes on, a scoped gun held)
   */
  bool vrScopeWanted();

  /**
   * \brief 05/11: a scoped gun's eyepiece this close to the eye being drawn (found before its first-person pass)
   */
  bool vrScopeNearEye();

  /**
   * \brief Around the game's first-person pass of an eye
   *
   * \param [in] camera The world camera the eye is drawn with
   * \returns \c true if the scope is to be drawn after the pass
   */
  bool vrScopeBeforeFirstPerson(uint32_t eye, const VrGameCameraPose& camera, const float frustum[6]);
  void vrScopeAfterFirstPerson(uint32_t eye);

}
