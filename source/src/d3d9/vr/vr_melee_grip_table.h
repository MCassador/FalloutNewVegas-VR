#pragma once

#include <cstdint>

namespace dxvk {

  /**
   * \brief 20/11 (user: "can you check how it holds melee weapons and do the same in mine?"): MODWVR 1.1.6's melee grip
   *    tables (his data pack MODWVR.dat: grips-pose.txt, melee-lowgrip.txt, melee-fingers.txt; used with his written
   *    permission of 30/10), read as his DLL reads them (fnv-re\modwvr-exato-armas-brancas.md). Generated from the pack by a
   *    script; do not hand-edit.
   *
   * - ModwvrMeleeSets: every weapon of his grip table ('k <editor id> <group>') whose group is the game's one-handed
   *   ('1hm', group 6) or two-handed ('2hm', group 1) melee hold; keyed by the EDITOR ID, lower case, as the game names a
   *   held weapon's model root 'Weapon <EditorID> (<FormID>)'.
   * - ModwvrMeleeLowGrips: melee-lowgrip.txt, '<editor id> <dy>': the drawing hand's move along the Weapon node's Y (its
   *   handle), in the Weapon node's units, onto the lower grip of a two-handed melee weapon (0 = held as the game holds
   *   it). His loader 0x101ea7b0 adds dy to the hand-in-weapon translation's y (group +0xE2C).
   * - ModwvrMeleeFingers: melee-fingers.txt, 'for 20' then per set each right finger bone's LOCAL rotation (x y z w),
   *   applied by 0x101e6c30 only while [Melee] fHandPitch is within 1 degree of 20 (and not 0).
   */
  struct VrModwvrMeleeSet {
    const char* editorId;
    const char* set;      // "1hm" or "2hm"
  };

  struct VrModwvrMeleeLowGrip {
    const char* editorId;
    float       dy;       // Weapon node units, along its Y
  };

  struct VrModwvrMeleeFinger {
    const char* set;
    const char* bone;
    float       x, y, z, w;  // local rotation quaternion
  };

  /// [Melee] fHandPitch default (cfg +0x390, ini reader 0x100a352d, clamp -90..90): the weapon turned about its own Z by
  /// -fHandPitch degrees in the hand (0x101e6e90)
  constexpr float ModwvrMeleeHandPitch = 20.0f;

  /// melee-fingers.txt 'for' (global 0x115f4ba8): the finger sets apply while fHandPitch is this, within 1 degree
  constexpr float ModwvrMeleeFingersFor = 20.0f;

  /// The turn's pivot, in Bip01 R Hand's frame and units: 0x1020cd90 = -(M^T c), M the constant rotation of 0x10207c90 and c
  /// the constant 0x1101b248 (the skeleton's bind-pose Weapon in the hand; the same numbers as fnvvr\draw_grips.txt's hold)
  constexpr float ModwvrMeleeBindRotation[9] = { 0.991147f, -0.050570f, -0.122764f, 0.124619f, 0.035292f, 0.991577f, -0.045811f, -0.998097f, 0.041282f };
  constexpr float ModwvrMeleeBindTranslation[3] = { -5.9230f, -1.5923f, 2.2361f };

  /// grips-pose.txt group 6 ('1hm', aim.kf): the Weapon node's local transform under Bip01 R Hand in the game's own hold
  /// (position, then quaternion x y z w): only logged, to compare with the hold the game gives in FNVVR
  constexpr float ModwvrMeleeOneHandHold[7] = { 6.962401f, 2.259658f, 1.432037f, 0.692357f, -0.000888f, -0.032159f, 0.720837f };

  /// grips-pose.txt group 1 ('2hm', equip.kf(last)): the Weapon node's local transform under Bip01 R Hand in the game's own hold
  /// (position, then quaternion x y z w): only logged, to compare with the hold the game gives in FNVVR
  constexpr float ModwvrMeleeTwoHandHold[7] = { 3.778007f, 2.682375f, -13.107244f, -0.691841f, -0.026757f, 0.060915f, -0.718978f };

