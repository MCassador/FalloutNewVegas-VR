#pragma once

#include <cstdint>

#include "vr_math.h"

namespace dxvk {

  /**
   * \brief 27/10 (user: "the sights are not in the game's real sights, see each model and draw it inside the real
   *    sight, one by one"): the eyepieces of the game's and the DLCs' scopes, each measured on its model
   *    (meshes\weapons from the game's archives and the loose ones, read by fnvvr-build/scopes): the circle fitted to
   *    the tube's rear end, checked on a cut of it.
   *
   * A scope is known by the mesh carrying it (its name and its vertex count): a part of its own (a hunting rifle's
   * HuntingRifleScope:0, the sniper rifle's), or the gun's own mesh (the All American's ACOG, the anti-materiel
   * rifle's, the Gauss rifle's...). The eyepiece is in that mesh's own space (as its vertices), its radius in its
   * units. A known model (its biggest mesh) carrying none of them has no scope, whatever the game's flag says (the
   * hunting rifle without its scope, the 9mm pistol...).
   */
  struct VrScopeEyepiece {
    const char* mesh;
    uint32_t    vertices;
    VrVector3   eyepiece;
    float       radius;
  };

  struct VrScopeBody {
    const char* mesh;
    uint32_t    vertices;
  };

  constexpr VrScopeEyepiece ScopeEyepieces[] = {
    // 29/10 (user: "some scopes not on the gun's real sight, redo them"; the log: the G3SG/1's eye 21 cm behind the
    // eyepiece found, 1 cm off its line, the first part named for a scope its mount): Weapons of the New Millenia's
    // scopes, their rear lens measured on their models (scratchpad wotnm_eyepieces*.py)
    { "Lens:0", 54, { -1.324f, 0.007f, 10.920f }, 0.87f },      // G36K (the rear lens -1.9 cm, 15.6 up)
    { "Lens:0", 18, { -5.560f, 10.442f, -0.012f }, 0.95f },     // AUGA1 (-8.2 cm, 14.9 up)
    { "ScopeLens", 74, { -7.827f, 12.111f, 0.000f }, 0.98f },   // G3SG1_SCP (-11.3 cm, 17.3 up)
    { "ScopeLens:0", 98, { 3.525f, 10.080f, 0.065f }, 1.33f },  // M14+SC (4.8 cm, 14.4 up)
    { "ScopeLens:0", 44, { -1.120f, 10.957f, 0.000f }, 1.22f }, // L96 (-1.6 cm, 15.7 up)
    { "Scope:0", 4958, { -6.790f, 10.600f, -0.320f }, 0.98f },  // the PSO-1 of VSSSC and AN94SC (-9.7 cm, 15.2 up)
    { "RLens:0", 49, { -5.370f, 12.061f, 0.007f }, 1.11f },     // CAWS (-8.0 cm, 17.2 up)
    { "HuntingShotgun:0", 5031, { 10.626f, 11.666f, -0.040f }, 0.84f },  // nvdlc01weapholorifle.nif
    { "##RGScope:0", 283, { -2.170f, -0.100f, -19.860f }, 1.98f },  // nvdlc04redglare.nif
    { "Regular_Scope", 789, { 0.650f, 10.360f, -0.099f }, 1.24f },  // nvdlc05weapnvhuntingrevolvercustom.nif
    { "Scope", 816, { -3.360f, -37.403f, 0.020f }, 1.30f },  // plasmadefender123.nif
    { "LightMachineGun:0", 3042, { -4.510f, 13.125f, 0.049f }, 1.18f },  // nvdlc05bozarmachinegun.nif
    { "AntiMaterialRifle:0", 2739, { -0.110f, 10.340f, 0.000f }, 1.21f },  // nvdlc051stpersonweapantimaterialriflemod_1.nif
    { "AntiMaterialRifle:0", 2460, { -0.110f, 10.340f, 0.000f }, 1.21f },  // nvdlc051stpersonweapantimaterialriflemod_12.nif
    { "AntiMaterialRifle:0", 2388, { -0.110f, 10.340f, 0.000f }, 1.21f },  // nvdlc051stpersonweapantimaterialriflemod_123.nif
    { "Object01:0", 1008, { 1.334f, 8.219f, 0.959f }, 0.80f },  // 44magnumrevolvergo.nif
    { "Object01:0", 1026, { 1.334f, 8.219f, 0.959f }, 0.80f },  // 44magnumrevolverheavyframego.nif
    { "Scope:0", 831, { -3.560f, 8.830f, 0.000f }, 1.13f },  // 9mmextclipscp.nif
    { "HuntingRevolver:0", 1969, { 0.650f, 10.360f, -0.099f }, 1.24f },  // huntingrevolver.nif
    { "Marksman:0", 4747, { 1.080f, -0.000f, -10.100f }, 0.86f },  // marksman.nif
    { "LincolnRifle:1", 3320, { 1.750f, 16.046f, -19.692f }, 0.93f },  // cowboyrepeaterunique.nif
    { "GaussRifle:0", 2516, { 8.761f, 0.461f, -1.545f }, 1.31f },  // gaussrifle.nif
    { "HuntingRifleScope03:0", 1104, { 0.006f, 0.011f, 17.799f }, 1.31f },  // huntingrifleallmods.nif
    { "HuntingRifleScope:0", 1104, { -0.006f, 0.007f, 17.799f }, 1.31f },  // huntingriflescope.nif
    { "HuntingRifleScope01:0", 1104, { 0.006f, 0.011f, 17.799f }, 1.31f },  // huntingriflescopecustaction.nif
    { "HuntingRifleScope02:0", 1104, { -0.006f, 0.007f, 17.799f }, 1.31f },  // huntingriflescopeextmag.nif
    { "Scope:0", 809, { -8.558f, -0.004f, 1.512f }, 2.30f },  // laserriflescope.nif
    { "Box01:0", 809, { -8.558f, -0.004f, 1.573f }, 2.30f },  // laserriflescopeshifteroptics.nif
    { "SniperRifle:0", 6861, { 8.297f, 5.616f, -0.007f }, 1.30f },  // sniperrifle.nif
    { "SniperRifle:0", 6488, { 8.297f, 5.616f, -0.007f }, 1.30f },  // sniperriflecarbonfibersuppressor.nif
    { "SniperRifle:1", 933, { 8.297f, 5.616f, -0.007f }, 1.30f },  // sniperrifleunique.nif
    { "Scope:0", 638, { -6.450f, 1.548f, -0.000f }, 0.91f },  // trailcarbinescope.nif
    { "VarmintScope:0", 1594, { -1.400f, 10.140f, -0.000f }, 1.55f },  // varmintriflescopedsilencedext.nif
  };
  constexpr VrScopeBody ScopeKnownBodies[] = {
    { "HuntingShotgun:0", 5031 },  // nvdlc01weapholorifle.nif
    { "CyberdogGun_GO:4", 7280 },  // nvdlc03cyberdoggun_go.nif
    { "##MinigunGun:0", 5681 },  // nvdlc03fidogun.nif
    { "##RGLoader:0", 1237 },  // nvdlc04redglare.nif
    { "HuntingRevolver:0", 982 },  // nvdlc05weapnvhuntingrevolvercustommod3.nif
    { "PlasmaDefender:0", 2670 },  // plasmadefender123.nif
    { "PlasmaDefender:0", 3052 },  // plasmadefender13.nif
    { "PlasmaDefender:0", 2999 },  // plasmadefender23.nif
    { "PlasmaDefender:0", 3381 },  // plasmadefender3.nif
    { "LightMachineGun:0", 3042 },  // nvdlc05bozarmachinegun.nif
    { "AntiMaterialRifle:0", 2460 },  // nvdlc051stpersonweapantimaterialriflemod_12.nif
    { "AntiMaterialRifle:0", 2388 },  // nvdlc051stpersonweapantimaterialriflemod_3.nif
    { "HuntingRifle:0", 2172 },  // nvdlc051stpersonweapuniquehuntingrifle.nif
    { "##Binoculars:0", 1891 },  // binoculars.nif
    { "MagnumPistol:0", 1187 },  // 44magnumrevolverheavyframenoscopego.nif
    { "MagnumPistol:0", 1258 },  // 44magnumrevolvernoscope.nif
    { "Ninemm:0", 818 },  // 9mmextclip.nif
    { "Scope:0", 831 },  // 9mmscp.nif
    { "camera:0", 3536 },  // camera.nif
    { "HuntingRevolver:0", 1969 },  // huntingrevolver.nif
    { "ThatGun:0", 1647 },  // thatgun.nif
    { "LightMachineGun:0", 2579 },  // lightmachinegunext.nif
    { "Marksman:0", 4747 },  // marksmanext.nif
    { "AntiMaterialRifle:0", 2739 },  // antimaterialrifle.nif
    { "LincolnRifle:1", 3320 },  // cowboyrepeaterunique.nif
    { "##GaussRifleFront:0", 3263 },  // gaussrifle.nif
    { "##GaussRifleFront:0", 4085 },  // gaussrifleunique.nif
    { "HuntingRifle:0", 3309 },  // huntingrifleextmag.nif
    { "HuntingRifle:0", 2872 },  // huntingrifleextmagcustaction.nif
    { "HuntingRifle:0", 2841 },  // huntingriflescopecustaction.nif
    { "HuntingRifle:0", 3302 },  // huntingriflescopeextmag.nif
    { "LaserRifle:0", 3193 },  // laserriflescopebeamsplitter.nif
    { "LaserRifle:0", 2744 },  // laserrifleshifteropticsbeamsplitter.nif
    { "LaserRifle:0", 4724 },  // laserrifleunique.nif
    { "SniperRifle:0", 6861 },  // sniperriflecarbonfiber.nif
    { "SniperRifle:0", 6488 },  // sniperriflesuppressor.nif
    { "SniperRifle:0", 5393 },  // sniperrifleunique.nif
    { "TrailCarbine:0", 1925 },  // trailcarbinescope.nif
    { "VarmintRifle:0", 1349 },  // varmintriflesilext.nif
    { "VarmintScope:0", 1594 },  // varmintrifleunique.nif
  };


