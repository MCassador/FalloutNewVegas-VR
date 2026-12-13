#pragma once

#include <cstdint>
#include <string>

namespace dxvk {

  /// 28/10: seated, the view lowered this much more with the right stick held down (m)
  constexpr uint32_t VrSeatedDepthSteps = 5;
  constexpr float    VrSeatedDepthValues[VrSeatedDepthSteps] = { 0.0f, 0.15f, 0.3f, 0.45f, 0.6f };
  /// 28/10: the guns' hand turned up by this (degrees)
  constexpr uint32_t VrAimAngleSteps = 11;
  constexpr float    VrAimAngleValues[VrAimAngleSteps] = { -20.0f, -15.0f, -10.0f, -5.0f, 0.0f, 5.0f, 10.0f, 15.0f,
    20.0f, 25.0f, 30.0f };
  constexpr uint32_t VrAimAngleDefault = 4;
  /// 28/10: the world's size
  constexpr uint32_t VrWorldSizeSteps = 6;
  constexpr float    VrWorldSizeValues[VrWorldSizeSteps] = { 0.9f, 0.95f, 1.0f, 1.05f, 1.1f, 1.15f };
  constexpr uint32_t VrWorldSizeDefault = 2;
  /// 28/10: players with their own body
  constexpr uint32_t VrProfileCount = 4;

  /**
   * \brief Settings the player changes from the game's VR options page
   *
   * The starting values come from dxvk.conf. The file written by the
   * options page (\c fnvvr\\vr_options.ini next to d3d9.dll) overrides
   * them for the options it contains.
   */
  struct VrOptions {
    /// Speed of smooth turning when none is configured, in degrees per second
    static constexpr float DefaultSmoothTurnSpeed = 120.0f;