  constexpr VrModwvrMeleeSet ModwvrMeleeSets[] = {
    { "behemothfirehydrant", "2hm" },
    { "bmweapnailboard", "2hm" },
    { "dlc01uniqueweapautoaxe", "2hm" },
    { "dlc01uniqueweapmanopener", "2hm" },
    { "dlc01weapautoaxe", "2hm" },
    { "dlc01weapsteelsaw", "2hm" },
    { "dlc02weapchineseofficersword", "1hm" },
    { "dlc02weapknifecombat", "1hm" },
    { "dlc02weapknifecombatwasteland", "1hm" },
    { "dlc02weapshocksword", "1hm" },
    { "dlc02weapshockswordwasteland", "1hm" },
    { "dlc03weapshockhammer", "2hm" },
    { "dlc03weapsupersledge", "2hm" },
    { "dlc04weapaxe", "2hm" },
    { "dlc04weapbaseballbatnonplayable", "2hm" },
    { "dlc04weapknifecombatnonplayable", "1hm" },
    { "dlc04weapknifenonplayable", "1hm" },
    { "dlc04weapleadpipenonplayable", "1hm" },
    { "dlc04weapritualknife", "1hm" },
    { "dlc04weapshovel", "2hm" },
    { "dlc04weaptireironnonplayable", "1hm" },
    { "dlc04weaptoyknife", "1hm" },
    { "dlc04weapuniquedismemberer", "2hm" },
    { "dlc04weapuniquefertilizershovel", "2hm" },
    { "dlc05weapbaton", "1hm" },
    { "dlc05weapbatonb", "1hm" },
    { "dlc05weapbatonc", "1hm" },
    { "dlc05weapbatonunique", "1hm" },
    { "dlc05weapclawarm", "1hm" },
    { "dlc05weapkatana", "1hm" },
    { "dlc05weapsamuraisword", "1hm" },
    { "dlc05weapspanner", "1hm" },
    { "followersbutchswitchblade", "1hm" },
    { "followerscharoncombatknife", "1hm" },
    { "followerscloverchineseofficersword", "1hm" },
    { "followerscrosssupersledge", "2hm" },
    { "followersfawkessledgehammer", "2hm" },
    { "followersjerichonailboard", "2hm" },
    { "hvbrokenweapsupersledge", "2hm" },
    { "mq04rollingpin", "1hm" },
    { "mq04slasherknife", "1hm" },
    { "ms03repellent", "1hm" },
    { "nvdlc01weapknifespear", "2hm" },
    { "nvdlc01weapknifespearclean", "2hm" },
    { "nvdlc01weapknifespearghost1", "2hm" },
    { "nvdlc01weapknifespearghost10", "2hm" },
    { "nvdlc01weapknifespearghost20", "2hm" },
    { "nvdlc01weapknifespearghost30", "2hm" },
    { "nvdlc01weapknifespearghost40", "2hm" },
    { "nvdlc01weapknifespearghost50", "2hm" },
    { "nvdlc01weapspaceageknife", "1hm" },
    { "nvdlc01weapspaceageknifeclean", "1hm" },
    { "nvdlc01weapspaceageknifeheated", "1hm" },
    { "nvdlc02weap45autopistoluniquemelee", "1hm" },
    { "nvdlc02weapevmockcombat", "1hm" },
    { "nvdlc02weapnpccleaverpoison", "1hm" },
    { "nvdlc02weapnpcfireaxepoison", "2hm" },
    { "nvdlc02weapnpchatchetpoison", "1hm" },
    { "nvdlc02weapnpcmachetepoison", "1hm" },
    { "nvdlc02weapnpcshishkebabpoison", "1hm" },
    { "nvdlc02weapwarclub", "1hm" },
    { "nvdlc02weapwarclubfollowschalk", "1hm" },
    { "nvdlc02weapwarclublvl1", "1hm" },
    { "nvdlc02weapwarclublvl2", "1hm" },
    { "nvdlc02weapwarclublvl3", "1hm" },
    { "nvdlc02weapwarclublvl4", "1hm" },
    { "nvdlc02weapwarclublvl5", "1hm" },
    { "nvdlc03weapantenna", "2hm" },
    { "nvdlc03weapprotonaxe", "2hm" },
    { "nvdlc03weapprotonaxeinversal", "2hm" },
    { "nvdlc04weapbladewest", "2hm" },
    { "nvdlc04weapbowieknife", "1hm" },
    { "nvdlc04weapbowieknifeunique", "1hm" },
    { "nvdlc04weapflagpole", "2hm" },
    { "nvdlc04weapflagpolenpc20", "2hm" },
    { "nvdlc04weapflagpolenpc30", "2hm" },
    { "nvdlc04weapflagpolenpc40", "2hm" },
    { "nvdlc04weapflagpolenpc50", "2hm" },
    { "nvdlc05weapbaseballbatcustom", "2hm" },
    { "nvdlc05weapkatanacustom", "1hm" },
    { "nvdlc05weapnvchainsawcustom", "2hm" },
    { "nvdlc05weapnvrebarclubunique", "2hm" },
    { "nvdlc05weaprippercustom", "1hm" },
    { "nvdlc05weapshishkebabunique", "1hm" },
    { "testphilelectricsword", "1hm" },
    { "testphilelectricsworda", "1hm" },
    { "testphilelectricswordb", "1hm" },
    { "testphilshocksworddot", "1hm" },
    { "testphilshockswordstack", "1hm" },
    { "weapbaseballbat", "2hm" },
    { "weapcattleprod", "1hm" },
    { "weapchineseofficersword", "1hm" },
    { "weapdcbumpersword", "2hm" },
    { "weapknife", "1hm" },
    { "weapknifeassassin", "1hm" },
    { "weapknifecombat", "1hm" },
    { "weapknifecombatcass", "1hm" },
    { "weapleadpipe", "1hm" },
    { "weapleadpiperaul", "1hm" },
    { "weapnailboard", "2hm" },
    { "weapnv9iron", "2hm" },
    { "weapnvbumpersword", "2hm" },
    { "weapnvchainsaw", "2hm" },
    { "weapnvcleaver", "1hm" },
    { "weapnvcleaverunique", "1hm" },
    { "weapnvdresscane", "1hm" },
    { "weapnvdriverunique", "2hm" },
    { "weapnvfireaxe", "2hm" },
    { "weapnvfireaxeunique", "2hm" },
    { "weapnvhatchet", "1hm" },
    { "weapnvknifecombatunique", "1hm" },
    { "weapnvleadpipeunique", "1hm" },
    { "weapnvlegatesword", "2hm" },
    { "weapnvlegatesword2", "2hm" },
    { "weapnvlilysword", "2hm" },
    { "weapnvmachete", "1hm" },
    { "weapnvmacheteboone", "1hm" },
    { "weapnvmachetedeadsea", "1hm" },
    { "weapnvmachetegladiator", "1hm" },
    { "weapnvmachetegladius", "1hm" },
    { "weapnvrebarclub", "2hm" },
    { "weapnvstraightrazor", "1hm" },
    { "weapnvstraightrazorunique", "1hm" },
    { "weappolicebaton", "1hm" },
    { "weappoolcue", "2hm" },
    { "weappreordmachete", "1hm" },
    { "weapripper", "1hm" },
    { "weapripperarcade", "1hm" },
    { "weaprollingpin", "1hm" },
    { "weapshishkebab", "1hm" },
    { "weapshovel", "2hm" },
    { "weapsledgehammer", "2hm" },
    { "weapsupersledge", "2hm" },
    { "weapsupersledgemeanie", "2hm" },
    { "weapsupersledgeunique", "2hm" },
    { "weapswitchblade", "1hm" },
    { "weapthermiclance", "2hm" },
    { "weaptireiron", "1hm" },
    { "weapuniqueantsting", "1hm" },
    { "weapuniqueboardofeducation", "2hm" },
    { "weapuniquebreaker", "2hm" },
    { "weapuniquebutchtoothpick", "1hm" },
    { "weapuniquecloverscleaver", "1hm" },
    { "weapuniquecursebreaker", "2hm" },
    { "weapuniqueexcalibat", "2hm" },
    { "weapuniquefawkessupersledge", "2hm" },
    { "weapuniquehighwaymansfriendtireiron", "1hm" },
    { "weapuniquejacktheripper", "1hm" },
    { "weapuniqueknifecombat", "1hm" },
    { "weapuniqueogradyspolicebaton", "1hm" },
    { "weapuniquestabhappy", "1hm" },
    { "weapuniquetenderizer", "2hm" },
    { "weapuniquethebreak", "2hm" },
    { "weapuniquevanceschinesesword", "1hm" },
  };