  /**
   * rief 19/11 (user: "the Bozar's scope was not changed to MODWVR's"): MODWVR 1.1.6's lens table (his
   *    MODWVR.dat, scopes.txt, "measured from the game's own meshes by tools/scopes.py"; used with his written permission of
   *    30/10), read as he reads it (modwvr-exato-luneta.md):
   *
   * keyed by the weapon's EDITOR ID (lower case: the game names a held weapon's model root 'Weapon <EditorID> (<FormID>)')
   * and its ExtraWeaponModFlags (0..7); the lens centre in that node's own space ('*' = the model root), its radius in
   * that node's units; the magnification he measured (his 1.1.6 sees through 2x / 4x / 8x, not this number).
   */
  struct VrModwvrScopeLens {
    const char* editorId;
    uint8_t     mask;
    const char* node;
    VrVector3   centre;
    float       radius;
    float       magnification;
  };

  constexpr VrModwvrScopeLens ModwvrScopeLenses[] = {
    { "dlc01uniqueweapinfiltrator", 0, "*", { -3.7640f, 11.3890f, 0.0600f }, 1.4910f, 2.86f },
    { "dlc01weapinfiltrator", 0, "*", { -3.7640f, 11.3890f, 0.0600f }, 1.4910f, 2.68f },
    { "dlc01weapinfiltrator", 1, "*", { -3.7640f, 11.3890f, 0.0600f }, 1.4910f, 2.68f },
    { "dlc01weapinfiltrator", 2, "*", { -3.7640f, 11.3890f, 0.0600f }, 1.4910f, 2.68f },
    { "dlc01weapinfiltrator", 3, "*", { -3.7640f, 11.3890f, 0.0600f }, 1.4910f, 2.68f },
    { "dlc01wernherweap44magnumscoped", 0, "*", { -0.5870f, 9.2780f, -0.0180f }, 1.0070f, 2.43f },
    { "dlc02weapgaussrifle", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "dlc02weapgaussriflewasteland", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "dlc02weapsniperrifle", 0, "##ScopeLens:0", { 8.4425f, 5.6143f, 0.0005f }, 1.3932f, 3.46f },
    { "modtest", 0, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "modtest", 1, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "modtest", 2, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "modtest", 3, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "modtest", 4, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "modtest", 5, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "modtest", 6, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "modtest", 7, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "nvdlc01weapgaussrifleelijah01", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "nvdlc01weapgaussrifleelijah10", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "nvdlc01weapgaussrifleelijah20", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "nvdlc01weapgaussrifleelijah30", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "nvdlc01weapgaussrifleelijah40", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "nvdlc01weapgaussrifleelijah50", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "nvdlc01weapholorifle", 0, "*", { 8.4080f, 11.3770f, 0.2150f }, 0.9440f, 2.86f },
    { "nvdlc01weapnv9mmpistoldean", 2, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "nvdlc01weapnv9mmpistoldean", 3, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "nvdlc01weapnv9mmpistoldean10plus", 2, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "nvdlc01weapnv9mmpistoldean10plus", 3, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "nvdlc01weapnv9mmpistoldean20", 2, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "nvdlc01weapnv9mmpistoldean20", 3, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "nvdlc01weapnv9mmpistoldean30", 2, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "nvdlc01weapnv9mmpistoldean30", 3, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "nvdlc01weapnv9mmpistoldean40", 2, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "nvdlc01weapnv9mmpistoldean40", 3, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "nvdlc01weapnv9mmpistoldean50", 2, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "nvdlc01weapnv9mmpistoldean50", 3, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "nvdlc03weapcyberdoggun", 0, "*", { 67.8138f, -8.0210f, -6.8458f }, 0.7041f, 2.43f },
    { "nvdlc03weapcyberdoggunfido", 0, "*", { 67.8139f, -8.4126f, -6.9936f }, 0.6639f, 2.43f },
    { "nvdlc03weaplaserriflenodrop", 2, "*", { 0.5070f, 14.9282f, -0.1200f }, 1.8888f, 5.83f },
    { "nvdlc03weaplaserriflenodrop", 3, "*", { 0.5070f, 14.9282f, -0.1200f }, 1.8888f, 5.83f },
    { "nvdlc03weaplaserriflenodrop", 6, "*", { 0.5070f, 14.8676f, -0.1200f }, 1.8888f, 5.83f },
    { "nvdlc03weaplaserriflenodrop", 7, "*", { 0.5070f, 14.8676f, -0.1200f }, 1.8888f, 5.83f },
    { "nvdlc03weapsniperrifleuniquechristine", 0, "##ScopeLens:0", { 8.4425f, 5.6143f, 0.0005f }, 1.3906f, 3.46f },
    { "nvdlc04weapredglare", 0, "*", { -1.5796f, 1.7595f, -19.8559f }, 1.0768f, 2.86f },
    { "nvdlc04weapredglare", 1, "*", { -1.5796f, 1.7595f, -19.8559f }, 1.0768f, 2.86f },
    { "nvdlc04weapredglare", 2, "*", { -1.5796f, 1.7595f, -19.8559f }, 1.0768f, 2.86f },
    { "nvdlc04weapredglare", 3, "*", { -1.5796f, 1.7595f, -19.8559f }, 1.0768f, 2.86f },
    { "nvdlc04weapredglare", 4, "*", { -1.5796f, 1.7595f, -19.8559f }, 1.0768f, 8.77f },
    { "nvdlc04weapredglare", 5, "*", { -1.5796f, 1.7595f, -19.8559f }, 1.0768f, 8.77f },
    { "nvdlc04weapredglare", 6, "*", { -1.5796f, 1.7595f, -19.8559f }, 1.0768f, 8.77f },
    { "nvdlc04weapredglare", 7, "*", { -1.5796f, 1.7595f, -19.8559f }, 1.0768f, 8.77f },
    { "nvdlc04weaptrailcarbinenodrop", 2, "*", { 2.4566f, 8.9471f, -0.0060f }, 0.8718f, 5.83f },
    { "nvdlc04weaptrailcarbinenodrop", 3, "*", { 2.4566f, 8.9471f, -0.0060f }, 0.8718f, 5.83f },
    { "nvdlc04weaptrailcarbinenodrop", 6, "*", { 2.4566f, 8.9471f, -0.0060f }, 0.8718f, 5.83f },
    { "nvdlc04weaptrailcarbinenodrop", 7, "*", { 2.4566f, 8.9471f, -0.0060f }, 0.8718f, 5.83f },
    { "nvdlc05weaphuntingrifleunique", 2, "*", { 1.3510f, 10.0360f, 0.0090f }, 1.3300f, 2.68f },
    { "nvdlc05weaphuntingrifleunique", 3, "*", { 1.3510f, 10.0360f, 0.0090f }, 1.3300f, 2.68f },
    { "nvdlc05weaphuntingrifleunique", 6, "*", { 1.3510f, 10.0360f, 0.0090f }, 1.3300f, 2.68f },
    { "nvdlc05weaphuntingrifleunique", 7, "*", { 1.3510f, 10.0360f, 0.0090f }, 1.3300f, 2.68f },
    { "nvdlc05weapnvantimaterielriflecustom", 0, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "nvdlc05weapnvantimaterielriflecustom", 1, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "nvdlc05weapnvantimaterielriflecustom", 2, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "nvdlc05weapnvantimaterielriflecustom", 3, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "nvdlc05weapnvantimaterielriflecustom", 4, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "nvdlc05weapnvantimaterielriflecustom", 5, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "nvdlc05weapnvantimaterielriflecustom", 6, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "nvdlc05weapnvantimaterielriflecustom", 7, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "nvdlc05weapnvhuntingrevolvercustom", 0, "*", { 0.6470f, 10.3550f, -0.0180f }, 1.1150f, 2.43f },
    { "nvdlc05weapnvhuntingrevolvercustom", 1, "*", { 0.6470f, 10.3550f, -0.0180f }, 1.1150f, 2.43f },
    { "nvdlc05weapnvhuntingrevolvercustom", 4, "*", { 0.6470f, 10.3550f, -0.0180f }, 1.1150f, 2.43f },
    { "nvdlc05weapnvhuntingrevolvercustom", 5, "*", { 0.6470f, 10.3550f, -0.0180f }, 1.1150f, 2.43f },
    { "nvdlc05weapnvlightmachinegununique", 0, "*", { -3.9360f, 12.9100f, -0.0010f }, 1.0800f, 2.43f },
    { "nvdlc05weapnvplasmadefendercustom", 0, "*", { -3.3560f, 10.3950f, -0.0270f }, 1.0180f, 1.50f },
    { "vhdoliversniperantimaterielrifle", 0, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.46f },
    { "weap44magnumscoped", 0, "*", { -0.5870f, 9.2780f, -0.0180f }, 1.0070f, 2.43f },
    { "weap44magnumscoped", 1, "*", { -0.5870f, 9.2780f, -0.0180f }, 1.0070f, 2.43f },
    { "weapboonesniperrifle", 0, "*", { 1.3510f, 10.0360f, 0.0090f }, 1.3300f, 3.46f },
    { "weaphuntingrifle", 2, "*", { 1.3510f, 10.0360f, 0.0090f }, 1.3300f, 6.73f },
    { "weaphuntingrifle", 3, "*", { 1.3510f, 10.0360f, 0.0090f }, 1.3300f, 6.73f },
    { "weaphuntingrifle", 6, "*", { 1.3510f, 10.0360f, 0.0090f }, 1.3300f, 6.73f },
    { "weaphuntingrifle", 7, "*", { 1.3510f, 10.0360f, 0.0090f }, 1.3300f, 6.73f },
    { "weaplaserrifle", 2, "*", { 0.5070f, 14.9282f, -0.1200f }, 1.8888f, 2.43f },
    { "weaplaserrifle", 3, "*", { 0.5070f, 14.9282f, -0.1200f }, 1.8888f, 2.43f },
    { "weaplaserrifle", 6, "*", { 0.5070f, 14.8676f, -0.1200f }, 1.8888f, 2.43f },
    { "weaplaserrifle", 7, "*", { 0.5070f, 14.8676f, -0.1200f }, 1.8888f, 2.43f },
    { "weapnv44revolver", 1, "*", { -0.5870f, 9.2780f, -0.0180f }, 1.0070f, 4.35f },
    { "weapnv44revolver", 3, "*", { -0.5870f, 9.2780f, -0.0180f }, 1.0070f, 4.35f },
    { "weapnv44revolverraul", 1, "*", { -0.5870f, 9.2780f, -0.0180f }, 1.0070f, 4.35f },
    { "weapnv44revolverraul", 3, "*", { -0.5870f, 9.2780f, -0.0180f }, 1.0070f, 4.35f },
    { "weapnv9mmpistol", 2, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "weapnv9mmpistol", 3, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "weapnvantimaterielrifle", 0, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "weapnvantimaterielrifle", 1, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "weapnvantimaterielrifle", 2, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "weapnvantimaterielrifle", 3, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "weapnvantimaterielrifle", 4, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "weapnvantimaterielrifle", 5, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "weapnvantimaterielrifle", 6, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "weapnvantimaterielrifle", 7, "*", { 0.1300f, 10.3440f, -0.0010f }, 1.0800f, 3.08f },
    { "weapnvcowboyrepeaterunique", 0, "*", { 4.0210f, 8.0950f, -1.7740f }, 0.9120f, 2.68f },
    { "weapnvdebugmegapistol", 2, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "weapnvdebugmegapistol", 3, "*", { -3.3500f, 8.9310f, 0.0000f }, 0.9860f, 5.83f },
    { "weapnvdlc01faderator", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "weapnvdlc02faderator", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "weapnvdlc03faderator", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "weapnvdlc04faderator", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "weapnvdlc05faderator", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "weapnvgaussrifle", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "weapnvgaussrifleunique", 0, "*", { 4.5760f, 13.4350f, -0.3890f }, 1.1990f, 3.46f },
    { "weapnvhuntingrevolver", 0, "*", { 0.6470f, 10.3550f, -0.0180f }, 1.1150f, 2.43f },
    { "weapnvhuntingrevolver", 1, "*", { 0.6470f, 10.3550f, -0.0180f }, 1.1150f, 2.43f },
    { "weapnvhuntingrevolver", 2, "*", { 1.6920f, 10.4690f, 0.0370f }, 1.0290f, 5.83f },
    { "weapnvhuntingrevolver", 3, "*", { 1.6920f, 10.4690f, 0.0370f }, 1.0290f, 5.83f },
    { "weapnvhuntingrevolver", 4, "*", { 0.6470f, 10.3550f, -0.0180f }, 1.1150f, 2.43f },
    { "weapnvhuntingrevolver", 5, "*", { 0.6470f, 10.3550f, -0.0180f }, 1.1150f, 2.43f },
    { "weapnvhuntingrevolver", 6, "*", { 1.6920f, 10.4690f, 0.0370f }, 1.0290f, 5.83f },
    { "weapnvhuntingrevolver", 7, "*", { 1.6920f, 10.4690f, 0.0370f }, 1.0290f, 5.83f },
    { "weapnvmarksmancarbine", 0, "*", { 1.0810f, 9.9880f, 0.0020f }, 0.7310f, 2.86f },
    { "weapnvmarksmancarbine", 1, "*", { 1.0810f, 9.9880f, 0.0020f }, 0.7310f, 2.86f },
    { "weapnvmarksmancarbineunique", 0, "*", { 1.0810f, 9.9880f, 0.0020f }, 0.7310f, 3.46f },
    { "weapnvplasmadefender", 4, "*", { -3.3560f, 10.3950f, -0.0270f }, 1.0180f, 4.35f },
    { "weapnvplasmadefender", 5, "*", { -3.3560f, 10.3910f, -0.0270f }, 1.0180f, 4.35f },
    { "weapnvplasmadefender", 6, "*", { -3.3560f, 10.2250f, -0.0270f }, 1.0180f, 4.35f },
    { "weapnvplasmadefender", 7, "*", { -3.3560f, 10.5330f, -0.0270f }, 1.0180f, 4.35f },
    { "weapnvsniperrifleunique", 0, "##ScopeLens:0", { 8.4425f, 5.6143f, 0.0005f }, 1.3932f, 3.46f },
    { "weapnvtrailcarbine", 2, "*", { 2.4566f, 8.9471f, -0.0060f }, 0.8718f, 5.83f },
    { "weapnvtrailcarbine", 3, "*", { 2.4566f, 8.9471f, -0.0060f }, 0.8718f, 5.83f },
    { "weapnvtrailcarbine", 6, "*", { 2.4566f, 8.9471f, -0.0060f }, 0.8718f, 5.83f },
    { "weapnvtrailcarbine", 7, "*", { 2.4566f, 8.9471f, -0.0060f }, 0.8718f, 5.83f },
    { "weapnvvarmintrifle", 2, "*", { -0.5250f, 10.1590f, -0.0300f }, 1.5030f, 5.83f },
    { "weapnvvarmintrifle", 3, "*", { -0.5250f, 10.1590f, -0.0300f }, 1.5030f, 5.83f },
    { "weapnvvarmintrifle", 6, "*", { -0.5250f, 10.1590f, -0.0300f }, 1.5030f, 5.83f },
    { "weapnvvarmintrifle", 7, "*", { -0.5250f, 10.1590f, -0.0300f }, 1.5030f, 5.83f },
    { "weapnvvarmintrifleunique", 0, "*", { -0.5250f, 10.1590f, -0.0300f }, 1.5030f, 3.46f },
    { "weapsniperrifle", 0, "##ScopeLens:0", { 8.4425f, 5.6143f, 0.0005f }, 1.3932f, 3.46f },
    { "weapsniperrifle", 1, "##ScopeLens:0", { 8.4425f, 5.6143f, 0.0005f }, 1.3906f, 3.46f },
    { "weapsniperrifle", 2, "##ScopeLens:0", { 8.4425f, 5.6143f, 0.0005f }, 1.3932f, 3.46f },
    { "weapsniperrifle", 3, "##ScopeLens:0", { 8.4425f, 5.6143f, 0.0005f }, 1.3906f, 3.46f },
    { "weapuniqueblackhawk", 0, "*", { -0.5870f, 9.2780f, -0.0180f }, 1.0070f, 2.43f },
    { "weapuniquereservistsrifle", 0, "##ScopeLens:0", { 8.4425f, 5.6143f, 0.0005f }, 1.3932f, 3.46f },
    { "weapuniquevictoryrifle", 0, "##ScopeLens:0", { 8.4425f, 5.6143f, 0.0005f }, 1.3940f, 3.46f },
    { "weapuniquewazerwifle", 0, "*", { 0.5070f, 14.9282f, -0.1200f }, 1.8888f, 5.83f },
  };