    /// Turn continuously instead of by steps
    bool  smoothTurn      = false;
    /// Speed of smooth turning at full deflection, in degrees per second
    float smoothTurnSpeed = DefaultSmoothTurnSpeed;
    /// Size of the Pip-Boy while it is open, as a factor of the game's size
    float pipBoyScale     = 1.0f;
    /// Reload the weapons with the hands, see findings/reload.md
    bool  manualReload    = true;
    /// Sneak by crouching instead of with the sneak button, see findings/sneak.md
    bool  physicalSneak   = false;
    /// 28/10: played seated: the right stick held down crouches (the Sneak choice's third value)
    bool  seated          = false;
    /// 27/10: the scopes' picture: normal, night vision, blue or amber (VrScopeTintCount values)
    uint32_t scopeTint    = 0;
    /// 05/12 (user: the Drivables' green marking for sniper scopes): the scopes' marking, 0 off, 1 green marks, 2 thermal with the marks
    /// (VrScopeMarkCount values; vr_thermal_heat.cpp), drawn on the scope's glass only
    uint32_t scopeMark    = 0;
    /// 05/12 (MODWVR add-on night-vision, OUR view): the night vision's picture, 0 green marks, 1 white hot, 2 black hot (VrNightVisionModeCount);
    /// its on / off is the session's (off at the start)
    uint32_t nightVisionMode = 0;
    /// 05/12 (user: the binoculars with the night vision): the binoculars' marking, as scopeMark (VrScopeMarkCount values)
    uint32_t binocularMark = 0;
    /// 27/10: FSR 1's sharpness and contrast, positions in VrFsrSharpnessValues and VrFsrContrastValues
    uint32_t fsrSharpness = 4;
    /// 18/11: the eyes' final picture sharpened by: 0 nothing, 1 FSR 1's RCAS (as before), 2 AMD CAS; CAS's strength, a
    /// position in VrCasStrengthValues
    uint32_t sharpenMode  = 1;
    uint32_t casStrength  = 1;
    /// 19/11: the eyes enlarged by 0 FSR 1 (as before) or 1 FSR temporal (FSR 2, no MSAA), at a quality of VrTemporalScales
    /// (from the next start of the game)
    uint32_t upscaler        = 0;
    uint32_t temporalQuality = 0;
    /// 19/11 (user: FSR 3.1 approved, the only upscaler on the menu): its quality (VrFsr3Scales, from the next start), its own
    /// sharpening (on, tenths), the texture mip bias (VrFsr3MipBiases, from the next start), the near things' reactive mask
    /// (VrFsr3ReactiveValues) under a distance (VrFsr3NearMetres), the jitter, the velocity factor (VrFsr3VelocityValues),
    /// the history let go on a jump of the camera
    uint32_t fsr3Quality     = 1;
    bool     fsr3SharpenOn   = true;
    uint32_t fsr3Sharpness   = 3;
    uint32_t fsr3MipBias     = 0;
    uint32_t fsr3Reactive    = 2;
    uint32_t fsr3Near        = 1;
    bool     fsr3Jitter      = true;
    uint32_t fsr3Velocity    = 4;
    bool     fsr3ResetOnJump = true;
    /// 19/11 (as MODWVR's "Resolution=185%"): FSR 3.1's output, a percentage of the AREA of the headset's eye (VrFsr3AreaPercents);
    /// drawn at that times the mode, per side (from the next start)
    uint32_t fsr3Area        = 2;
    /// 19/11: FSR 1's anti-aliasing: 0 MSAA 4x (as before), 1 MSAA 2x, 2 SMAA (the game's MSAA off), 3 none (from the next start)
    uint32_t antiAliasing    = 0;
    bool     fsr3AreaSet     = false;   // 19/11: written in the file, carried from RenderScale, or chosen in the menu
    /// 19/11: an extra CAS after FSR 3.1 (VrFsr3ExtraCasValues, 0 off); soft alpha-tested foliage and fences
    uint32_t fsr3ExtraCas    = 0;
    bool     fsr3SoftAlpha   = true;
    bool     fsr3CleanDots   = true;
    /// 19/11 (user: the foliage not as with MSAA 4x + A2C): the game's MSAA with FSR 3.1 (0 off, 1 2x, 2 4x; from the next start)
    uint32_t fsr3Msaa        = 2;
    /// 19/11 (item C): the reactive mask of the transparent draws (particles, fire, smoke, water), VrFsr3TransparencyValues
    uint32_t fsr3Transparency = 2;
    /// 19/11 (item B): the hands and gun with the controllers' own motion
    bool     fsr3HandMotion  = true;
    /// 05/11: the game's resolution, a percentage of the headset's (0: d3d9.vrRenderScale); from the next start of the game
    uint32_t renderScale  = 0;
    /// 05/11: melee damage, a percentage of the game's
    uint32_t meleeDamage  = 60;
    /// 08/11: the XRE Vertibird's cabin, a percentage of its size in the game
    uint32_t vertibirdCabin = 50;
    /// 08/11: the Vertibird flown free: no limit to its nose, rolling over
    bool     vertibirdFree  = true;
    /// 09/11: the Vertibird's airframe, as seen from outside and from its windows: 0 the mod's, 1 and 2 ours in two paints
    uint32_t vertibirdModel = 1;
    uint32_t vertibirdCockpit = 0;   // 0 the current cabin, 1 the round portholes
    /// 20/11 (user: "import it so I pick between the two in the game"): the P-51 drawn as 0 itself, 1 our Stearman, 2 our Maule
    uint32_t planeModel = 1;
    /// 29/11 (user: "import this car like the airplanes"): the Halo Warthog drawn as 0 itself, 1 the Barbie car (1956), 2 the buggy (30/11)
    uint32_t carModel = 0;
    /// 20/11 (user: "raise the aircraft so the windows are right in my view"): cm each model is raised over the eyes
    int32_t  planeLiftStearman = 0;
    int32_t  planeLiftMaule = 0;   // 20/11 later: +15 sank the body into the seat
    /// 20/11 (user: "the window is not right ... these aircraft may be small"): each model's size, %, grown round its seat
    int32_t  planeSizeStearman = 115;
    int32_t  planeSizeMaule = 120;
    /// 06/11: the VR menu's language: 0 Portuguese, 1 English, 2 not chosen (as Windows speaks)
    uint32_t language     = 2;
    uint32_t fsrContrast  = 4;
    /// 27/10: the colour, positions in VrColourCoolValues and VrColourSaturationValues
    uint32_t colourCool       = 2;
    /// 22/11: the outdoor fog's distances x VrFogFactors[fogLevel] (0: the game's)
    uint32_t fogLevel         = 0;
    uint32_t colourSaturation = 2;
    /// 27/10: how far behind the eyes the body stands, a position in VrBodyBehindValues
    uint32_t bodyBehind       = 7;   // 18/11: 28 cm by default (the user's tuned value; was 3 = 12 cm)
    /// 18/11: the view above the body, a position in VrViewAboveValues
    uint32_t viewAbove        = 5;   // 0 cm (VrViewAboveValues, declared below)
    /// 27/10: melee weapons tilted forward in the hand, a position in VrMeleeTiltValues
    uint32_t meleeTilt        = 0;
    /// 28/10: seated, the view lowered more with the right stick held, a position in VrSeatedDepthValues
    uint32_t seatedDepth      = 0;
    /// 28/10: the world keeps running with the Pip-Boy open
    bool     livePipBoy       = true;
    /// 29/10: the Pip-Boy's screen in front of the player instead of on the wrist
    bool     pipBoyInFront    = false;
    /// 11/11: the Pip-Boy opens by raising the wrist (true) or by looking at it (false)
    bool     pipBoyWrist      = true;
    /// 12/11: the closed Pip-Boy's glass keeps the last image of the open one (true) or is the game's (false)
    bool     pipBoyGlass      = true;
    /// 12/11 (user: walking with the Pip-Boy open, it must not take his buttons): open, the Pip-Boy takes the sticks and buttons only while the
    /// right hand is near its screen (true; the left stick walks otherwise), or always, as before (false)
    bool     pipBoyHandInput  = true;
    /// 05/12 (user: going down the Pip-Boy's items the right stick changed its tab): the menus' stick dominant-axis lock:
    /// 0 off, 1 normal, 2 strong; -1 = not chosen in the menu (d3d9.vrMenuStickLock rules)
    int32_t  menuStickLock    = -1;
    /// 05/12 (user: the mod's motorcycles stiff to turn): the two-wheelers' turn assist 0 the mod's own, 1 moderate, 2 strong; -1 = not chosen
    /// in the menu (d3d9.vrDrivablesBikeTurnAssist rules)
    int32_t  bikeTurnAssist   = -1;
    /// 06/12 (the power armour's weight, vr_power_armor.cpp; vrPowerArmorWeight): no fall damage, the landing's impact, the steps' rumble
    /// worn in it: 0 off, 1 on; -1 = not chosen in the menu (d3d9.vrPowerArmorNoFallDamage / Impact / StepRumble rule)
    int32_t  paNoFall         = -1;
    int32_t  paImpact         = -1;
    int32_t  paSteps          = -1;
    /// 06/12: the power armour's dashboard (vrPowerArmorDash): -1 the key, 0 off, 1 on; its height step 0..4 (-10, -5, 0, +5, +10 cm)
    int32_t  paDash           = -1;
    uint32_t paDashHeight     = 2;
    /// 06/12 round 2: its size step 0..4 (80, 90, 100, 110, 120 %)
    uint32_t paDashSize       = 2;
    /// 06/12: the power armour helmet's inside (vr_pa_helmet.cpp): on, glass, size step, forward step, up step, look limits, inertia;
    /// -1 = not chosen in the menu (the d3d9.vrPaHelmet* keys)
    int32_t  paHelmet[7]      = { -1, -1, -1, -1, -1, -1, -1 };
    /// 06/12: its model (0 by the helmet, 1 t51b, 2 t45d, 3 enclave, 4 enclave_clean, 5 t60, 6 raider, 7 overboss; -1 not chosen)
    int32_t  paHelmetModel    = -1;
    /// 05/12 night (perf-0512): the game's Settings > VR rows, saved (-1 = never chosen: dxvk.conf's d3d9.vrFovRender / vrBodyCameraTracking /
    /// vrBodyTurnModwvr / vrBodyLegSteps / vrHandTracking / vrThumbrestTouch rule): Fov Render % (0-100 by 5), the others 0/1
    int32_t  fovRender        = -1;
    int32_t  cameraTracking   = -1;
    int32_t  bodyTurn         = -1;
    int32_t  legSteps         = -1;
    int32_t  handTracking     = -1;
    int32_t  thumbrest        = -1;
    /// 06/12 (user: "SIM", save the Frame Gen row): our OpenXR frame gen (the VR menu's Visual > Frame Gen and the game's Settings > VR row);
    /// -1 = never chosen (dxvk.conf's d3d9.vrOpenXrFrameGen), 0 off, 1 on
    int32_t  frameGen         = -1;
    /// 06/12 (the menu slimmed): the simple (false) or the complete menu; the VR menu's session-only rows now saved (-1 = never chosen:
    /// dxvk.conf's d3d9.vrBodyNeckLock / d3d9.vrScopeModwvr12 / d3d9.vrHolsterInsideHaptic rule)
    bool     menuFull         = false;
    int32_t  neckLock         = -1;
    /// 06/12 (user, seated: standing up raised the character): the VR menu's "Jogar: sentado / em pé": 0 automatic, 1 seated (as before), 2 standing
    uint32_t seatedStand      = 0;
    int32_t  scopeModwvr12    = -1;
    int32_t  holsterHaptic    = -1;
    /// 06/12: the VR menu's "Barulho da arma ao sacudir" (-1 = never chosen: dxvk.conf's d3d9.vrGunRattle rules)
    int32_t  gunRattle        = -1;
    /// 06/12: the VR menu's "Balas de verdade" (-1 = never chosen: dxvk.conf's d3d9.vrRealBullets rules)
    int32_t  realBullets      = -1;
    /// 07/12 (armasolta0712): the VR menu's "Arma solta com física" (-1 = never chosen: dxvk.conf's d3d9.vrLooseGun rules)
    int32_t  looseGun         = -1;
    /// 07/12 (npcfrente0712): the VR menu's "NPCs lutam de frente" (-1 = never chosen: dxvk.conf's d3d9.vrMeleeAiFaceOn rules)
    int32_t  meleeAiFaceOn    = -1;
    /// 07/12 (spidy0712): "Soco: só golpes para dentro", "Pausa de impacto no golpe", "Vibração do golpe pela força" (-1 = never chosen:
    /// dxvk.conf's d3d9.vrPunchInward / d3d9.vrHitStop / d3d9.vrMeleeHapticByForce rule)
    int32_t  punchInward      = -1;
    int32_t  hitStop          = -1;
    int32_t  meleeHapticForce = -1;
    /// 07/12 (combo0712): "Soco: combo com finalizador", "Finalizador derruba", "Soco: som de impacto forte", "Soco: efeito no impacto"
    /// (0/1) and "Pausa de impacto: força" (percent, 50 to 200) (-1 = never chosen: dxvk.conf's d3d9.vrPunchCombo /
    /// d3d9.vrPunchFinisherKnockdown / d3d9.vrPunchImpactSound / d3d9.vrPunchImpactFx / d3d9.vrHitStopStrength rule)
    int32_t  punchCombo       = -1;
    int32_t  punchFinisherKnockdown = -1;
    int32_t  punchImpactSound = -1;
    int32_t  punchImpactFx    = -1;
    int32_t  hitStopStrength  = -1;
    /// 07/12 (gatilho0712): "Gatilho: histerese", "Mãos: suavizar tremor", "Duas mãos: foco na mira" (-1 = never chosen: dxvk.conf's
    /// d3d9.vrTriggerHysteresis / d3d9.vrHandSmoothing / d3d9.vrTwoHandFocus rule)
    int32_t  triggerHysteresis = -1;
    int32_t  handSmoothing     = -1;
    int32_t  twoHandFocus      = -1;
    /// 07/12 (perf0712c): the VR menu's "Controles: não esperar o VD" (-1 = never chosen: dxvk.conf's d3d9.vrOpenXrInputNoWait rules)
    int32_t  inputNoWait      = -1;
    /// 06/12: the VR menu's "Rastro das balas: espessura", the times (1-4; -1 = never chosen: dxvk.conf's d3d9.vrTracerWidth rules)
    int32_t  tracerWidth      = -1;
    /// 06/12 b: the VR menu's "Rastro das balas: comprimento" (1 Curto, 2 Médio, 3 Longo; -1 = never chosen: d3d9.vrTracerLength rules)
    int32_t  tracerLength     = -1;
    /// 06/12: "Câmera lenta: modo" (0 ours, 1 as the Native Bullet Time add-on, 06/12 d: 2 Pulso, as the Wrist Boy add-on; -1 = never chosen: d3d9.vrBulletTimeMode)
    int32_t  bulletTimeMode   = -1;
    /// 06/12: "Câmera lenta: botão" (0 right stick's click, 1 right B; -1 = never chosen: d3d9.vrBulletTimeButton)
    int32_t  bulletTimeButton = -1;
    /// 06/12 d: "Câmera lenta no pulso" (0 off, 1 on; -1 = never chosen: d3d9.vrBulletTimeWrist)
    int32_t  bulletTimeWrist  = -1;
    /// 12/11: the Pip-Boy's inventory list rebuilt when the inventory changes with it open (true), or the game's only (false)
    bool     pipBoyListRefresh = true;
    /// 12/11 (test): the closed Pip-Boy's glass shows the game's hidden Pip-Boy menu, live (vr_pipboy_always_on); off by default
    bool     pipBoyAlwaysOn   = false;
    bool     parachuteThird   = false;
    /// 09/11: the game's blood on the screen when hit
    bool     bloodOnScreen    = true;
    /// 24/11: MODWVR's blood (our gore: the body map, runs, drops, spurts, stains) on or off; its drops' level (0 high .. 3 off)
    bool     modwvrBlood      = true;
    uint32_t bloodDrops       = 0;
    /// 06/12 (user: the scoped guns tremble): 'Luneta: estabilizar a mira' 0 off, 1 light, 2 medium, 3 strong
    uint32_t scopeSteady      = 2;
    /// 06/12 (user: "many weapons tremble a lot"): 'Estabilizar armas na m\xC3\xA3o' 0 off, 1 light, 2 medium (both hands on a gun, not sighting)
    uint32_t heldSteady       = 0;
    /// 06/12 (the wrist flashlight, vr_flashlight.cpp): on/off; brightness step (0.7 / 1.0 / 1.3 / 1.6 / 2.0), reach (10 / 15 / 25 / 35 m),
    /// beam (20 / 32 / 45 / 60 degrees): Filthy Flashlight's defaults 1.3, 15 m, 32 degrees
    bool     flashlight       = true;
    uint32_t flashlightPower  = 2;
    uint32_t flashlightReach  = 1;
    uint32_t flashlightBeam   = 1;
    /// 17/11 (user: "the wheel on right grip + trigger does not work; an option: holsters or the wheel"): swapping weapons by the holsters (0),
    /// by the wheel (1: no holsters, the weapon follows the game, the right grip is free) or both (2: today's)
    uint32_t weaponSwap       = 2;
    /// 17/11 (user: "coronhada" and "defesa" with the gun): the gun's butt / side strikes what it hits when swung fast; the gun held across an NPC's melee swing parries it
    bool     gunBash          = true;
    bool     gunParry         = true;
    /// 10/11: lying down by the right stick (0), for real with the body tracked (1), or both (2)
    uint32_t lieMode          = 2;
    /// 10/11: lying, the view's height over the floor (step i: 20 + 5i cm) and along the body (step i: -30 + 5i cm)
    uint32_t lieEyeHeight     = 7;
    uint32_t lieEyeAhead      = 6;
    /// 10/11: lying and moving, the legs' pace (step i: 25 + 25i % of MODWVR's) and their sideways share (step i: 25i %)
    uint32_t lieLegSpeed      = 1;
    uint32_t lieLegSide       = 1;
    // 09/11: the simulated pilot (d3d9.vrNetBot's), from the menu; at the game's next start
    bool     testPilot        = false;
    /// 09/11 (user, co-op): the players' voices, and how loud one must speak to be sent (0 sensitive to 2)
    bool     coopVoice        = true;
    /// 10/11: the co-op's parts: the other player's body and hands; the NPCs' physics (acts, cuts, wounds, drags, holds, bone by bone).
    /// 12/11: their menu rows were removed; always on (vr_options_file.cpp forces an ini with 0 back to 1)
    bool     netPose          = true;
    bool     netNpcPhysics    = true;
    /// 10/11 (user, co-op: "hold my friend too, as the NPCs, pull him"): the other player's hand may pull us
    bool     netLetPull       = true;
    /// 12/11 (co-op): the other player's name over his head in VR (a downed one's plate shown either way)
    bool     netNameTags      = true;
    uint32_t voiceGate        = 1;
    /// 30/10: the magazines' grips adjusted by hand in the game (the right grip drags, the stick curls the fingers)
    bool     gripEdit         = false;
    /// 31/10: the melee weapons' grips adjusted by hand in the game (the left grip moves the weapon in the right hand)
    bool     meleeGripEdit    = false;
    /// 02/11 (user: V.A.T.S.'s cameras, optional in the VR menu): the bullet time's last marked shot seen from a
    /// camera: 0 none, 1 beside the NPC, 2 riding the bullet, 3 a slow zoom on him, 4 one of them by chance
    uint32_t vatsCamera       = 0;
    /// 31/10: the hand's place on the NPCs' parts held adjusted by hand (the other hand's grip moves it)
    bool     holdEdit         = false;
    /// 03/12 (user: comfort in vehicles, the VR menu's 'Conforto no veiculo' tab; vr_ride_comfort.cpp): -1 = never chosen in the menu,
    /// dxvk.conf's d3d9.vrRide* keys rule; else the menu's choice (saved here, it wins over dxvk.conf)
    int32_t  rideLazyChase     = -1;   // the lazy third-person camera: 0 off, 1 on
    int32_t  rideLazyRadius    = -1;   // its dead zone's radius at rest, cm
    int32_t  rideHorizonGround = -1;   // first person in a car / bike / tank: % of the horizon kept level (0 locked to the vehicle)
    int32_t  rideHorizonAir    = -1;   // the same in an aircraft's cockpit
    int32_t  rideRestFrame     = -1;   // the rest frame in vehicle third person: opacity %, 0 off
    int32_t  ridePerf          = -1;   // the vehicle performance mode: 0 off, 1 light, 2 medium, 3 strong
    /// 05/12 (vr_game_settings.cpp, the MODWVR game profile): shadows, water reflections, decals, LOD distances, loading 1 ms; -1 = never
    /// chosen in the menu (dxvk.conf's d3d9.vrModwvr* keys rule), else 0 / 1 (saved here, it wins over dxvk.conf)
    int32_t  modwvrGame[5]     = { -1, -1, -1, -1, -1 };
    /// 06/12 round 15 (perf-0512): 'Sombras de personagens': 0 the game's own (default), 1 12, 2 8, 3 4, 4 2, 5 none
    int32_t  actorShadows      = 0;
    /// 06/12 round 19 (perf-0512): 'Aeronaves: alcance dos objetos': 0 automatic (default), 1 strong (as before), 2 very strong
    int32_t  aircraftReach     = 0;
    /// 05/12 (fsr-certo-0512): the image mode (0 FSR 1 + MSAA, 1 FSR 3.1 temporal the MODWVR way) and its quality (0 Quality 1.5,
    /// 1 Balanced 1.7, 2 Performance 2.0); -1 = never chosen in the menu (dxvk.conf's d3d9.vrImageMode / vrImageQuality rule); from the next start
    int32_t  imageMode         = -1;
    int32_t  imageQuality      = -1;
    /// 08/12 (fsr4-0812; user: "exactly as MODWVR's FSR 4"): "Imagem: como o MODWVR (FSR 4)" (0 off, 1 on), its resolution (% a side of
    /// MODWVR's base, 100-275 by 5) and ratio (0 Quality 1.5, 1 Balanced 1.7, 2 Performance 2.0); -1 = never chosen; from the next start
    int32_t  modwvrImage        = -1;
    int32_t  modwvrImageRes     = -1;
    int32_t  modwvrImageQuality = -1;
    /// 05/12 stage 1: the external upscaler (0 off, 1 FSR 4 (AMD), 2 DLSS (NVIDIA)), its quality (0..2) and output (0 automatic, 1 the eye,
    /// 2 the menu's Resolution); -1 = never chosen; from the next start
    int32_t  upscalerHost        = -1;
    int32_t  upscalerHostQuality = -1;
    int32_t  upscalerHostOutput  = -1;
    /// 05/12 quality round: quality also 3 = native AA 1.0, 4 = ultra quality 1.3; the host's sharpening (FSR 4's RCAS): 0 off,
    /// 1 0.25, 2 0.5 (as before), 3 0.75, 4 1.0; -1 = never chosen (0.5); live
    int32_t  upscalerHostSharpness = -1;
    /// 05/12 round 6b: Virtual Desktop SSW compatible (0 off, 1 on; -1 never chosen = dxvk.conf's d3d9.vrOpenXrSswCompatible); live
    int32_t  sswCompatible = -1;
    int32_t  rideCameraMode    = -1;   // 04/12: the third-person camera: 0 as before, 1 smooth, 2 reposition (... 5 rigid, 08/12: 6 rigid smooth)
    int32_t  rideChaseVignette = -1;   // 04/12: the edges darkened by the third-person camera's turn: max %, 0 off
    int32_t  rideCadence       = -1;   // 04/12 d: new frames on an even slot grid: 0 off, 1 in vehicles, 2 always
    /// 05/12 build A: the helicopters' rows (-1 = not chosen: dxvk.conf's d3d9.vrHeli* rule): the personal 12/13's flight (0 free, 1 forces),
    /// their stick in the hands (0/1); the helicopters' (8-13) stick sensitivity (%, 50-200) and inverted nose (0/1)
    int32_t  heliFlightModel   = -1;
    int32_t  heliStickFlying   = -1;
    int32_t  heliSensitivity   = -1;
    int32_t  heliInvertPitch   = -1;
    int32_t  heliAutoLevel     = -1;   // 05/12 A2: 0 off, 1 slow, 2 fast
    int32_t  heliHudSize       = -1;   // 05/12 C: the game's HUD's size (%)
    int32_t  heliHudDrop       = -1;   // 05/12 C: its top under the line of sight (degrees)
    int32_t  heliGunSim        = -1;   // 05/12 guns: our own rounds (0/1)
    int32_t  heliGunSpread     = -1;   // the cone (row index: 0 1 2 3 5 8 12.5 mrad)
    int32_t  heliGunSplash     = -1;   // the splash (row index: 0 0.5 0.75 1 1.5 2 m)
    int32_t  heliCannonBlast   = -1;   // the Apache cannon's blast (row index: 0 2 3 4 6 8 m)
    int32_t  heliRocketShrink  = -1;
    int32_t  heliGunSpeed      = -1;   // 06/12: the guns' rounds: 0 Forefront's, 1 fast, 2 instant   // the rockets' explosion: 0 the game's (14 m), 1 Forefront's (5 m)
    int32_t  jetStickFlying    = -1;   // 05/12: the personal jet: stick and throttle in the hands (0/1)
    int32_t  jetSensitivity    = -1;   // its stick's sensitivity (%, 50-200)
    int32_t  jetInvertPitch    = -1;   // its nose inverted (0/1)
    int32_t  jetAutoVtol       = -1;   // the automatic VTOL (0/1)
    int32_t  jetArcade         = -1;   // 05/12 B: its flight: 1 arcade (the game's feel), 0 physical
    int32_t  jetHud            = -1;   // its HUD (0/1)
    int32_t  jetHudSize        = -1;   // its HUD's size (%, 20-100)
    int32_t  jetHudDrop        = -1;   // its HUD's top under the line of sight (degrees)
    int32_t  tankAim           = -1;   // 05/12 B: the personal tanks: the aim (0 head, 1 right hand, 2 head + right stick smooth, 3 snap)
    int32_t  tankStickMode     = -1;   // driving: 0 the game's (toward where the left stick points), 1 classic
    int32_t  tankThird         = -1;   // boarding into the third person (0/1)
    int32_t  tankSeatButton    = -1;   // the next seat: 0 B, 1 the right stick's click, 2 none
    int32_t  tankCrewDies      = -1;   // the crew dies with the tank (0/1)
    int32_t  tankHudSize       = -1;   // the HUD's panel size (%, 20-100)
    int32_t  tankHudDrop       = -1;   // the panel under the gaze (degrees)
    int32_t  tankHud           = -1;   // the HUD (0/1)
    int32_t  tankSeatHeight    = -1;   // 05/12 C: in the hatch: 0 inside, 1 head out
    int32_t  tankFireAligned   = -1;   // 05/12 D: 0 fire always, 1 only with the barrel on the aim point
    int32_t  tankHideBody      = -1;   // 05/12 D: our body hidden in the tanks (0/1)
    int32_t  tankStickSpeed    = -1;   // 05/12 E: the right stick's turn in the tanks (deg/s)
    int32_t  tankRightStick    = -1;   // 06/12: the right stick: 0 turns the hull, 1 only the view / turret, 2 nothing
    int32_t  tankBlastRadius   = -1;   // 06/12: the shell's blast radius (m)
    int32_t  tankBlastDamage   = -1;   // 06/12: the shell's blast damage (HP)
    int32_t  rideReproject     = -1;   // 04/12: a repeated frame in a vehicle view turned by the camera's turn: 0 off, 1 on, 2 the other sign (A/B)
    int32_t  rideFirstYaw      = -1;   // 04/12 e: first person in a ground vehicle, the vehicle's turn smoothed in the view: 0 off, 1 normal, 2 strong, 3 most, 4 by steps (04/12 f)
    int32_t  rideFirstVignette = -1;   // 04/12 e: first person in a ground vehicle, the edges darkened by its turn: max %, 0 off
    int32_t  rideChaseYaw      = -1;   // 04/12 e: the third-person camera's turn smoothing: 1 normal, 2 strong, 3 most
    int32_t  rideStepDeg       = -1;   // 04/12 f: the vehicle's turn by steps: the step, degrees
    int32_t  rideStepBlink     = -1;   // 04/12 f: a blink at each step: 0 off, 1 on
    int32_t  rideFirstSway     = -1;   // 04/12 g: first person, New Vegas Drivables ground rides: the seat's jolts absorbed: 0 off, 1 on