  constexpr VrModwvrMeleeLowGrip ModwvrMeleeLowGrips[] = {
    { "behemothfirehydrant", 0.00f },
    { "bmweapnailboard", -17.95f },
    { "dlc01uniqueweapautoaxe", 0.00f },
    { "dlc01uniqueweapmanopener", 0.00f },
    { "dlc01weapautoaxe", 0.00f },
    { "dlc01weapsteelsaw", 0.00f },
    { "dlc03weapshockhammer", -14.20f },
    { "dlc03weapsupersledge", -14.20f },
    { "dlc04weapaxe", -22.70f },
    { "dlc04weapbaseballbatnonplayable", -19.20f },
    { "dlc04weapshovel", -25.44f },
    { "dlc04weapuniquedismemberer", -22.70f },
    { "dlc04weapuniquefertilizershovel", -25.44f },
    { "followerscrosssupersledge", -14.20f },
    { "followersfawkessledgehammer", -25.20f },
    { "followersjerichonailboard", -17.95f },
    { "hvbrokenweapsupersledge", -14.20f },
    { "nvdlc01weapknifespear", -25.44f },
    { "nvdlc01weapknifespearclean", -25.44f },
    { "nvdlc01weapknifespearghost1", -25.44f },
    { "nvdlc01weapknifespearghost10", -25.44f },
    { "nvdlc01weapknifespearghost20", -25.44f },
    { "nvdlc01weapknifespearghost30", -25.44f },
    { "nvdlc01weapknifespearghost40", -25.44f },
    { "nvdlc01weapknifespearghost50", -25.44f },
    { "nvdlc02weapnpcfireaxepoison", -16.70f },
    { "nvdlc03weapantenna", -18.20f },
    { "nvdlc03weapprotonaxe", -18.20f },
    { "nvdlc03weapprotonaxeinversal", -18.20f },
    { "nvdlc04weapbladewest", -19.95f },
    { "nvdlc04weapflagpole", -25.44f },
    { "nvdlc04weapflagpolenpc20", -25.44f },
    { "nvdlc04weapflagpolenpc30", -25.44f },
    { "nvdlc04weapflagpolenpc40", -25.44f },
    { "nvdlc04weapflagpolenpc50", -25.44f },
    { "nvdlc05weapbaseballbatcustom", -19.20f },
    { "nvdlc05weapnvchainsawcustom", 0.00f },
    { "nvdlc05weapnvrebarclubunique", -20.70f },
    { "weapbaseballbat", -19.20f },
    { "weapdcbumpersword", -20.20f },
    { "weapnailboard", -17.95f },
    { "weapnv9iron", -24.70f },
    { "weapnvbumpersword", -20.20f },
    { "weapnvchainsaw", 0.00f },
    { "weapnvdriverunique", -24.70f },
    { "weapnvfireaxe", -16.70f },
    { "weapnvfireaxeunique", -16.70f },
    { "weapnvlegatesword", -20.20f },
    { "weapnvlegatesword2", -20.20f },
    { "weapnvlilysword", -17.20f },
    { "weapnvrebarclub", -13.95f },
    { "weappoolcue", -25.44f },
    { "weapshovel", -25.44f },
    { "weapsledgehammer", -25.20f },
    { "weapsupersledge", -14.20f },
    { "weapsupersledgemeanie", -14.20f },
    { "weapsupersledgeunique", -14.20f },
    { "weapthermiclance", 0.00f },
    { "weapuniqueboardofeducation", -17.95f },
    { "weapuniquebreaker", -17.95f },
    { "weapuniquecursebreaker", -19.20f },
    { "weapuniqueexcalibat", -19.20f },
    { "weapuniquefawkessupersledge", -14.20f },
    { "weapuniquetenderizer", -25.20f },
    { "weapuniquethebreak", -25.44f },
  };