  /**
   * \brief 01/12 (MODWVR 1.2's changelog: "fixes for broken scopes: Red Glare, laser rifle scopes, binoculars"): the rows of his 1.2 lens table
   *    (MODWVR.dat v1.2, scopes.txt, 10928 bytes) that differ from 1.1.6's (diff C:/src/fnv-re/modwvr-1.2/_re/tvpk/scopes.txt against
   *    his 1.1.6 table). His row grammar now ends with optional words (parser fn 0x1041e060):
   *      rect <half width> <half height> <corner radius>: a rectangular eyepiece (the laser rifle's scope, the Red Glare's eyeglass), width along
   *        the gun's right, height along its up; its radius is the larger half side (stored / radius, clamped 0.05..1, the corner 0..min: 0x1041ffc6)
   *      twin <x y z> <forward x y z> <up x y z>: a second eyepiece (the binoculars), the sight line's forward and up, all in the root's frame
   *        (handled by fn 0x10420590: each eye paired with the nearer eyepiece)
   *      plain: no reticle
   *    Used before ModwvrScopeLenses while d3d9.vrScopeModwvr12 is on (False: the 1.1.6 rows as before).
   */
  struct VrModwvrScopeLens12 {
    const char* editorId;
    uint8_t     mask;
    const char* node;
    VrVector3   centre;
    float       radius;
    float       magnification;
    bool        rect;
    float       halfWidth;
    float       halfHeight;
    float       corner;
    bool        twin;
    VrVector3   twinCentre;
    VrVector3   twinForward;
    VrVector3   twinUp;
    bool        plain;
  };