    /// 28/10 (as LIME's): a player's body, calibrated once
    struct Profile {
      bool     calibrated     = false;
      /// Standing, the eyes over the real floor; the arms out, the hands' height and how far apart (m)
      float    eyeHeight      = 0.0f;
      float    shoulderHeight = 0.0f;
      float    span           = 0.0f;
      /// Positions in VrAimAngleValues and VrWorldSizeValues
      uint32_t aimAngle       = VrAimAngleDefault;
      uint32_t worldSize      = VrWorldSizeDefault;
    };

    /// The player playing, and each one's body
    uint32_t profile          = 0;
    Profile  profiles[VrProfileCount];
  };

  /// 27/10: the scope views of the options page
  constexpr uint32_t VrScopeTintCount = 4;
  /// 05/12: the scopes' markings of the options page (off, green marks, thermal with the marks)
  constexpr uint32_t VrScopeMarkCount = 3;
  /// 05/12: the night vision's pictures (green marks, white hot, black hot)
  constexpr uint32_t VrNightVisionModeCount = 3;

  /// 27/10: FSR 1's sharpness (OptiScaler's: 1 FSR 1's most) and contrast of the options page's positions
  constexpr uint32_t VrFsrSharpnessSteps = 7;
  constexpr float    VrFsrSharpnessValues[VrFsrSharpnessSteps] = { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f, 1.15f, 1.3f };
  /// 18/11: the sharpening's kinds and AMD CAS's strengths
  constexpr uint32_t VrSharpenModeCount = 3;
  constexpr uint32_t VrCasStrengthSteps = 4;
  constexpr float    VrCasStrengthValues[VrCasStrengthSteps] = { 0.25f, 0.5f, 0.75f, 1.0f };
  /// 19/11: FSR 3.1's menu: drawn size per side (native AA, Quality, Balanced, Performance, Ultra performance), mip bias
  /// (the first: AMD's log2(scale) - 1), reactive value, near distance (m), velocity factor
  constexpr uint32_t VrFsr3MsaaSteps     = 3;
  constexpr uint32_t VrFsr3TransparencySteps = 4;
  constexpr float    VrFsr3TransparencyValues[VrFsr3TransparencySteps] = { 0.0f, 2.0f, 4.0f, 8.0f };
  constexpr uint32_t VrFsr3ExtraCasSteps = 5;
  constexpr float    VrFsr3ExtraCasValues[VrFsr3ExtraCasSteps] = { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f };
  constexpr uint32_t VrFsr3AreaSteps     = 8;
  /// 19/11: FSR 1's anti-aliasing (VrOptions::antiAliasing): MSAA 4x, MSAA 2x, SMAA, none
  constexpr uint32_t VrAntiAliasingSteps = 4;
  constexpr uint32_t VrFsr3AreaPercents[VrFsr3AreaSteps] = { 50, 75, 100, 125, 150, 175, 185, 200 };
  constexpr uint32_t VrFsr3QualitySteps  = 5;
  constexpr float    VrFsr3Scales[VrFsr3QualitySteps] = { 1.0f, 0.67f, 0.59f, 0.5f, 0.333f };
  constexpr uint32_t VrFsr3SharpnessSteps = 11;
  constexpr uint32_t VrFsr3MipBiasSteps  = 6;
  constexpr float    VrFsr3MipBiases[VrFsr3MipBiasSteps] = { 1.0f, -0.5f, -1.0f, -1.5f, -2.0f, 0.0f };
  constexpr uint32_t VrFsr3ReactiveSteps = 3;
  constexpr float    VrFsr3ReactiveValues[VrFsr3ReactiveSteps] = { 0.0f, 0.5f, 0.9f };
  constexpr uint32_t VrFsr3NearSteps     = 3;
  constexpr float    VrFsr3NearMetres[VrFsr3NearSteps] = { 0.5f, 1.0f, 1.5f };
  constexpr uint32_t VrFsr3VelocitySteps = 5;
  constexpr float    VrFsr3VelocityValues[VrFsr3VelocitySteps] = { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f };
  /// 19/11: FSR temporal's drawn size per side: Quality 67 %, Balanced 59 %, Performance 50 %
  constexpr uint32_t VrTemporalQualitySteps = 3;
  constexpr float    VrTemporalScales[VrTemporalQualitySteps] = { 0.67f, 0.59f, 0.5f };
  constexpr uint32_t VrFsrContrastSteps = 7;
  constexpr float    VrFsrContrastValues[VrFsrContrastSteps] = { 0.0f, -0.5f, -1.0f, -1.5f, -2.0f, -3.0f, -4.0f };