  constexpr VrModwvrMeleeFinger ModwvrMeleeFingers[] = {
    { "1hm", "Bip01 R Finger1", -0.055250f, 0.080248f, 0.276973f, 0.955925f },
    { "1hm", "Bip01 R Finger11", 0.000651f, 0.000219f, 0.665762f, 0.746164f },
    { "1hm", "Bip01 R Finger12", -0.000995f, -0.002850f, 0.406901f, 0.913467f },
    { "1hm", "Bip01 R Finger2", 0.022033f, 0.019556f, 0.449663f, 0.892712f },
    { "1hm", "Bip01 R Finger21", -0.000041f, -0.000041f, 0.706368f, 0.707845f },
    { "1hm", "Bip01 R Finger22", 0.000000f, 0.000000f, 0.286179f, 0.958176f },
    { "1hm", "Bip01 R Finger3", 0.068809f, 0.002753f, 0.473132f, 0.878296f },
    { "1hm", "Bip01 R Finger31", -0.002883f, -0.003691f, 0.715371f, 0.698729f },
    { "1hm", "Bip01 R Finger32", 0.000000f, 0.000000f, 0.225932f, 0.974143f },
    { "1hm", "Bip01 R Finger4", 0.104293f, -0.044011f, 0.528233f, 0.841520f },
    { "1hm", "Bip01 R Finger41", 0.000039f, 0.000047f, 0.629648f, 0.776880f },
    { "1hm", "Bip01 R Finger42", 0.000479f, -0.000101f, 0.302954f, 0.953005f },
    { "2hm", "Bip01 R Finger1", -0.051508f, 0.015960f, 0.553129f, 0.831349f },
    { "2hm", "Bip01 R Finger11", 0.000600f, 0.000335f, 0.517770f, 0.855520f },
    { "2hm", "Bip01 R Finger12", -0.000966f, -0.002860f, 0.397591f, 0.917558f },
    { "2hm", "Bip01 R Finger2", 0.030610f, -0.010158f, 0.585576f, 0.809976f },
    { "2hm", "Bip01 R Finger21", -0.000030f, -0.000051f, 0.506625f, 0.862167f },
    { "2hm", "Bip01 R Finger22", 0.000000f, 0.000000f, 0.411106f, 0.911588f },
    { "2hm", "Bip01 R Finger3", 0.087370f, -0.007531f, 0.610613f, 0.787059f },
    { "2hm", "Bip01 R Finger31", -0.001744f, -0.004347f, 0.493046f, 0.869991f },
    { "2hm", "Bip01 R Finger32", 0.000000f, 0.000000f, 0.356435f, 0.934320f },
    { "2hm", "Bip01 R Finger4", 0.138424f, -0.033527f, 0.699465f, 0.700331f },
    { "2hm", "Bip01 R Finger41", 0.000023f, 0.000057f, 0.367130f, 0.930170f },
    { "2hm", "Bip01 R Finger42", 0.000478f, -0.000102f, 0.304228f, 0.952599f },
  };