  constexpr VrModwvrScopeLens12 ModwvrScopeLenses12[] = {
    { "nvdlc03weaplaserriflenodrop", 2, "*", { 0.5066f, 14.9470f, -0.1437f }, 2.2691f, 5.83f, true, 2.2691f, 1.1125f, 0.8163f, false, { }, { }, { }, false },
    { "nvdlc03weaplaserriflenodrop", 3, "*", { 0.5066f, 14.9470f, -0.1437f }, 2.2691f, 5.83f, true, 2.2691f, 1.1125f, 0.8163f, false, { }, { }, { }, false },
    { "nvdlc03weaplaserriflenodrop", 6, "*", { 0.5066f, 14.8865f, -0.1437f }, 2.2691f, 5.83f, true, 2.2691f, 1.1126f, 0.8163f, false, { }, { }, { }, false },
    { "nvdlc03weaplaserriflenodrop", 7, "*", { 0.5066f, 14.8865f, -0.1437f }, 2.2691f, 5.83f, true, 2.2691f, 1.1126f, 0.8163f, false, { }, { }, { }, false },
    { "nvdlc04weapredglare", 0, "*", { -1.5796f, 1.7595f, -19.8559f }, 0.8990f, 2.86f, true, 0.8990f, 0.5922f, 0.0000f, false, { }, { }, { }, false },
    { "nvdlc04weapredglare", 1, "*", { -1.5796f, 1.7595f, -19.8559f }, 0.8990f, 2.86f, true, 0.8990f, 0.5922f, 0.0000f, false, { }, { }, { }, false },
    { "nvdlc04weapredglare", 2, "*", { -1.5796f, 1.7595f, -19.8559f }, 0.8990f, 2.86f, true, 0.8990f, 0.5922f, 0.0000f, false, { }, { }, { }, false },
    { "nvdlc04weapredglare", 3, "*", { -1.5796f, 1.7595f, -19.8559f }, 0.8990f, 2.86f, true, 0.8990f, 0.5922f, 0.0000f, false, { }, { }, { }, false },
    { "nvdlc04weapredglare", 4, "*", { -1.5796f, 1.7595f, -19.8559f }, 0.8990f, 8.77f, true, 0.8990f, 0.5922f, 0.0000f, false, { }, { }, { }, false },
    { "nvdlc04weapredglare", 5, "*", { -1.5796f, 1.7595f, -19.8559f }, 0.8990f, 8.77f, true, 0.8990f, 0.5922f, 0.0000f, false, { }, { }, { }, false },
    { "nvdlc04weapredglare", 6, "*", { -1.5796f, 1.7595f, -19.8559f }, 0.8990f, 8.77f, true, 0.8990f, 0.5922f, 0.0000f, false, { }, { }, { }, false },
    { "nvdlc04weapredglare", 7, "*", { -1.5796f, 1.7595f, -19.8559f }, 0.8990f, 8.77f, true, 0.8990f, 0.5922f, 0.0000f, false, { }, { }, { }, false },
    { "weaplaserrifle", 2, "*", { 0.5066f, 14.9470f, -0.1437f }, 2.2691f, 2.43f, true, 2.2691f, 1.1125f, 0.8163f, false, { }, { }, { }, false },
    { "weaplaserrifle", 3, "*", { 0.5066f, 14.9470f, -0.1437f }, 2.2691f, 2.43f, true, 2.2691f, 1.1125f, 0.8163f, false, { }, { }, { }, false },
    { "weaplaserrifle", 6, "*", { 0.5066f, 14.8865f, -0.1437f }, 2.2691f, 2.43f, true, 2.2691f, 1.1126f, 0.8163f, false, { }, { }, { }, false },
    { "weaplaserrifle", 7, "*", { 0.5066f, 14.8865f, -0.1437f }, 2.2691f, 2.43f, true, 2.2691f, 1.1126f, 0.8163f, false, { }, { }, { }, false },
    { "weapnvbinoculars", 0, "*", { -5.9680f, -9.1510f, -2.3600f }, 1.3100f, 2.43f, false, 0.0f, 0.0f, 0.0f, true, { -3.4490f, -12.9210f, -6.1090f }, { 0.8792f, 0.4581f, 0.1310f }, { 0.2077f, -0.6160f, 0.7598f }, true },
    { "weapuniquewazerwifle", 0, "*", { 0.5066f, 14.9470f, -0.1437f }, 2.2691f, 5.83f, true, 2.2691f, 1.1125f, 0.8163f, false, { }, { }, { }, false },
  };