  /// 27/10: the options page's colour: cooler (the game's yellow out) and saturation
  // 22/11 (user: "remove the fog? daytime is the worst"): the outdoor fog pushed away
  constexpr uint32_t VrFogSteps = 5;
  constexpr float    VrFogFactors[VrFogSteps] = { 1.0f, 1.5f, 2.0f, 4.0f, 50.0f };
  constexpr uint32_t VrColourCoolSteps = 6;
  constexpr float    VrColourCoolValues[VrColourCoolSteps] = { 0.0f, 0.5f, 1.0f, 1.5f, 2.0f, 3.0f };
  /// 27/10: the melee weapons' tilt forward in the hand (degrees)
  constexpr uint32_t VrMeleeTiltSteps = 7;
  constexpr float    VrMeleeTiltValues[VrMeleeTiltSteps] = { 0.0f, 15.0f, 30.0f, 45.0f, 60.0f, 75.0f, 90.0f };

  /// 18/11: the view above the body (cm): the eyes this much higher over the drawn body, steps of 2 from -10 to +40, the default 0 at position 5
  constexpr uint32_t VrViewAboveSteps = 26;
  constexpr float    VrViewAboveValues[VrViewAboveSteps] = { -10.0f, -8.0f, -6.0f, -4.0f, -2.0f, 0.0f, 2.0f, 4.0f, 6.0f, 8.0f, 10.0f, 12.0f, 14.0f, 16.0f, 18.0f, 20.0f, 22.0f, 24.0f, 26.0f,
    28.0f, 30.0f, 32.0f, 34.0f, 36.0f, 38.0f, 40.0f };
  constexpr uint32_t VrViewAboveDefault = 5;