  /**
   * \brief 02/12 (user: "many melee weapons are held wrong in the hand"; C:/src/fnv-re/melee-grips.md, scripts in C:/src/fnv-re/wotnm-scopes/melee_*.py):
   *    FNVVR's own rows in MODWVR's format, used while d3d9.vrMeleeOwnRows is on (True):
   * - OwnMeleeSets: Another Millenia's melee weapons (mil.esp), missing from MODWVR's table, so held the old way (FNVVR's tilt and grip) while every
   *   other melee weapon has his; each NIF has its handle at the Weapon node's origin as the game's (palm 0.1-1.7 cm off the handle's middle,
   *   the vanilla knives' 0-0.7), so his hold fits them; the set is the weapon's own animation type.
   * - OwnMeleeLowGrips: lower grips that override his (or give one he has not): the 9 Iron and Nephi's Golf Driver, his dy -24.7 puts the hand
   *   8.7 cm past the end of New Vegas' club (its grip ends 6.7 cm below the Weapon node): here the hand's middle half a hand (3 u) above
   *   that end; the Electro Sledge, the hand as far above the end of its handle as his Sledgehammer's (12.99 u).
   */
  struct VrOwnMeleeSet {
    const char* editorId;
    const char* set;      // "1hm" or "2hm"
  };

  constexpr VrOwnMeleeSet OwnMeleeSets[] = {
    { "arcweapknife1", "1hm" },            // Marine Combat Knife (KABAR.nif)
    { "arcweapknife2", "1hm" },            // Mercenary Combat Knife (FBSykes.nif)
    { "arcweapknife1unique", "1hm" },      // Enclave Plasma Cutter (KABARUnique.nif)
    { "arcweapkabarsword", "1hm" },        // Marine Combat Sword (KABARSword.nif)
    { "arcweapkabarswordunique", "1hm" },  // Masamune (KABARSwordUnique.nif)
    { "arcweapelectrosledge", "2hm" },     // Electro Sledge (ElectricSledgehammer.nif)
  };

  constexpr VrModwvrMeleeLowGrip OwnMeleeLowGrips[] = {
    { "weapnv9iron", -15.74f },            // 9iron.NIF: grip's end y -4.712 u, the palm at -1.712 (his -24.7 put it at -10.68)
    { "weapnvdriverunique", -15.70f },     // GolfDriver.NIF: grip's end y -4.677 u, the palm at -1.677
    { "arcweapelectrosledge", -32.39f },   // ElectricSledgehammer.nif: handle's end y -31.357 u, the palm 12.99 u above it (-18.37)
  };

  /// 02/12 (d3d9.vrMeleeTwoHandModwvrHold): MODWVR's '2hm' hold of the Weapon node in Bip01 R Hand (ModwvrMeleeTwoHandHold above, the skeleton's bind
  /// rotation at the game's place) instead of the game's own, which FNVVR's logs show 65.6 degrees from it, a pure roll about the handle (the same Y):
  /// his fn 0x1020bce0 places the weapon from the hand with this hold (+0xE28/+0xE34)

}