  /**
   * rief 02/12 (user: "the weapon pack has several wrong scopes"; Another Millenia, mil.esp; C:/src/fnv-re/wotnm-scopes.md): FNVVR's own
   *    lens rows, in the format of MODWVR's (keyed by the weapon's EDITOR ID in lower case and its ExtraWeaponModFlags, the centre in the
   *    model root's own space, the '*' of his rows), each measured on its NIF (C:/src/fnv-re/wotnm-scopes/rows.py: the rear disc of the
   *    scope's glass mesh). Only the guns whose eyepiece the other ways put wrong, proved offline (emulate.py): the ScopeEyepieces rows
   *    keyed by a mesh name and vertex count that Another Millenia reuses at another place (ScopeLens:0 44 / 98 vertices: Hello Kitty's
   *    eyepiece 16 cm ahead and 8 cm over its scope), a scope's mount named 'Kobra' taken for a red dot (the Makeshift AMR's scope), a
   *    SUSAT whose mount's rear was taken for its eyepiece (Bitter Memory), a rail piece named 'Scope' (Der Bullenwelpe).
   *    Radius 0: no scope (iron sights). Looked up after MODWVR's rows (d3d9.vrScopeOwnRows, True; False = as before).
   */
  struct VrOwnScopeLens {
    const char* editorId;
    uint8_t     mask;
    VrVector3   centre;
    float       radius;
    const char* what;
  };