  /// 27/10: the body behind the eyes (cm)
  constexpr uint32_t VrBodyBehindSteps = 9;
  constexpr float    VrBodyBehindValues[VrBodyBehindSteps] = { 0.0f, 4.0f, 8.0f, 12.0f, 16.0f, 20.0f, 24.0f, 28.0f, 32.0f };
  constexpr uint32_t VrColourSaturationSteps = 7;
  constexpr float    VrColourSaturationValues[VrColourSaturationSteps] = { 0.9f, 1.0f, 1.15f, 1.3f, 1.45f, 1.6f, 1.8f };

  /// Slowest smooth turning speed of the options page, in degrees per second
  constexpr float    VrSmoothTurnSpeedMin   = 30.0f;
  /// Difference between two positions of the options page's slider
  constexpr float    VrSmoothTurnSpeedStep  = 30.0f;
  /// Number of positions of the options page's slider
  constexpr uint32_t VrSmoothTurnSpeedSteps = 12;

  /**
   * \brief Returns the slider position that is closest to a speed
   *
   * \param [in] speed Speed in degrees per second, which does not have
   *    to be one of the slider's positions
   */
  uint32_t vrSmoothTurnSpeedToStep(float speed);

  /**
   * \brief Returns the speed of a slider position
   *
   * \param [in] step Position, at most \c VrSmoothTurnSpeedSteps - 1
   */
  float vrSmoothTurnStepToSpeed(uint32_t step);