  constexpr VrOwnScopeLens OwnScopeLenses[] = {
    { "amsigm4a1kitty", 0, { -4.4899f, 10.8650f, -0.0095f }, 1.2522f, "Hello Kitty" },  // Hello Kitty (sayhello_rifle.nif, rear disc of ScopeLens:0)
    { "amsigm4a1kittyequipped", 0, { -4.4899f, 10.8650f, -0.0095f }, 1.2522f, "Hello Kitty" },  // Hello Kitty (sayhello_rifle.nif, rear disc of ScopeLens:0)
    { "amsigm4a1kittylauncher", 0, { -4.4899f, 10.8650f, -0.0095f }, 1.2522f, "Hello Kitty (Launcher)" },  // Hello Kitty (Launcher) (sayhello_launcher.nif, rear disc of ScopeLens:0)
    { "arcweapbsrunique", 0, { -3.2938f, 11.9356f, 0.0047f }, 1.5290f, "Hitman's Heatmaker" },  // Hitman's Heatmaker (WA2000Unique .nif, rear disc of ScopeLens:0)
    { "arcweapmsru2", 0, { -8.3978f, 12.8985f, -0.0891f }, 1.2477f, "Heilong" },  // Heilong (Type179Unique2.nif, rear disc of ScopeLens:0)
    { "arcweaptru1", 0, { 3.5979f, 9.0061f, -0.0082f }, 1.0836f, "Million Knives' Hand" },  // Million Knives' Hand (AutoRevolverUnique.nif, rear disc of ScopeLens:0)
    { "arcweapsr25", 1, { -2.4931f, 9.8303f, -0.1079f }, 1.0676f, "Marine Marksman Rifle + scope" },  // Marine Marksman Rifle + scope (SR25+Scope.nif, rear disc of ScopeLens:0)
    { "arcweapsr25", 3, { -2.4931f, 9.8303f, -0.1079f }, 1.0676f, "Marine Marksman Rifle + scope + suppressor" },  // Marine Marksman Rifle + scope + suppressor (SR25+Scope+Sup.nif, rear disc of ScopeLens:0)
    { "arcweapsr25u1", 0, { -2.4931f, 9.8303f, -0.1079f }, 1.0676f, "Red Eye" },  // Red Eye (SR25Unique1.nif, rear disc of ScopeLens:0)
    { "arcweapmakeshiftamr", 2, { 9.3413f, 10.3927f, 0.2890f }, 1.3853f, "Makeshift Anti-Materiel Rifle + scope" },  // Makeshift Anti-Materiel Rifle + scope (MakeshiftAMR+Scope.nif, rear disc of ScopeLens:0)
    { "arcweapmakeshiftamr", 3, { 9.3413f, 10.3927f, 0.2890f }, 1.3853f, "Makeshift AMR + scope + muzzle" },  // Makeshift AMR + scope + muzzle (MakeshiftAMR+Scope+Muz.nif, rear disc of ScopeLens:0)
    { "arcweapmakeshiftamr", 6, { 9.3413f, 10.3927f, 0.2890f }, 1.3853f, "Makeshift AMR + scope + bayonet" },  // Makeshift AMR + scope + bayonet (MakeshiftAMR+Scope+Bayo.nif, rear disc of ScopeLens:0)
    { "arcweapmakeshiftamr", 7, { 9.3413f, 10.3927f, 0.2890f }, 1.3853f, "Makeshift AMR + all" },  // Makeshift AMR + all (MakeshiftAMR+Scope+Muz+Bayo.nif, rear disc of ScopeLens:0)
    { "arcweapmsru1", 0, { -1.3205f, 13.9222f, -0.0400f }, 0.9900f, "Bitter Memory" },  // SUSAT (no glass mesh): the eyecup's rear on the ##SightingNode line (y 13.95), its inner ring 0.98-1.0 (Type179Unique.nif)
    { "arcweapg3u2", 0, { 0.0f, 0.0f, 0.0f }, 0.0f, "Der Bullenwelpe" },  // no scope: its 'Scope' mesh is a 132-vertex rail piece under the AC11090 red dot; the game gives it no scope
  };

}