  /// Smallest Pip-Boy size of the options page: the game's size
  constexpr float    VrPipBoyScaleMin   = 1.0f;
  /// Difference between two Pip-Boy sizes of the options page
  constexpr float    VrPipBoyScaleStep  = 0.25f;
  /// Number of Pip-Boy sizes of the options page, up to twice the game's size
  constexpr uint32_t VrPipBoyScaleSteps = 5;

  /**
   * \brief Returns the Pip-Boy size of the options page closest to a factor
   *
   * \param [in] scale Factor of the game's size, which does not have to be
   *    one of the page's sizes
   */
  uint32_t vrPipBoyScaleToStep(float scale);

  /**
   * \brief Returns the factor of a Pip-Boy size of the options page
   *
   * \param [in] step Size, at most \c VrPipBoyScaleSteps - 1
   */
  float vrPipBoyStepToScale(uint32_t step);

  /**
   * \brief Reads the options from the content of an options file
   *
   * The format is one \c name=value line per option, with \c [section]
   * lines, blank lines and lines starting with \c ; or \c # ignored. Names
   * are not case sensitive. Options that are missing or have a value that
   * is not a number keep the value \c options holds.
   *
   * \param [in] text Content of the file
   * \param [in,out] options Options to update
   */
  void vrParseOptions(const std::string& text, VrOptions& options);

  /**
   * \brief Writes the options as the content of an options file
   */
  std::string vrFormatOptions(const VrOptions& options);

}
