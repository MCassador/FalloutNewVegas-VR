#include <algorithm>
#include "vr_options_menu.h"
#include "vr_bullet_time.h"
#include "vr_climb.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_sound.h"
#include "vr_game_nodes.h"
#include "vr_nvse.h"
#include "vr_wounds.h"
#include "vr_weapon_drawn.h"
#include "vr_manual_reload.h"
#include "vr_weapon_hand.h"
#include "vr_aircraft.h"

#include <mutex>
#include <cstring>
#include <vector>
#include <unordered_map>

#include <atomic>
#include "vr_math.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include <cmath>

namespace dxvk {

  namespace {

    using DamageActionPointsFn = void (__fastcall*)(const uint8_t* player, void* unused, float points);
    using GetAvFloatFn         = float (__fastcall*)(const uint8_t* owner, void* unused, uint32_t index);

    bool  g_bulletTimeActive  = false;
    bool  g_wasVatsPressed    = false;
    // 06/12: the world's speed taken when it began (the mode's: 0.35 ours, the add-on's 0.30), kept until it ends
    float g_activeScale       = VrBulletTimeScale;
    // 06/12: the game's timer steps slowed while it lasts (the add-on mode's time guard checks they still are)
    std::atomic<uint32_t> g_slowedSteps = { 0 };
    // 06/12 b (user: "EXACTLY like the mod I gave you", it mixed with ours): the run is the add-on mode's, taken when it
    // began: the game's global time multiplier slows the whole world (vr_bullet_time_addon.cpp), none of ours (no limb
    // marks with A, labels, highlights, marked shots, cameras, hand pull, our timer's step, the player's compensation)
    std::atomic<bool> g_activeAddon = { false };

    // 06/12 b: our own bullet time's extras on (ours running, not the add-on mode's)
    bool oursOn() {
      return g_bulletTimeActive && !g_activeAddon.load();
    }

    // 01/11: the game's V.A.T.S. highlight (FalloutNV.exe 1.4.0.525): its object (none while it has no player),
    // SetTarget (__thiscall: the target reference, the limb, occluded), its parts cleared, its first field set (the
    // script command at 0x5BB728 clears it this way)
    using HighlightObjectFn = void* (__cdecl*)();
    using SetTargetFn       = void (__thiscall*)(void* highlight, void* target, uint32_t limb, uint32_t occluded);
    using ClearPartsFn      = void (__thiscall*)(void* highlight);
    using SetFieldFn        = void (__thiscall*)(void* highlight, const uint32_t* value);
    constexpr uintptr_t HighlightObject = 0x00705910;
    constexpr uintptr_t SetTarget       = 0x00800AC0;
    constexpr uintptr_t ClearParts      = 0x00800ED0;
    constexpr uintptr_t SetField        = 0x0044AC20;
    constexpr uint8_t   SetTargetPrologue[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x28, 0x56, 0x89, 0x4D, 0xE8 };

    void*    g_litActor = nullptr;
    int32_t  g_litLimb  = -1;
    uint32_t g_litLogs  = 0;

    [[maybe_unused]] bool highlightFound() {
      static int found = -1;

      if (found < 0) {
        found = VrGameMemory::matches(SetTarget, SetTargetPrologue, sizeof(SetTargetPrologue)) ? 1 : 0;
        Logger::info(found ? "VR: Bullet time: the aimed limb glows (the game's V.A.T.S. highlight)"
                           : "VR: Bullet time: the game's V.A.T.S. highlight not where expected, no glow");
      }

      return found > 0;
    }

    // 01/11 (user: with the game's V.A.T.S. effect given the target, "Torso 70%" was shown, no shot went off and the
    // hands vanished): the limb lit as Just Bullet Time does, by JohnnyGuitar's HighlightBodyPartAlt (its
    // DeactivateAllHighlightsAlt puts it out), on the game's main loop; the reference by its form id
    std::atomic<uint32_t> g_wantId   = { 0 };
    std::atomic<int32_t>  g_wantLimb = { -1 };
    uint32_t g_litId    = 0;
    int32_t  g_litDone  = -1;

    void lightLimb(void* actor, uint32_t limb) {
      uint32_t id = VrGameMemory::readable(reinterpret_cast<uintptr_t>(actor), 0x10)
        ? *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(actor) + 0x0C) : 0;
      g_wantLimb = int32_t(limb);
      g_wantId   = id;
    }

    void putOut() {
      g_litActor = nullptr;
      g_litLimb  = -1;
      g_wantId   = 0;
      g_wantLimb = -1;
    }

    // The bones aimed at and their limbs (BGSBodyPartData: 0 torso, 1 head, 3 left arm, 5 right arm, 7 left leg,
    // 10 right leg)
    struct Aimed {
      const char* bone;
      uint32_t    limb;
    };

    const Aimed AimedBones[] = {
      { "Bip01 Head",       1 }, { "Bip01 Neck1",      1 },
      { "Bip01 Spine2",     0 }, { "Bip01 Spine1",     0 }, { "Bip01 Spine",  0 }, { "Bip01 Pelvis", 0 },
      { "Bip01 L Clavicle", 0 }, { "Bip01 R Clavicle", 0 },
      { "Bip01 L UpperArm", 3 }, { "Bip01 L Forearm",  3 }, { "Bip01 L Hand", 20 },
      { "Bip01 R UpperArm", 5 }, { "Bip01 R Forearm",  5 }, { "Bip01 R Hand", 21 },
      { "Bip01 L Thigh",    7 }, { "Bip01 L Calf",     7 }, { "Bip01 L Foot", 22 },
      { "Bip01 R Thigh",   10 }, { "Bip01 R Calf",    10 }, { "Bip01 R Foot", 23 },
    };

    // 02/11 (user: "no option to aim at the foot or the hand"): the hands and feet aimed at on their own (20 left
    // hand, 21 right, 22 left foot, 23 right): not V.A.T.S.'s limbs, their chance its arm's or leg's, smaller
    constexpr uint32_t LeftHand = 20, RightHand = 21, LeftFoot = 22, RightFoot = 23;
    constexpr float    SmallPartChance = 0.6f;

    uint32_t vatsLimbOf(uint32_t limb) {
      switch (limb) {
        case LeftHand:  return 3;
        case RightHand: return 5;
        case LeftFoot:  return 7;
        case RightFoot: return 10;
        default:        return limb;
      }
    }

    // A function a game object's table gives, only when both are in the game's image
    uintptr_t slotOf(uintptr_t object, uintptr_t slot) {
      if (!VrGameMemory::readable(object, 4))
        return 0;

      uintptr_t table = *reinterpret_cast<const uintptr_t*>(object);

      if (table < 0x00400000 || table >= 0x01300000 || !VrGameMemory::readable(table + slot, 4))
        return 0;

      uintptr_t fn = *reinterpret_cast<const uintptr_t*>(table + slot);
      return fn >= 0x00401000 && fn < 0x01000000 ? fn : 0;
    }

    constexpr const char* SoundEnter      = "UIVATSEnter";
    constexpr const char* SoundExit       = "UIVATSExit";
    constexpr const char* SoundLowAp      = "UIVATSInsufficientAP";

    const uint8_t* playerCharacter() {
      if (!VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)))
        return nullptr;
      return *reinterpret_cast<const uint8_t* const*>(VrGame::Player);
    }

    bool inMenuMode() {
      if (!VrGameMemory::readable(VrGame::MenuMode, sizeof(uint8_t)))
        return false;
      return *reinterpret_cast<const uint8_t*>(VrGame::MenuMode) != 0;
    }

    float playerActionPoints(const uint8_t* pc) {
      if (!pc)
        return 0.0f;
      // 01/11 (crash: Gemini's table read counted the slot in entries, 0x0C of them: the twelfth function called): the
      // slot's offset in bytes, as vr_power_attack_rules reads it
      const uint8_t* values = pc + VrGame::ActorValueOwnerBase;
      uintptr_t table = *reinterpret_cast<const uintptr_t*>(values);
      auto getAv = reinterpret_cast<GetAvFloatFn>(*reinterpret_cast<const uintptr_t*>(table + VrGame::AvOwnerFloatSlot));
      return getAv(values, nullptr, VrGame::AvActionPoints);
    }

    // 01/11 (crash at 0x810FDA, a null HUD object's +0x98, called from the bullet time's PlayerCharacter::
    // DamageActionPoints each frame from the eyes' rendering): the points owed kept here, taken on the game's main
    // loop by the script command (player.DamageAV ActionPoints)
    std::atomic<float> g_owedPoints = { 0.0f };

    void damageActionPoints(const uint8_t* pc, float cost) {
      if (!pc || cost <= 0.0f)
        return;

      float owed = g_owedPoints.load();
      while (!g_owedPoints.compare_exchange_weak(owed, owed + cost)) { }
    }

  }

  namespace {

    void* refById(uint32_t id) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static int found = -1;

      if (found < 0)
        found = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));

      return id && found > 0 ? reinterpret_cast<FormByIdFn>(VrGame::FormById)(id) : nullptr;
    }

    // 02/11 (user: the glow must be V.A.T.S.'s own, prints of it): why the game's highlight hid the hands, arms and
    // weapon: the frame's drawing (0x870AA3, 0x870C8B) leaves the first person out while the highlight has a target
    // (0x5585E0, __thiscall on it). Those two calls answer "none" while it is ours (the bullet time's), so the
    // highlight (drawn by 0x8749B0, the limb's own shape as V.A.T.S.'s) and the hands are both drawn
    using HighlightTargetFn = void* (__fastcall*)(void* highlight, void* unused);
    constexpr uintptr_t HighlightTarget = 0x005585E0;
    constexpr uintptr_t FirstPersonHighlightChecks[] = { 0x00870AAA, 0x00870C92 };
    bool g_highlightKeepsHands = false;

    void* __fastcall highlightTargetHook(void* highlight, void* unused) {
      if (g_bulletTimeActive || g_litId)
        return nullptr;

      return reinterpret_cast<HighlightTargetFn>(HighlightTarget)(highlight, unused);
    }

    // 02/11 (user, a print: the marked limbs drawn by ours, the aimed one by the game's, "as the arm"): the
    // highlight's drawing (0x8749B0, __thiscall, called by the frame's drawing at 0x870A69 and 0x870C31) draws one
    // limb, its field +0x23C; drawn again for each other limb marked on the same NPC, that field set to it meanwhile.
    // Each limb keeps its own copy (+0x12C, +0x16C, by limb): all let go when the target changes (lightOnMainLoop)
    using HighlightDrawFn = void (__fastcall*)(void* self, void* unused);
    constexpr uintptr_t HighlightDraw = 0x008749B0;
    constexpr uintptr_t HighlightDrawCallSites[] = { 0x00870A69, 0x00870C31 };
    constexpr uintptr_t HighlightLimb   = 0x23C;
    constexpr uintptr_t HighlightRef    = 0x04;
    constexpr uint32_t  HighlightLimbs  = 16;
    bool g_highlightMany = false;
    uint32_t g_shownId = 0;

    void __fastcall highlightDrawHook(void* self, void* unused);

    // 02/11 (the crash at 0x800F66: 0x800F30, the highlight put on its reference, called by the frame's drawing
    // (0x8741AF) while the reference was none, the target being changed meanwhile): every call to it skipped then
    using HighlightApplyFn = void (__fastcall*)(void* self, void* unused, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    constexpr uintptr_t HighlightApply = 0x00800F30;
    constexpr uintptr_t HighlightApplyCallSites[] = { 0x008741AF, 0x00874A61, 0x00874A82, 0x00874B0B, 0x00874B36 };

    void __fastcall highlightApplyHook(void* self, void* unused, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e, uint32_t f) {
      uintptr_t h = reinterpret_cast<uintptr_t>(self);

      if (!h || !VrGameMemory::readable(h + HighlightRef, 4) || !*reinterpret_cast<const uintptr_t*>(h + HighlightRef)) {
        static uint32_t logs = 0;

        if (logs++ < 5)
          Logger::warn("VR: Bullet time: V.A.T.S.'s highlight with no reference not drawn (the crash at 0x800F66)");
        return;
      }

      reinterpret_cast<HighlightApplyFn>(HighlightApply)(self, unused, a, b, c, d, e, f);
    }

    void applyHighlight();

    void lightOnMainLoop() {
      static void* light = nullptr;
      static void* dark  = nullptr;
      static bool  tried = false;

      // 06/12 b: not in the add-on mode (it has no highlight): made the first time ours is chosen
      if (!tried && vrBulletTimeMode() != 1) {
        tried = true;
        // 02/11 (user, a print: V.A.T.S.'s highlight doubled in real time, "not depending on JohnnyGuitar"): neither
        // used; the limbs drawn by ours from their own skin (limbPoints)
        bool redirected = false;

        for (uintptr_t site : FirstPersonHighlightChecks)
          redirected = redirected && VrGameMemory::redirectCall(site, HighlightTarget, reinterpret_cast<const void*>(&highlightTargetHook));

        g_highlightKeepsHands = redirected;

        if (redirected) {
          bool many = true;

          for (uintptr_t site : HighlightApplyCallSites)
            many = many && VrGameMemory::redirectCall(site, HighlightApply, reinterpret_cast<const void*>(&highlightApplyHook));

          // 02/11 (user, prints: lag, the marked limbs still balls): the highlight's drawing no longer repeated per
          // limb; the marked limbs lit by JohnnyGuitar's body part highlight instead (marksOnMainLoop)
          g_highlightMany = false;
          (void) many;
        }
        Logger::info(redirected ? "VR: Bullet time: the limb aimed at glows by V.A.T.S.'s own highlight, the hands drawn with it"
                                : "VR: Bullet time: the first person's highlight checks not where expected, the limbs glow by ours");
        light = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iL\nBegin Function { rWho, fA, fB, fC }\n"
          "set iL to fA\nrWho.HighlightBodyPartAlt iL\nEnd\n");
        dark  = vrNvseCompile("ref rWho\nBegin Function { rWho }\nrWho.DeactivateAllHighlightsAlt\nEnd\n");
        Logger::info(light && dark ? "VR: Bullet time: the limb aimed at lit by JohnnyGuitar's HighlightBodyPartAlt"
                                   : "VR: Bullet time: JohnnyGuitar's highlight commands did not compile, no glow");
      }

      // 02/11: with its drawing hooked, the target changed there (applyHighlight), on the drawing's own thread
      if (!g_highlightMany)
        applyHighlight();
    }

    void applyHighlight() {
      // 01/11 (user, a print of JBT Improved: "will it look the same?"): the game's own highlight as the first try
      // made it (its exact look: the limb's outline, its name and hit chance), now on the main loop; the first-person
      // root shown again meanwhile (vrBulletTimeAimUpdate)
      // 06/12 b: nothing lit and nothing wanted (the add-on mode, out of the bullet time): nothing to do, as below
      if (!g_wantId.load() && !g_litId)
        return;

      void* highlight = highlightFound() ? reinterpret_cast<HighlightObjectFn>(HighlightObject)() : nullptr;

      if (!highlight)
        return;

      uint32_t id = g_wantId;
      int32_t limb = g_wantLimb;

      if (id == g_litId && limb == g_litDone)
        return;

      const uint32_t zero = 0;

      if (g_litId && (!id || limb < 0)) {
        reinterpret_cast<SetTargetFn>(SetTarget)(highlight, nullptr, 0, 0);
        reinterpret_cast<ClearPartsFn>(ClearParts)(highlight);
        reinterpret_cast<SetFieldFn>(SetField)(highlight, &zero);
      }

      g_litId   = 0;
      g_litDone = -1;

      if (!id || limb < 0)
        return;

      if (void* who = refById(id)) {
        // Every limb's copy let go (they were the last NPC's), then the limb aimed at
        if (g_highlightMany && id != g_shownId)
          for (uint32_t l = 0; l < HighlightLimbs; l++)
            reinterpret_cast<SetTargetFn>(SetTarget)(highlight, who, l, 0);

        g_shownId = id;

        reinterpret_cast<SetTargetFn>(SetTarget)(highlight, who, uint32_t(limb), 0);
        reinterpret_cast<SetFieldFn>(SetField)(highlight, &zero);
        g_litId   = id;
        g_litDone = limb;
      }
    }

  }


  void vrBulletTimeBeforeDraw() {
    if (!g_bulletTimeActive && !g_litId)
      return;

    const uint8_t* pc = playerCharacter();
    uintptr_t root = pc ? *reinterpret_cast<const uintptr_t*>(pc + VrGame::PlayerFirstPersonRoot) : 0;

    if (!root || pc[VrGame::PlayerThirdPerson] || !VrGameMemory::readable(root + VrGame::ObjectFlags, 4))
      return;

    uint32_t& flags = *reinterpret_cast<uint32_t*>(root + VrGame::ObjectFlags);

    if (flags & VrGame::ObjectFlagAppCulled) {
      flags &= ~VrGame::ObjectFlagAppCulled;
      static uint32_t logs = 0;

      if (logs++ < 5)
        Logger::info("VR: Bullet time: the first-person model shown again right before the frame's drawing");
    }
  }


  namespace {

    // 01/11 (user: some weapons' reload slowed with the world, only the NPCs should be): the player's own animations
    // (both his AnimData's controller managers: first and third person) played faster by the slow-down's inverse while
    // it lasts, as the quick draw found them (FalloutNV.exe 1.4.0.525: NiControllerManager 0x109619C, its sequences
    // +0x38, their end +0x3E; BSAnimGroupSequence 0x101DE3C, its frequency +0x28), given back after
    constexpr uintptr_t PlayerFirstPersonAnim = 0x690;
    constexpr uintptr_t RefGetAnimDataSlot    = 0x1E4;
    constexpr uintptr_t ManagerVtable         = 0x0109619C;
    constexpr uintptr_t AnimSequenceVtable    = 0x0101DE3C;
    constexpr uintptr_t ManagerSequences      = 0x38;
    constexpr uintptr_t ManagerSequenceEnd    = 0x3E;
    constexpr uintptr_t SequenceFrequency     = 0x28;
    constexpr uintptr_t AnimDataScan          = 0x180;
    constexpr uint32_t  MostSequences         = 512;

    std::unordered_map<uintptr_t, float> g_quickened;   // a sequence and its own frequency
    uintptr_t g_managerOffset = 0;

    bool readableAt(uintptr_t address, size_t size) {
      return address && VrGameMemory::readable(address, size);
    }

    uintptr_t managerOf(uintptr_t animData) {
      if (!readableAt(animData, AnimDataScan))
        return 0;

      if (g_managerOffset) {
        uintptr_t manager = *reinterpret_cast<const uintptr_t*>(animData + g_managerOffset);
        return readableAt(manager, 4) && *reinterpret_cast<const uintptr_t*>(manager) == ManagerVtable ? manager : 0;
      }

      for (uintptr_t o = 4; o < AnimDataScan; o += 4) {
        uintptr_t object = *reinterpret_cast<const uintptr_t*>(animData + o);

        // 23/11 (the Another Millenia crash in impactKind: a float 3.0 taken for a pointer, the cached readable() said yes): each field
        // asked of the system now, aligned, before its first word is read
        if (object >= 0x10000 && !(object & 3) && VrGameMemory::readableNow(object, 4)
         && *reinterpret_cast<const uintptr_t*>(object) == ManagerVtable) {
          g_managerOffset = o;
          return object;
        }
      }

      return 0;
    }

    void quicken(uintptr_t animData) {
      uintptr_t manager = managerOf(animData);

      if (!manager || !readableAt(manager + ManagerSequences, 8))
        return;

      uintptr_t sequences = *reinterpret_cast<const uintptr_t*>(manager + ManagerSequences);
      uint32_t  count     = *reinterpret_cast<const uint16_t*>(manager + ManagerSequenceEnd);

      if (!readableAt(sequences, 4) || count > MostSequences || !readableAt(sequences, count * 4))
        return;

      for (uint32_t i = 0; i < count; i++) {
        uintptr_t sequence = reinterpret_cast<const uintptr_t*>(sequences)[i];

        if (!readableAt(sequence, SequenceFrequency + 4) || *reinterpret_cast<const uintptr_t*>(sequence) != AnimSequenceVtable
         || g_quickened.count(sequence))
          continue;

        float& frequency = *reinterpret_cast<float*>(sequence + SequenceFrequency);
        g_quickened[sequence] = frequency;
        frequency = frequency / g_activeScale;
      }
    }

    void playerAnimsQuick(bool on) {
      const uint8_t* pc = playerCharacter();

      if (!on) {
        for (const auto& q : g_quickened) {
          if (readableAt(q.first, SequenceFrequency + 4) && *reinterpret_cast<const uintptr_t*>(q.first) == AnimSequenceVtable)
            *reinterpret_cast<float*>(q.first + SequenceFrequency) = q.second;
        }

        if (!g_quickened.empty())
          Logger::info(str::format("VR: Bullet time over: ", g_quickened.size(), " of the player's animations at their own speed again"));

        g_quickened.clear();
        return;
      }

      if (!pc)
        return;

      size_t before = g_quickened.size();
      uintptr_t player = reinterpret_cast<uintptr_t>(pc);
      uintptr_t first = *reinterpret_cast<const uintptr_t*>(player + PlayerFirstPersonAnim);
      quicken(first);

      uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(player);

      if (readableAt(vtable + RefGetAnimDataSlot, 4)) {
        using GetAnimDataFn = uintptr_t (__thiscall*)(uintptr_t object);
        uintptr_t third = reinterpret_cast<GetAnimDataFn>(*reinterpret_cast<const uintptr_t*>(vtable + RefGetAnimDataSlot))(player);

        if (third && third != first)
          quicken(third);
      }

      if (g_quickened.size() != before) {
        static uint32_t logs = 0;

        if (logs++ < 10)
          Logger::info(str::format("VR: Bullet time: ", g_quickened.size(), " of the player's animations ", 1.0f / g_activeScale,
            " times faster (his reloads and shots at their own speed)"));
      }
    }

  }


  void bulletLabelOnMainLoop();
  void marksOnMainLoop();


  void vrBulletTimeOnMainLoop() {
    lightOnMainLoop();
    bulletLabelOnMainLoop();
    marksOnMainLoop();

    // 01/11: the player's animations at his own speed while the world is slowed
    // 06/12 b: ours only; in the add-on mode the whole world slows, the player and his reloads too
    const bool ours = oursOn();
    {
      static bool quick = false;

      if (ours || quick) {
        playerAnimsQuick(ours);
        quick = ours;
      }
    }

    // 01/11 (user: Live Dismemberment's NPCs left without legs, arms, to take a little longer to die): its leg shot off
    // effect's own bleeding (LiveDismember.esp 001EFC, its second effect: 3 health a second on top of the blood loss's
    // 1) down to 1, once the game runs (none without the mod)
    {
      static bool done = false;
      const uint8_t* pc = playerCharacter();

      if (!done && pc && !(VrGameMemory::readable(VrGame::LoadingMenu, 4) && *reinterpret_cast<const uintptr_t*>(VrGame::LoadingMenu))) {
        done = true;
        // 22/11 (the log, every session: "did not compile"): SetNthEIMagnitude is no command of xNVSE, JIP LN, JohnnyGuitar
        // or ShowOff (an Oblivion one); JIP LN's SetNthEffectTraitNumeric item index trait value, trait 0 = magnitude
        // (001EFC is the SPEL LegShotOffEFFECT, its effect 1 of magnitude 3). It says whether the mod was there
        void* slower = vrNvseCompile("ref rWho\nref rScrpt\nint iRet\nBegin Function { rWho }\n"
          "if IsModLoaded \"LiveDismember.esp\"\nset rScrpt to GetFormFromMod \"LiveDismember.esp\" \"001EFC\"\n"
          "if rScrpt\nSetNthEffectTraitNumeric rScrpt 1 0 1\nset iRet to 1\nendif\nendif\nSetFunctionValue iRet\nEnd\n");
        double changed = 0.0;

        if (slower)
          vrNvseNumber(slower, const_cast<uint8_t*>(pc), changed);

        Logger::info(!slower ? "VR: Live Dismemberment: its bleeding's script did not compile (JIP LN NVSE?), left as it is"
          : changed > 0.5 ? "VR: Live Dismemberment: a leg shot off bleeds 1 health a second more, not 3 (they live longer)"
          : "VR: Live Dismemberment: not loaded (no LiveDismember.esp or its effect 001EFC), nothing changed");
      }
    }

    // 01/11 (user: only the NPCs slowed, not him): his speed multiplier times the slow-down's inverse while it lasts,
    // given back after
    {
      static void* getSpeed = nullptr;
      static void* setSpeed = nullptr;
      static bool  made     = false;
      static bool  fast     = false;
      static double kept    = 100.0;

      if (!made) {
        made = true;
        getSpeed = vrNvseCompile("ref rWho\nfloat fOld\nBegin Function { rWho }\nset fOld to rWho.GetAV SpeedMult\n"
          "SetFunctionValue fOld\nEnd\n");
        setSpeed = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iS\nBegin Function { rWho, fA, fB, fC }\n"
          "set iS to fA\nrWho.SetAV SpeedMult iS\nrWho.SetSpeedMult iS\nEnd\n");
      }

      const uint8_t* pc = playerCharacter();

      // 06/12 b: ours only (the add-on mode's player slows with the world)
      if (getSpeed && setSpeed && pc && ours != fast) {
        if (ours) {
          double old = 100.0;

          if (vrNvseNumber(getSpeed, const_cast<uint8_t*>(pc), old) && old >= 1.0 && old < 1000.0)
            kept = old;

          // 06/11 (user: in V.A.T.S. he runs too much; measured: at 200 he really runs at 6.5 m/s, at most 6 out of it, so the
          // slow-down takes less off him than its 0.35, and 1 / 0.35 was some 9 m/s): 140, some 4.5 m/s, his own run
          // 06/12 (the add-on mode's 30 %): the same real speed at any slow-down (1.4 x 0.35 = 0.49 of his speed kept), never below 1
          double SpeedShare = std::max(1.0, 1.4 * double(VrBulletTimeScale) / double(g_activeScale));
          vrNvseRunRefNumbers(setSpeed, const_cast<uint8_t*>(pc), float(kept * SpeedShare), 0.0f, 0.0f);
          Logger::info(str::format("VR: Bullet time: the player's speed ", kept, " -> ", kept * SpeedShare, " (the NPCs slowed, not him)"));
        } else {
          vrNvseRunRefNumbers(setSpeed, const_cast<uint8_t*>(pc), float(kept), 0.0f, 0.0f);
          Logger::info(str::format("VR: Bullet time over: the player's speed back to ", kept));
        }

        fast = ours;
      }

      // 06/11: how fast he really goes meanwhile (real time), against the 4 to 6 m/s of his run out of it
      if (g_bulletTimeActive && pc) {
        static VrVector3 lastAt = { };
        static auto lastTime = std::chrono::steady_clock::time_point();
        static uint32_t logs = 0;
        auto now = std::chrono::steady_clock::now();
        float seconds = std::chrono::duration<float>(now - lastTime).count();

        if (seconds >= 1.0f) {
          VrVector3 at = *reinterpret_cast<const VrVector3*>(pc + VrGame::RefLocation);
          VrVector3 moved = { at.x - lastAt.x, at.y - lastAt.y, 0.0f };

          if (seconds < 2.0f && logs < 40 && vrLength(moved) > 0.3f * VrGameUnitsPerMetre) {
            logs++;
            Logger::info(str::format("VR: Bullet time: the player really moves at ", vrLength(moved) / VrGameUnitsPerMetre / seconds, " m/s"));
          }

          lastAt = at;
          lastTime = now;
        }
      }
    }

    // 01/11: the first-person root shown again on the main loop too (before the game's update and drawing)
    if (g_bulletTimeActive) {
      const uint8_t* pc = playerCharacter();
      uintptr_t root = pc ? *reinterpret_cast<const uintptr_t*>(pc + VrGame::PlayerFirstPersonRoot) : 0;

      if (root && !pc[VrGame::PlayerThirdPerson] && VrGameMemory::readable(root + VrGame::ObjectFlags, 4)) {
        uint32_t& flags = *reinterpret_cast<uint32_t*>(root + VrGame::ObjectFlags);

        if (flags & VrGame::ObjectFlagAppCulled) {
          flags &= ~VrGame::ObjectFlagAppCulled;
          static uint32_t logs = 0;

          if (logs++ < 10)
            Logger::info("VR: Bullet time: the first-person root found culled on the main loop, shown again");
        }
      }
    }

    // 01/11 (user: "VATS Alternative - Bullet Time does what I want"): as that mod, the game's global time multiplier
    // (SetGlobalTimeMultiplier, its SGTM) and V.A.T.S.'s look (the image space modifier VATScamNoDOF) while it lasts
    {
      static void* enter = nullptr;
      static void* leave = nullptr;
      static bool  made  = false;
      static bool  on    = false;

      // 06/12 c (the log 19:10, L1841: compiled in the add-on mode too): never run (below), now not even made in the add-on mode
      if (!made && vrBulletTimeMode() != 1) {
        made  = true;
        enter = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
          "SetGlobalTimeMultiplier fA\nimod VATScamNoDOF\nEnd\n");
        leave = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
          "SetGlobalTimeMultiplier 1\nrimod VATScamNoDOF\nEnd\n");
        Logger::info(enter && leave ? "VR: Bullet time: the game's time multiplier and V.A.T.S.'s look (as VATS Alternative)"
                                    : "VR: Bullet time: the time multiplier's scripts did not compile");
      }

      const uint8_t* pc = playerCharacter();

      // 01/11: left out (see vrBulletTimeScale)
      if (false && enter && leave && pc && g_bulletTimeActive != on) {
        on = g_bulletTimeActive;
        vrNvseRunRefNumbers(on ? enter : leave, const_cast<uint8_t*>(pc), VrBulletTimeScale, 0.0f, 0.0f);
        Logger::info(on ? str::format("VR: Bullet time on: the game's time at ", VrBulletTimeScale * 100.0f, " %")
                        : std::string("VR: Bullet time off: the game's time back to normal"));
      }
    }

    // 06/12 (the Native Bullet Time add-on's behaviour): its time guard, AP drain and shots, kills, perks' effects
    // 06/12 b: only a run begun in the add-on mode (its multiplier set and given back there)
    vrBulletTimeAddonOnMainLoop(g_bulletTimeActive && g_activeAddon.load());
    // 06/12 d: the Pulso mode (the Wrist Boy add-on's behaviour) and the wrist row
    vrBulletTimeWristOnMainLoop();

    static void* script = nullptr;
    static bool  tried  = false;
    float owed = g_owedPoints.load();

    if (owed < 0.5f)
      return;

    if (!tried) {
      tried  = true;
      script = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nBegin Function { rWho, fA, fB, fC }\n"
        "rWho.DamageAV ActionPoints fA\nEnd\n");
      Logger::info(script ? "VR: Bullet time: its action points spent on the game's main loop"
                          : "VR: Bullet time: the action points' script did not compile, none spent");
    }

    const uint8_t* pc = playerCharacter();

    if (!script || !pc || (VrGameMemory::readable(VrGame::LoadingMenu, 4) && *reinterpret_cast<const uintptr_t*>(VrGame::LoadingMenu)))
      return;

    g_owedPoints.store(0.0f);
    vrNvseRunRefNumbers(script, const_cast<uint8_t*>(pc), owed, 0.0f, 0.0f);
  }


  bool vrBulletTimeIsActive() {
    return g_bulletTimeActive;
  }

  bool vrBulletTimeMarksActive() {
    return oursOn();
  }

  // 06/12 (vr_bullet_time_addon.cpp): AP owed, spent at the end of this main loop's turn
  void vrBulletTimeChargeAp(float points) {
    damageActionPoints(playerCharacter(), points);
  }

  float vrBulletTimePlayerAp() {
    const uint8_t* pc = playerCharacter();
    return pc ? playerActionPoints(pc) : 0.0f;
  }

  bool vrNetHasPeers();

  float vrBulletTimeScale() {
    // 01/11 (the log: with the game's time multiplier and V.A.T.S.'s look the frame's drawing culled the first-person
    // model: the hands and the gun gone): slowed by our timer's step again
    // 10/11 (the review: in co-op it slowed one world alone, the other's NPCs on at full speed): not with another player
    // 06/12: the mode's speed taken when it began; the steps counted for the add-on mode's time guard
    // 06/12 b: not in the add-on mode: the game's global time multiplier slows it (our step would slow it twice)
    if (!g_bulletTimeActive || g_activeAddon.load() || vrNetHasPeers())
      return 1.0f;

    g_slowedSteps++;
    return g_activeScale;
  }

  uint32_t vrBulletTimeSlowedSteps() {
    return g_slowedSteps.load();
  }

  namespace {

    // 06/12: stopped, with why (the add-on mode's log)
    void stopBulletTime(const char* why) {
      if (g_bulletTimeActive) {
        g_bulletTimeActive = false;
        vrPlayInterfaceSound(SoundExit);
        const uint8_t* pc = playerCharacter();
        vrBulletTimeAddonStopped(why, pc ? playerActionPoints(pc) : 0.0f);
      }

      putOut();
    }

  }

  void vrBulletTimeReset() {
    stopBulletTime("reset");
  }


  namespace {

    // 01/11: the limbs marked (the actor by form id, the bone by name), shot in turn
    struct Mark {
      uint32_t    id;
      const char* bone;
      uint32_t    limb;
      bool        alive = true;   // 01/11: living when marked (his marks dropped once he dies)
    };

    std::vector<Mark> g_marks;
    // 02/11 (user: "a limb is unmarked only once its NPC dies or the limb is shot off"): the marks kept, the shots
    // going round them in turn; guarded (the frame's drawing, the shots, the game's main loop)
    std::recursive_mutex g_marksLock;
    size_t g_markNext = 0;
    void* g_hiddenLogged = nullptr;
    // 02/11: the marked limbs lit by JohnnyGuitar's HighlightBodyPartAlt (the limb's own shape), not by ours
    std::atomic<bool> g_marksByJohnnyGuitar = { false };
    bool   g_shotWasLast = false;
    // 01/11 (user: more places marked): 24
    constexpr size_t  MostMarks = 24;
    bool        g_markWas  = false;
    uint32_t    g_aimId    = 0;
    const char* g_aimBone  = nullptr;
    uint32_t    g_aimLimb  = 0;
    uint32_t    g_markLogs = 0;

    void* formById(uint32_t id) {
      using FormByIdFn = void* (__cdecl*)(uint32_t id);
      static int found = -1;

      if (found < 0)
        found = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));

      return id && found > 0 ? reinterpret_cast<FormByIdFn>(VrGame::FormById)(id) : nullptr;
    }

    // 01/11: whether an actor (by form id) is dead
    bool deadNow(uint32_t id) {
      uintptr_t actor = reinterpret_cast<uintptr_t>(formById(id));
      uintptr_t isDead = actor ? slotOf(actor, VrGame::ActorIsDeadSlot) : 0;
      return isDead && (reinterpret_cast<uint32_t (__fastcall*)(uintptr_t, void*, uint32_t)>(isDead)(actor, nullptr, 0) & 0xFF);
    }

    // 01/11 (user: in the bullet time, the NPC aimed at dying, on to the next one): the marks of one marked living and
    // dead now taken off
    void dropDead() {
      for (size_t i = 0; i < g_marks.size();) {
        if (g_marks[i].alive && deadNow(g_marks[i].id)) {
          static uint32_t logs = 0;

          if (logs++ < 20)
            Logger::info(str::format("VR: Bullet time: a marked NPC died, his mark on '", g_marks[i].bone, "' dropped"));

          g_marks.erase(g_marks.begin() + i);
        } else {
          i++;
        }
      }
    }

    // Where a marked bone is now, none if its actor or bone is gone
    bool boneAt(uint32_t id, const char* name, VrVector3& at) {
      uintptr_t actor = reinterpret_cast<uintptr_t>(formById(id));
      uintptr_t get3D = actor ? slotOf(actor, VrGame::RefGet3DSlot) : 0;
      uintptr_t root  = get3D ? reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(get3D)(actor, nullptr) : 0;
      uintptr_t node  = root ? vrGameAsNode(root) : 0;
      uintptr_t bone  = node ? vrFindGameObject(node, name, 40) : 0;

      if (!bone)
        return false;

      std::memcpy(&at, reinterpret_cast<const void*>(bone + VrGame::ObjectWorldTranslation), sizeof(at));
      return true;
    }

  }


  namespace {

    // 01/11 (user: "it must mark exactly as V.A.T.S."): each limb's pieces, from bone to bone (a piece's end past its
    // last bone this share of it), this thick (m); 02/11 a negative share: the piece only past its last bone, as long
    // as that share of it (the hand beyond the wrist)
    struct Piece {
      const char* from;
      const char* to;
      float       past;
      float       radius;
    };

    struct LimbShape {
      uint32_t limb;
      Piece    pieces[3];
    };

    const LimbShape LimbShapes[] = {
      { 1,  { { "Bip01 Neck1", "Bip01 Head", -0.12f, 0.10f } } },
      { 0,  { { "Bip01 Pelvis", "Bip01 Spine2", 0.0f, 0.16f }, { "Bip01 Spine2", "Bip01 Neck1", 0.0f, 0.15f } } },
      { 3,  { { "Bip01 L UpperArm", "Bip01 L Forearm", 0.0f, 0.06f }, { "Bip01 L Forearm", "Bip01 L Hand", 0.0f, 0.048f } } },
      { 5,  { { "Bip01 R UpperArm", "Bip01 R Forearm", 0.0f, 0.06f }, { "Bip01 R Forearm", "Bip01 R Hand", 0.0f, 0.048f } } },
      { 7,  { { "Bip01 L Thigh", "Bip01 L Calf", 0.0f, 0.085f }, { "Bip01 L Calf", "Bip01 L Foot", 0.0f, 0.065f } } },
      { 10, { { "Bip01 R Thigh", "Bip01 R Calf", 0.0f, 0.085f }, { "Bip01 R Calf", "Bip01 R Foot", 0.0f, 0.065f } } },
      { LeftHand,  { { "Bip01 L Forearm", "Bip01 L Hand", -0.09f, 0.045f } } },
      { RightHand, { { "Bip01 R Forearm", "Bip01 R Hand", -0.09f, 0.045f } } },
      { LeftFoot,  { { "Bip01 L Foot", "Bip01 L Toe0", 0.25f, 0.05f } } },
      { RightFoot, { { "Bip01 R Foot", "Bip01 R Toe0", 0.25f, 0.05f } } },
    };

    bool limbPoints(uint32_t id, uint32_t limb, uint32_t kind, std::vector<VrLimbGlow>& out);

    void addLimbGlow(uint32_t id, uint32_t limb, uint32_t kind, std::vector<VrLimbGlow>& out) {
      if (limbPoints(id, limb, kind, out))
        return;

      for (const LimbShape& shape : LimbShapes) {
        if (shape.limb != limb)
          continue;

        for (const Piece& p : shape.pieces) {
          VrVector3 a, b;

          if (!p.from || !boneAt(id, p.from, a) || !boneAt(id, p.to, b))
            continue;

          if (p.past > 0.0f)
            b = b + (b - a) * p.past;
          else if (p.past < 0.0f) {
            VrVector3 d = b - a;
            float l = vrLength(d);
            VrVector3 beyond = b + (l > 1e-3f ? d * (-p.past * VrGameUnitsPerMetre / l) : VrVector3 { 0.0f, 0.0f, -p.past * VrGameUnitsPerMetre });
            a = b;
            b = beyond;
          }

          out.push_back({ a, b, p.radius * VrGameUnitsPerMetre, kind });
        }
      }
    }

  }


  namespace {
    float g_pullEase = 0.0f;
  }


  bool vrBulletTimePullHand(VrGameCameraPose& hand) {
    VrVector3 at;

    if (!oursOn() || g_marks.empty() || !boneAt(g_marks.front().id, g_marks.front().bone, at)) {
      g_pullEase = 0.0f;
      return false;
    }

    static uint32_t pullLogs = 0;

    if (pullLogs++ % 300 == 0 && pullLogs < 3000)
      Logger::info(str::format("VR: Bullet time: the right hand pulled towards the limb marked '", g_marks.front().bone, "'"));

    VrVector3 to = at - hand.position;
    float length = vrLength(to);

    if (length < 0.3f * VrGameUnitsPerMetre)
      return false;

    to = to * (1.0f / length);
    VrVector3 f = hand.forward * (1.0f / std::max(vrLength(hand.forward), 1e-4f));
    VrVector3 axis = { f.y * to.z - f.z * to.y, f.z * to.x - f.x * to.z, f.x * to.y - f.y * to.x };
    float s = vrLength(axis);
    float angle = std::atan2(s, vrDot(f, to));

    if (s < 1e-5f || angle < 1e-3f)
      return false;

    axis = axis * (1.0f / s);
    // 01/11 (user: marked, the hands and arms do not go where he shoots): most of the way (80 %, 40 degrees at most),
    // eased in over a quarter second
    static ULONGLONG was = 0;
    ULONGLONG now = GetTickCount64();
    float dt = was ? std::min(float(now - was) / 1000.0f, 0.1f) : 0.0f;
    was = now;
    g_pullEase = std::min(g_pullEase + dt / 0.25f, 1.0f);
    float turn = std::min(angle * 0.8f, 0.7f) * g_pullEase;
    float c = std::cos(turn), sn = std::sin(turn);
    auto rotate = [&] (const VrVector3& v) {
      VrVector3 x = { axis.y * v.z - axis.z * v.y, axis.z * v.x - axis.x * v.z, axis.x * v.y - axis.y * v.x };
      return v * c + x * sn + axis * (vrDot(axis, v) * (1.0f - c));
    };

    hand.forward = rotate(hand.forward);
    hand.up      = rotate(hand.up);
    hand.right   = rotate(hand.right);
    return true;
  }


  bool vrBulletTimeShotTarget(VrVector3& at) {
    // 06/12 b: no marks in the add-on mode: the shots go where the gun points, as real bullets
    if (!oursOn())
      return false;

    std::lock_guard<std::recursive_mutex> lock(g_marksLock);
    dropDead();

    // 01/11 (user: not every weapon): a shotgun's pellets, made together, all to the same limb (one mark a shot)
    static ULONGLONG lastAt = 0;
    static uint32_t  lastId = 0;
    static const char* lastBone = nullptr;
    ULONGLONG now = GetTickCount64();

    if (lastId && now - lastAt < 40 && boneAt(lastId, lastBone, at))
      return true;

    lastId = 0;

    while (!g_marks.empty()) {
      size_t i = g_markNext % g_marks.size();
      Mark m = g_marks[i];

      if (!boneAt(m.id, m.bone, at)) {
        g_marks.erase(g_marks.begin() + i);
        continue;
      }

      g_markNext    = i + 1;
      g_shotWasLast = i + 1 == g_marks.size();
      lastAt   = now;
      lastId   = m.id;
      lastBone = m.bone;

      if (g_markLogs++ < 40)
        Logger::info(str::format("VR: Bullet time: the shot goes to the limb marked (", m.limb, ", '", m.bone, "'), mark ",
          i + 1, " of ", g_marks.size()));
      return true;
    }

    return false;
  }


  void vrBulletTimeAimUpdate(const VrGameCameraPose& baseCamera, const VrPose& handInReference, bool hasHand,
      bool markPressed) {
    std::lock_guard<std::recursive_mutex> lock(g_marksLock);
    bool markNow = markPressed && !g_markWas;
    g_markWas = markPressed;
    // 06/12 b: the add-on mode has no limb marks, glows or labels (A does its own action): as out of the bullet time
    const bool ours = oursOn();

    if (!ours) {
      g_marks.clear();
      g_markNext = 0;
      g_aimId = 0;
      vrWoundsSetMarkers(nullptr, nullptr, 0);
      vrWoundsSetLimbGlows(nullptr, 0);
    }
    // 01/11 (user: the hands, arms and weapon vanish; the log after each limb lit: "the first-person model has not
    // been placed for 20 frames ... its root culled"): the game's highlight drawing culls the first-person root and
    // leaves it so: shown again every frame while a limb is lit (not in third person)
    // 01/11 (the log: the root culled two lines after "Bullet time on", before any limb lit): the whole bullet time
    if (g_bulletTimeActive || g_litId) {
      const uint8_t* pc = playerCharacter();
      uintptr_t root = pc && VrGameMemory::readable(reinterpret_cast<uintptr_t>(pc) + VrGame::PlayerFirstPersonRoot, 4)
        ? *reinterpret_cast<const uintptr_t*>(pc + VrGame::PlayerFirstPersonRoot) : 0;

      if (root && !pc[VrGame::PlayerThirdPerson] && VrGameMemory::readable(root + VrGame::ObjectFlags, 4)) {
        uint32_t& flags = *reinterpret_cast<uint32_t*>(root + VrGame::ObjectFlags);

        if (flags & VrGame::ObjectFlagAppCulled) {
          flags &= ~VrGame::ObjectFlagAppCulled;
          static uint32_t logs = 0;

          if (logs++ < 10)
            Logger::info("VR: Bullet time: the first-person root culled by the highlight, shown again");
        }
      }
    }

    if (!ours || !hasHand || inMenuMode()) {
      putOut();
      return;
    }

    const float u = VrGameUnitsPerMetre;
    auto toGame = [&baseCamera] (const VrVector3& v) {
      return baseCamera.right * v.x + baseCamera.up * v.y + baseCamera.forward * -v.z;
    };

    VrVector3 from = baseCamera.position + toGame(handInReference.position) * u;
    VrVector3 way  = toGame(vrRotate(handInReference.orientation, VrVector3 { 0.0f, 0.0f, -1.0f }));

    // 01/11 (user: not marking with every weapon; a rifle in both hands points away from the right controller): along
    // the barrel of the gun in the hand
    vrWeaponHandAimRay(from, way);
    way = way * (1.0f / std::max(vrLength(way), 1e-4f));

    if (!VrGameMemory::readable(VrGame::ProcessActors, sizeof(uintptr_t)) || !VrGameMemory::readable(VrGame::ProcessHighEnd, 4))
      return;

    auto actors = *reinterpret_cast<const uintptr_t* const*>(VrGame::ProcessActors);
    uint32_t end = std::min(*reinterpret_cast<const uint32_t*>(VrGame::ProcessHighEnd), 256u);
    uintptr_t self = reinterpret_cast<uintptr_t>(playerCharacter());
    void* bestActor = nullptr;
    int32_t bestLimb = -1;
    const char* bestBone = nullptr;
    float bestAngle = 0.26f;   // 15 degrees

    // 02/11 (user: the lock takes NPCs behind a wall, or jumps to them): every limb within the cone a candidate, the
    // nearest to the aim with nothing of the world between the gun and it taken (the game's ray, actors let through)
    struct Candidate {
      void*       actor;
      int32_t     limb;
      const char* bone;
      float       angle;
      VrVector3   at;
    };
    std::vector<Candidate> candidates;

    for (uint32_t i = 0; actors && i < end; i++) {
      uintptr_t actor = actors[i];

      if (!actor || actor == self)
        continue;

      uintptr_t isActor = slotOf(actor, VrGame::RefIsActorSlot);
      uintptr_t isDead  = slotOf(actor, VrGame::ActorIsDeadSlot);
      uintptr_t get3D   = slotOf(actor, VrGame::RefGet3DSlot);

      // 01/11 (user: dead NPCs marked too)
      (void) isDead;

      if (!isActor || !get3D
       || !(reinterpret_cast<uint32_t (__fastcall*)(uintptr_t, void*)>(isActor)(actor, nullptr) & 0xFF))
        continue;

      uintptr_t root = reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(get3D)(actor, nullptr);
      uintptr_t node = root ? vrGameAsNode(root) : 0;

      if (!node)
        continue;

      for (const Aimed& a : AimedBones) {
        uintptr_t bone = vrFindGameObject(node, a.bone, 40);

        if (!bone)
          continue;

        VrVector3 at;
        std::memcpy(&at, reinterpret_cast<const void*>(bone + VrGame::ObjectWorldTranslation), sizeof(at));
        VrVector3 to = at - from;
        float along = vrDot(to, way);

        if (along < 0.3f * u || along > 60.0f * u)
          continue;

        float angle = std::atan2(vrLength(to - way * along), along);

        if (angle < bestAngle)
          candidates.push_back({ reinterpret_cast<void*>(actor), int32_t(a.limb), a.bone, angle, at });
      }
    }

    std::sort(candidates.begin(), candidates.end(), [] (const Candidate& a, const Candidate& b) { return a.angle < b.angle; });

    {
      static uint32_t hiddenLogs = 0;
      uint32_t rays = 0;
      void* hiddenActor = nullptr;

      for (const Candidate& c : candidates) {
        // Not more than a few rays a frame; the same NPC's other limbs tried once he is found behind a wall
        if (rays >= 8)
          break;

        if (c.actor == hiddenActor)
          continue;

        VrVector3 to = c.at - from;
        float length = vrLength(to);
        // Stopped short of the limb: the NPC's own clothes and what he leans on not counted
        VrVector3 stop = length > 0.3f * u ? c.at - to * (0.15f * u / length) : c.at;
        rays++;

        if (vrClimbWorldBetween(from, stop)) {
          hiddenActor = c.actor;

          if (hiddenLogs < 30 && c.actor != g_hiddenLogged) {
            hiddenLogs++;
            g_hiddenLogged = c.actor;
            Logger::info(str::format("VR: Bullet time: limb ", c.limb, " of ", c.actor, " behind a wall, not taken (",
              c.angle * 57.29578f, " degrees off the aim)"));
          }
          continue;
        }

        bestAngle = c.angle;
        bestActor = c.actor;
        bestLimb  = c.limb;
        bestBone  = c.bone;
        break;
      }
    }

    g_aimId = bestActor && VrGameMemory::readable(reinterpret_cast<uintptr_t>(bestActor), 0x10)
      ? *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(bestActor) + 0x0C) : 0;
    g_aimBone = bestBone;
    g_aimLimb = uint32_t(std::max(bestLimb, 0));

    // A: the limb aimed at marked (V.A.T.S.'s queue)
    // 01/11 (user: as many marks as the weapon's rounds; reloaded, marking again): no more than the rounds in the clip
    int32_t rounds = vrPlayerClipRounds();
    size_t most = rounds > 0 ? std::min(size_t(rounds), MostMarks) : (rounds == 0 ? 0 : MostMarks);

    if (markNow && g_aimId && g_aimBone && g_marks.size() >= most && g_markLogs++ < 40)
      Logger::info(str::format("VR: Bullet time: no mark more, ", g_marks.size(), " for the ", rounds, " round(s) in the clip"));

    if (markNow && g_aimId && g_aimBone && g_marks.size() < most) {
      g_marks.push_back({ g_aimId, g_aimBone, g_aimLimb, !deadNow(g_aimId) });
      vrPlayInterfaceSound("UIVATSSelectTarget");

      if (g_markLogs++ < 40)
        Logger::info(str::format("VR: Bullet time: limb ", g_aimLimb, " ('", g_aimBone, "') marked, ", g_marks.size(), " marked"));
    }

    // The limbs glowing as V.A.T.S.'s: the one aimed at pulsing, the marked ones steady (each once)
    dropDead();

    {
      std::vector<VrLimbGlow> glows;

      std::vector<std::pair<uint32_t, uint32_t>> lit;

      // 02/11: with V.A.T.S.'s own highlight, as V.A.T.S. only the limb aimed at, lit by it
      for (const Mark& m : g_marks) {
        if (g_marksByJohnnyGuitar || (g_highlightKeepsHands && m.id == g_aimId && vatsLimbOf(m.limb) == vatsLimbOf(g_aimLimb)))
          continue;

        if (std::find(lit.begin(), lit.end(), std::make_pair(m.id, m.limb)) != lit.end())
          continue;

        lit.push_back({ m.id, m.limb });
        addLimbGlow(m.id, m.limb, 1, glows);
      }

      if (g_aimId && g_aimBone && !g_highlightKeepsHands)
        addLimbGlow(g_aimId, g_aimLimb, 0, glows);

      vrWoundsSetLimbGlows(glows.data(), uint32_t(glows.size()));
      vrWoundsSetMarkers(nullptr, nullptr, 0);
    }

    if (!bestActor) {
      putOut();
      return;
    }

    if (bestActor != g_litActor || bestLimb != g_litLimb) {
      g_litActor = bestActor;
      g_litLimb  = bestLimb;

      if (g_highlightKeepsHands)
        lightLimb(bestActor, vatsLimbOf(uint32_t(bestLimb)));
      // 01/11: the game's highlight culls the first-person model in the frame's drawing: ours only

      if (g_litLogs++ < 200)
        Logger::info(str::format("VR: Bullet time: limb ", bestLimb, " of ", bestActor, " glows (",
          bestAngle * 57.29578f, " degrees off the aim)"));
    }
  }

  void vrBulletTimeUpdate(const VrInputState& input, VrGameStateKind state, float dt) {
    const uint8_t* pc = playerCharacter();
    const bool addon = vrBulletTimeMode() == 1;
    // 06/12 (the Native Bullet Time add-on): its button may be right B (the game's jump then on the right stick's click)
    const VrAction button = vrBulletTimeOnB() ? VrAction::Jump : VrAction::Vats;
    // 20/11 (user: the view button "conflicts with the V.A.T.S."): piloting, V is the aircraft script's view key (sent by us)
    // and the click no bullet time's
    bool isPressed = !vrAircraftPiloting() && (input.actions.isPressed(button)
      || (GetAsyncKeyState('V') & 0x8000) != 0);
    // 06/12 (the add-on: it stops when any menu opens: Pip-Boy, pause, dialogue, container...): our game state's menus
    // (the menu mode, Real Time Menus' live menus, the Pip-Boy) as well as the game's menu mode
    bool menu = inMenuMode() || (addon && (state == VrGameStateKind::Menu || state == VrGameStateKind::PipBoy
      || state == VrGameStateKind::MainMenu || state == VrGameStateKind::Loading));
    static ULONGLONG menuClosedAt = 0;
    static bool wasMenu = false;

    if (!pc || menu) {
      if (g_bulletTimeActive)
        stopBulletTime(!pc ? "no player" : "a menu opened");
      // 06/12: the press held through the menu is no new press once it closes
      g_wasVatsPressed = isPressed;
      wasMenu = true;
      // 06/12 d: the Pulso mode / wrist row follow the controllers all the same (no press)
      vrBulletTimeWristFrame(input, state, dt, false);
      return;
    }

    if (wasMenu) {
      wasMenu = false;
      menuClosedAt = GetTickCount64();
    }

    bool justPressed = isPressed && !g_wasVatsPressed;
    g_wasVatsPressed = isPressed;

    // 06/12 (the add-on's MenuExitGuardMs 550): the press that closed a menu does not toggle it
    if (justPressed && (addon || vrBulletTimeOnB()) && GetTickCount64() - menuClosedAt < vrBulletTimeMenuGuardMs()) {
      static uint32_t logs = 0;

      if (logs++ < 10)
        Logger::info(str::format("VR: Bullet time: a press ", GetTickCount64() - menuClosedAt, " ms after a menu closed ignored (the guard is ",
          vrBulletTimeMenuGuardMs(), " ms)"));

      justPressed = false;
    }

    // 06/12 b: the mode changed in the VR menu while it lasts: stopped (each mode's run is its own: the multiplier or our step)
    if (g_bulletTimeActive && g_activeAddon.load() != addon)
      stopBulletTime("the mode changed");

    // 06/12: the add-on mode's own stop (AP empty), asked from the game's main loop
    {
      std::string why;

      if (vrBulletTimeAddonTakeStop(why) && g_bulletTimeActive) {
        stopBulletTime(why.c_str());
        vrPlayInterfaceSound(SoundLowAp);
      }
    }

    // 06/12 d (the Wrist Boy add-on, vr_bullet_time_wrist.cpp): in the Pulso mode the button switches its absolute bullet mode,
    // none of ours / the add-on mode's runs; the wrist row works in every mode
    if (vrBulletTimeMode() == 2) {
      if (g_bulletTimeActive)
        stopBulletTime("the mode changed");

      vrBulletTimeWristFrame(input, state, dt, justPressed);
      return;
    }

    vrBulletTimeWristFrame(input, state, dt, false);

    if (justPressed) {
      if (!g_bulletTimeActive && vrNetHasPeers()) {
        // 10/11 (the audit: in co-op it still sped the player up 40 %, spent his AP, and its camera bent his body in the
        // other player's game): not with another player
        static uint32_t said = 0;

        if (said++ < 5)
          Logger::info("VR: Bullet time: not in co-op (another player's world would not slow)");

        vrPlayInterfaceSound(SoundLowAp);
      } else if (!g_bulletTimeActive) {
        float ap = playerActionPoints(pc);
        // 06/12: the add-on mode has no cost to enter (its docs name none), only some AP to spend
        float need = addon ? 1.0f : VrBulletTimeStartupCost;

        if (ap < need) {
          vrPlayInterfaceSound(SoundLowAp);
          Logger::info(str::format("VR: Bullet time: not started, ", ap, " AP (", need, " needed)"));
        } else {
          g_activeScale = vrBulletTimeModeScale();
          // 06/12 b: the run's mode kept until it ends (set before it is seen as on by the game's main loop)
          g_activeAddon = addon;
          g_bulletTimeActive = true;

          if (!addon)
            damageActionPoints(pc, VrBulletTimeStartupCost);

          vrPlayInterfaceSound(SoundEnter);
          vrBulletTimeAddonStarted(ap);
        }
      } else {
        stopBulletTime("the button again");
      }
    }

    // 01/11 (user: "remove that time limit"): no action points spent while it lasts, it lasts until the click again
  }


  namespace {

    // 02/11: V.A.T.S.'s hit chance (FalloutNV.exe 1.4.0.525), as VATSMenu reckons a part's (0x7F1290): the chance
    // itself (__cdecl, 12 arguments, a float back: the player's actor values, the target, the player's weapon, the
    // target's weapon's condition (1 none), the player's weapon's factor (0x9A69C0, __cdecl player and weapon), his
    // perk's (0x8B0DD0, __thiscall player, 3; 1 without a weapon), the body part (an actor's), the target's weapon,
    // the part's visible share (1 here), the distance's factor (0x9A64D0, __cdecl player and target), the target's
    // size (twice 0x571600's, __thiscall target), 0); the body part from the target's base form (0x4181E0, its
    // slot 0x180: its BGSBodyPartData) by limb (0x5E50F0, __thiscall)
    using ChanceFn       = float (__cdecl*)(void*, void*, void*, float, float, float, void*, void*, float, float, float, uint32_t);
    using PlayerWeaponFn = float (__cdecl*)(void* player, void* weapon);
    using DistanceFn     = float (__cdecl*)(void* player, void* target);
    using PerkFn         = float (__fastcall*)(void* player, void* unused, uint32_t kind);
    using RadiusFn       = float (__fastcall*)(void* target, void* unused);
    using ObjectFn       = void* (__fastcall*)(void* object, void* unused);
    using BodyPartFn     = void* (__fastcall*)(void* data, void* unused, uint32_t limb);
    constexpr uintptr_t VatsChance       = 0x00646F70;
    constexpr uintptr_t WeaponFactor     = 0x009A69C0;
    constexpr uintptr_t DistanceFactor   = 0x009A64D0;
    constexpr uintptr_t PlayerPerk       = 0x008B0DD0;
    constexpr uintptr_t TargetRadius     = 0x00571600;
    constexpr uintptr_t TargetBase       = 0x004181E0;
    constexpr uintptr_t PartOfLimb       = 0x005E50F0;
    constexpr uintptr_t BodyPartDataSlot = 0x180;
    constexpr uintptr_t PlayerValues     = 0xA4;

    bool g_chanceFound = false;
    bool g_chanceTried = false;

    bool chanceFound() {
      if (!g_chanceTried) {
        g_chanceTried = true;
        static const uint8_t Prologue[] = { 0x55, 0x8B, 0xEC };
        g_chanceFound = true;

        for (uintptr_t f : { VatsChance, WeaponFactor, DistanceFactor, PlayerPerk, TargetRadius, TargetBase, PartOfLimb })
          g_chanceFound = g_chanceFound && VrGameMemory::matches(f, Prologue, sizeof(Prologue));

        Logger::info(g_chanceFound ? "VR: Bullet time: the limbs' hit chance as V.A.T.S. reckons it"
                                   : "VR: Bullet time: V.A.T.S.'s hit chance not where expected, none shown");
      }

      return g_chanceFound;
    }

    // The chance of the player's weapon at a limb of an actor, 0 to 95, -1 unknown
    int32_t hitChance(uintptr_t actor, uint32_t limb) {
      const uint8_t* pc = playerCharacter();

      if (!pc || !actor || !chanceFound())
        return -1;

      int32_t type = -1;
      void* weapon = const_cast<uint8_t*>(VrWeaponDrawn::equippedWeapon(type));
      void* player = const_cast<uint8_t*>(pc);
      void* target = reinterpret_cast<void*>(actor);
      void* base   = reinterpret_cast<ObjectFn>(TargetBase)(target, nullptr);
      uintptr_t dataFn = base ? slotOf(reinterpret_cast<uintptr_t>(base), BodyPartDataSlot) : 0;
      void* data   = dataFn ? reinterpret_cast<ObjectFn>(dataFn)(base, nullptr) : nullptr;
      void* part   = data ? reinterpret_cast<BodyPartFn>(PartOfLimb)(data, nullptr, vatsLimbOf(limb)) : nullptr;
      float weaponFactor = weapon ? reinterpret_cast<PlayerWeaponFn>(WeaponFactor)(player, weapon) : 1.0f;
      float perk   = weapon ? reinterpret_cast<PerkFn>(PlayerPerk)(player, nullptr, 3) : 1.0f;
      float size   = 2.0f * reinterpret_cast<RadiusFn>(TargetRadius)(target, nullptr);
      float range  = reinterpret_cast<DistanceFn>(DistanceFactor)(player, target);
      float chance = reinterpret_cast<ChanceFn>(VatsChance)(const_cast<uint8_t*>(pc) + PlayerValues, target, weapon,
        1.0f, weaponFactor, perk, part, nullptr, 1.0f, range, size, 0);

      static uint32_t logs = 0;

      if (logs++ < 20)
        Logger::info(str::format("VR: Bullet time: V.A.T.S.'s chance at limb ", limb, ": ", chance, " (weapon ", weaponFactor,
          ", perk ", perk, ", distance ", range, ", size ", size, ", part ", part, ")"));

      if (!std::isfinite(chance))
        return -1;

      if (chance <= 1.0f)
        chance *= 100.0f;

      if (vatsLimbOf(limb) != limb)
        chance *= SmallPartChance;

      return int32_t(std::lround(std::clamp(chance, 0.0f, 95.0f)));
    }

    uint32_t g_labelId      = 0;
    uint32_t g_labelLimb    = 0;
    int32_t  g_labelPercent = -1;

    const char* limbName(uint32_t limb) {
      switch (limb) {
        case 0:  return "Torso";
        case 1:  return vrMenuWordsKept("Cabe\xE7" "a");
        case 3:  return vrMenuWordsKept("Bra\xE7" "o Esquerdo");
        case 5:  return vrMenuWordsKept("Bra\xE7" "o Direito");
        case 7:  return "Perna Esquerda";
        case 10: return "Perna Direita";
        case LeftHand:  return vrMenuWordsKept("M\xE3o Esquerda");
        case RightHand: return vrMenuWordsKept("M\xE3o Direita");
        case LeftFoot:  return vrMenuWordsKept("P\xE9 Esquerdo");
        case RightFoot: return vrMenuWordsKept("P\xE9 Direito");
        default: return "Corpo";
      }
    }

  }


  // 02/11: the chance at the limb aimed at, now and then (the game's main loop)
  void bulletLabelOnMainLoop() {
    static uint32_t loops = 0;

    if (!oursOn() || !g_aimId) {
      g_labelPercent = -1;
      return;
    }

    if (g_labelId != g_aimId || g_labelLimb != g_aimLimb || (loops++ % 15) == 0) {
      uintptr_t actor = reinterpret_cast<uintptr_t>(formById(g_aimId));
      g_labelPercent = actor ? hitChance(actor, g_aimLimb) : -1;
      g_labelId   = g_aimId;
      g_labelLimb = g_aimLimb;
    }
  }


  bool vrBulletTimeAimLabel(VrVector3& at, std::string& name, int32_t& percent) {
    if (!oursOn() || !g_aimId || !g_aimBone || g_labelId != g_aimId || g_labelLimb != g_aimLimb
     || g_labelPercent < 0 || !boneAt(g_aimId, g_aimBone, at))
      return false;

    name    = limbName(g_aimLimb);
    percent = g_labelPercent;
    return true;
  }


  namespace {

    // 02/11: the last marked shot's camera: which, when it began, from where, to whom (the mark's actor and bone)
    uint32_t    g_cameraKind = 0;
    struct Cinema {
      uint32_t    kind  = 0;
      ULONGLONG   since = 0;
      VrVector3   from  = { };
      VrVector3   to    = { };
      uint32_t    id    = 0;
      const char* bone  = nullptr;
      float       side  = 1.0f;
      bool        shown = false;
      ULONGLONG   lastShot = 0;
    } g_cinema;
    // How long each lasts (s)
    constexpr float CinemaNpc    = 1.8f;
    constexpr float CinemaBullet = 1.6f;
    constexpr float CinemaZoom   = 1.5f;

    float cinemaLength(uint32_t kind) {
      return kind == 1 ? CinemaNpc : kind == 2 ? CinemaBullet : CinemaZoom;
    }

    VrGameCameraPose looking(const VrVector3& at, const VrVector3& to) {
      VrGameCameraPose pose;
      VrVector3 f = to - at;
      float l = vrLength(f);
      f = l > 1e-3f ? f * (1.0f / l) : VrVector3 { 0.0f, 1.0f, 0.0f };
      VrVector3 r = { f.y, -f.x, 0.0f };
      float rl = vrLength(r);
      r = rl > 1e-3f ? r * (1.0f / rl) : VrVector3 { 1.0f, 0.0f, 0.0f };
      VrVector3 u = { r.y * f.z - r.z * f.y, r.z * f.x - r.x * f.z, r.x * f.y - r.y * f.x };
      pose.position = at;
      pose.forward  = f;
      pose.right    = r;
      pose.up       = u;
      return pose;
    }

    float smooth(float t) {
      t = std::clamp(t, 0.0f, 1.0f);
      return t * t * (3.0f - 2.0f * t);
    }

  }


  void vrBulletTimeSetCamera(uint32_t kind) {
    if (kind != g_cameraKind)
      Logger::info(str::format("VR: Bullet time: the last marked shot's camera ", kind));

    g_cameraKind = kind;
  }


  void vrBulletTimeShotFired(const VrVector3& from, const VrVector3& to) {
    // The last mark shot: its camera, once (not again for the shotgun's other pellets)
    {
      std::lock_guard<std::recursive_mutex> lock(g_marksLock);

      if (g_cinema.kind) {
        g_cinema.lastShot = GetTickCount64();
        return;
      }

      if (!g_cameraKind || !g_shotWasLast)
        return;

      g_shotWasLast = false;
    }

    static uint32_t chance = 0;
    uint32_t kind = g_cameraKind == 4 ? 1 + (chance++ % 3) : g_cameraKind;
    g_cinema = Cinema();
    g_cinema.kind  = kind;
    g_cinema.since = GetTickCount64();
    g_cinema.from  = from;
    g_cinema.to    = to;
    g_cinema.id    = g_aimId;
    g_cinema.bone  = nullptr;
    g_cinema.side  = (chance & 1) ? 1.0f : -1.0f;
    Logger::info(str::format("VR: Bullet time: the last marked shot seen from camera ", kind));
  }


  bool vrBulletTimeCamera(const VrGameCameraPose& own, VrGameCameraPose& pose, bool firing) {
    if (!g_cinema.kind)
      return false;

    // 02/11 (user: "on the NPC's camera I keep shooting and my bullets do not show"): the shots go on from the hand
    // where the player is (the renderer keeps it there), seen from the camera; while shooting it lasts, held before
    // its end
    if (!g_cinema.shown) {
      g_cinema.shown = true;
      g_cinema.since = GetTickCount64();
    }

    // 02/11 (user: "held while the trigger is held was not good: out of rounds it stops"): held by the shots
    // themselves, ending 0.6 s after the last one (the trigger no matter)
    (void) firing;

    if (g_cinema.lastShot) {
      ULONGLONG now = GetTickCount64();
      ULONGLONG hold = ULONGLONG(std::max(cinemaLength(g_cinema.kind) - 0.6f, 0.2f) * 1000.0f);

      if (now - g_cinema.lastShot < 600 && now - g_cinema.since > hold)
        g_cinema.since = now - hold;
    }

    const float u = VrGameUnitsPerMetre;
    float t = float(GetTickCount64() - g_cinema.since) / 1000.0f;
    float length = cinemaLength(g_cinema.kind);

    if (t > length || vrLength(g_cinema.to - g_cinema.from) < 0.5f * u) {
      g_cinema = Cinema();
      return false;
    }

    VrVector3 target = g_cinema.to;
    VrVector3 way = target - g_cinema.from;
    float distance = vrLength(way);
    VrVector3 dir = way * (1.0f / distance);
    VrVector3 side = { dir.y, -dir.x, 0.0f };
    float sideLength = vrLength(side);
    side = sideLength > 1e-3f ? side * (g_cinema.side / sideLength) : VrVector3 { 1.0f, 0.0f, 0.0f };

    switch (g_cinema.kind) {
      case 1: {
        // Beside the NPC, a little behind his line to the player and above him, looking at him
        VrVector3 at = target - dir * (1.6f * u) + side * (1.4f * u) + VrVector3 { 0.0f, 0.0f, 0.3f * u };
        float in = smooth(t / 0.3f);
        VrVector3 eye = own.position + (at - own.position) * in;
        pose = looking(eye, target);
        return true;
      }

      case 2: {
        // Riding the bullet from the muzzle to a metre short of him, then held there
        float fly = smooth(t / (0.6f * length));
        VrVector3 at = g_cinema.from + dir * ((distance - 1.0f * u) * fly) + VrVector3 { 0.0f, 0.0f, 0.05f * u };
        pose = looking(at, target);
        return true;
      }

      default: {
        // A slow zoom from the eyes most of the way to him
        float in = smooth(t / (0.7f * length));
        VrVector3 at = own.position + (target - own.position) * (0.7f * in);
        pose = looking(at, target);
        return true;
      }
    }
  }


  // 02/11 (user: "a limb is unmarked only once its NPC dies or the limb is shot off"): a marked limb shot off
  // (the game's IsLimbGone: V.A.T.S.'s limb and its further parts) unmarked, now and then on the game's main loop
  void marksOnMainLoop() {
    static void* gone[5] = { };
    static bool tried = false;
    static uint32_t loops = 0;

    {
      static void* light = nullptr;
      static void* dark  = nullptr;
      static bool  made  = false;
      static std::vector<std::pair<uint32_t, uint32_t>> lit;

      // 06/12 b: not in the add-on mode (no marks there): made the first time ours is chosen
      if (!made && vrBulletTimeMode() != 1) {
        made  = true;
        light = vrNvseCompile("ref rWho\nfloat fA\nfloat fB\nfloat fC\nint iL\nBegin Function { rWho, fA, fB, fC }\n"
          "set iL to fA\nrWho.HighlightBodyPartAlt iL\nEnd\n");
        dark  = vrNvseCompile("ref rWho\nBegin Function { rWho }\nrWho.DeactivateAllHighlightsAlt\nEnd\n");
        g_marksByJohnnyGuitar = false;
        Logger::info(light && dark ? "VR: Bullet time: the marked limbs lit by JohnnyGuitar's HighlightBodyPartAlt"
                                   : "VR: Bullet time: JohnnyGuitar's highlight not there, the marked limbs glow by ours");
      }

      if (false && light && dark) {
        std::vector<std::pair<uint32_t, uint32_t>> want;

        if (g_bulletTimeActive) {
          std::lock_guard<std::recursive_mutex> lock(g_marksLock);

          for (const Mark& m : g_marks) {
            std::pair<uint32_t, uint32_t> p = { m.id, vatsLimbOf(m.limb) };

            if (std::find(want.begin(), want.end(), p) == want.end())
              want.push_back(p);
          }
        }

        if (want != lit) {
          std::vector<uint32_t> actors;

          for (const auto& p : lit)
            if (std::find(actors.begin(), actors.end(), p.first) == actors.end())
              actors.push_back(p.first);

          for (uint32_t id : actors)
            if (void* actor = formById(id))
              vrNvseRunRefNumbers(dark, actor, 0.0f, 0.0f, 0.0f);

          for (const auto& p : want)
            if (void* actor = formById(p.first))
              vrNvseRunRefNumbers(light, actor, float(p.second), 0.0f, 0.0f);

          static uint32_t logs = 0;

          if (logs++ < 20)
            Logger::info(str::format("VR: Bullet time: ", want.size(), " marked limb(s) lit by JohnnyGuitar's highlight"));

          lit = want;
        }
      }
    }

    if (!tried && vrBulletTimeMode() != 1) {
      tried = true;
      const char* texts[5] = {
        "ref rWho\nfloat f\nBegin Function { rWho }\nset f to (rWho.IsLimbGone 1) + (rWho.IsLimbGone 2) + (rWho.IsLimbGone 13)\nSetFunctionValue f\nEnd\n",
        "ref rWho\nfloat f\nBegin Function { rWho }\nset f to (rWho.IsLimbGone 3) + (rWho.IsLimbGone 4)\nSetFunctionValue f\nEnd\n",
        "ref rWho\nfloat f\nBegin Function { rWho }\nset f to (rWho.IsLimbGone 5) + (rWho.IsLimbGone 6)\nSetFunctionValue f\nEnd\n",
        "ref rWho\nfloat f\nBegin Function { rWho }\nset f to (rWho.IsLimbGone 7) + (rWho.IsLimbGone 8) + (rWho.IsLimbGone 9)\nSetFunctionValue f\nEnd\n",
        "ref rWho\nfloat f\nBegin Function { rWho }\nset f to (rWho.IsLimbGone 10) + (rWho.IsLimbGone 11) + (rWho.IsLimbGone 12)\nSetFunctionValue f\nEnd\n" };
      bool all = true;

      for (uint32_t i = 0; i < 5; i++)
        all = (gone[i] = vrNvseCompile(texts[i])) != nullptr && all;

      Logger::info(all ? "VR: Bullet time: a marked limb shot off is unmarked (IsLimbGone)"
                       : "VR: Bullet time: IsLimbGone did not compile, some marks stay until death");
    }

    if (!oursOn() || !tried || (loops++ % 20) != 0)
      return;

    std::lock_guard<std::recursive_mutex> lock(g_marksLock);

    for (size_t i = 0; i < g_marks.size();) {
      uint32_t limb = vatsLimbOf(g_marks[i].limb);
      void* script = limb == 1 ? gone[0] : limb == 3 ? gone[1] : limb == 5 ? gone[2] : limb == 7 ? gone[3] : limb == 10 ? gone[4] : nullptr;
      void* actor = script ? formById(g_marks[i].id) : nullptr;
      double value = 0.0;

      if (actor && vrNvseNumber(script, actor, value) && value > 0.5) {
        Logger::info(str::format("VR: Bullet time: the limb marked ('", g_marks[i].bone, "') was shot off, unmarked"));
        g_marks.erase(g_marks.begin() + i);
      } else {
        i++;
      }
    }
  }


  namespace {

    void __fastcall highlightDrawHook(void* self, void* unused) {
      applyHighlight();
      reinterpret_cast<HighlightDrawFn>(HighlightDraw)(self, unused);

      if (!g_bulletTimeActive || !g_highlightMany || !g_litId)
        return;

      void* highlight = reinterpret_cast<HighlightObjectFn>(HighlightObject)();
      uintptr_t h = reinterpret_cast<uintptr_t>(highlight);

      if (!h || !VrGameMemory::readable(h, HighlightLimb + 4))
        return;

      uintptr_t ref = *reinterpret_cast<const uintptr_t*>(h + HighlightRef);
      uint32_t id = ref && VrGameMemory::readable(ref, 0x10) ? *reinterpret_cast<const uint32_t*>(ref + 0x0C) : 0;

      if (!id || id != g_litId)
        return;

      uint32_t& limbField = *reinterpret_cast<uint32_t*>(h + HighlightLimb);
      uint32_t aimed = limbField;
      uint32_t drawn[HighlightLimbs] = { };
      uint32_t count = 0;

      {
        std::lock_guard<std::recursive_mutex> lock(g_marksLock);

        for (const Mark& m : g_marks) {
          uint32_t l = vatsLimbOf(m.limb);

          if (m.id != id || l == aimed || l >= HighlightLimbs || std::find(drawn, drawn + count, l) != drawn + count)
            continue;

          drawn[count++] = l;
        }
      }

      for (uint32_t i = 0; i < count; i++) {
        limbField = drawn[i];
        reinterpret_cast<HighlightDrawFn>(HighlightDraw)(self, unused);
      }

      limbField = aimed;

      static uint32_t logs = 0;

      if (count && logs++ < 10)
        Logger::info(str::format("VR: Bullet time: V.A.T.S.'s highlight drawn on ", count, " more marked limb(s)"));
    }

  }


  namespace {

    // 02/11 (user: the limbs marked as V.A.T.S. marks them, the limb's own shape, the aimed one blue, the marked ones
    // orange): the limb drawn from its NPC's own skinned meshes, each vertex where its bones put it now (as the
    // game skins it: NiSkinData +0x40 its bones' data, 0x4C each: skin to bone (NiTransform), bound, +0x44 the
    // vertices' weights (u16 vertex, float weight), +0x48 their count; +0x44 the bone count), the vertices of the
    // limb by the bone weighing most on each
    constexpr uintptr_t SkinDataBones      = 0x40;
    constexpr uintptr_t SkinDataBoneCount  = 0x44;
    constexpr uintptr_t BoneDataSize       = 0x4C;
    constexpr uintptr_t BoneDataWeights    = 0x44;
    constexpr uintptr_t BoneDataWeightCount = 0x48;
    constexpr uintptr_t GeometryData        = 0xB8;
    constexpr uintptr_t GeometrySkin        = 0xBC;
    constexpr uintptr_t SkinInstanceData    = 0x08;
    constexpr uintptr_t SkinInstanceBones   = 0x14;
    constexpr uintptr_t DataVertexCount     = 0x08;
    constexpr uintptr_t DataVertices        = 0x20;
    // Its normals (NiPoint3*, one a vertex, after the vertices' pointer)
    constexpr uintptr_t DataNormals         = 0x24;
    constexpr uintptr_t AsGeometrySlot      = 0x18;
    // 02/11 (user, a print: "no folds, as before"): denser and fatter points, the silhouette smooth, no holes inside
    constexpr uint32_t  MostPointsPerLimb   = 3000;
    // A point's size (m), its outline's band (m, and more per metre away)
    constexpr float     PointRadius         = 0.03f;

    struct SkinVertex {
      uint16_t index;
      uint8_t  limb;    // 0 torso, 1 head, 3/5 arms, 7/10 legs
      uint8_t  part;    // 20-23 a hand or foot (its arm's or leg's too), else 0
      uint8_t  bones[4];
      float    weights[4];
    };

    struct SkinMesh {
      uintptr_t geometry = 0;
      std::vector<SkinVertex> vertices;
    };

    struct ActorSkin {
      uint32_t  id = 0;
      ULONGLONG built = 0;
      std::vector<SkinMesh> meshes;
      bool      sane = true;
    };

    std::vector<ActorSkin> g_skins;

    void limbOfBone(const char* name, uint8_t& limb, uint8_t& part) {
      limb = 0;
      part = 0;

      if (!name)
        return;

      auto has = [&] (const char* s) { return std::strstr(name, s) != nullptr; };
      bool left = has(" L ") || has("L Thigh") || has("LUp");
      bool right = has(" R ") || has("R Thigh") || has("RUp");

      if (has("Head") || has("Neck") || has("Hair") || has("Face") || has("Jaw") || has("Eye") || has("Brow") || has("Lip"))
        limb = 1;
      else if (has("UpperArm") || has("Forearm") || has("ForeTwist") || has("UpArm") || has("Hand") || has("Finger")) {
        limb = left ? 3 : right ? 5 : 0;
        if (limb && (has("Hand") || has("Finger")))
          part = left ? 20 : 21;
      } else if (has("Thigh") || has("Calf") || has("Foot") || has("Toe")) {
        limb = left ? 7 : right ? 10 : 0;
        if (limb && (has("Foot") || has("Toe")))
          part = left ? 22 : 23;
      }
    }

    uintptr_t asGeometry(uintptr_t object) {
      if (!VrGameMemory::readable(object, 4))
        return 0;

      uintptr_t fn = slotOf(object, AsGeometrySlot);
      return fn ? reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(fn)(object, nullptr) : 0;
    }

    bool buildSkin(uint32_t id, ActorSkin& skin) {
      skin = ActorSkin();
      skin.id = id;
      skin.built = GetTickCount64();
      uintptr_t actor = reinterpret_cast<uintptr_t>(formById(id));
      uintptr_t get3D = actor ? slotOf(actor, VrGame::RefGet3DSlot) : 0;
      uintptr_t root  = get3D ? reinterpret_cast<uintptr_t (__fastcall*)(uintptr_t, void*)>(get3D)(actor, nullptr) : 0;

      if (!root)
        return false;

      uint32_t vertexTotal = 0;

      vrVisitGameObjects(root, 24, [&] (uintptr_t object, uint32_t) {
        uintptr_t geometry = asGeometry(object);

        if (!geometry || !VrGameMemory::readable(geometry, GeometrySkin + 4))
          return;

        uintptr_t data   = *reinterpret_cast<const uintptr_t*>(geometry + GeometryData);
        uintptr_t inst   = *reinterpret_cast<const uintptr_t*>(geometry + GeometrySkin);

        if (!data || !inst || !VrGameMemory::readable(data, DataVertices + 4) || !VrGameMemory::readable(inst, SkinInstanceBones + 4))
          return;

        uint16_t  count    = *reinterpret_cast<const uint16_t*>(data + DataVertexCount);
        uintptr_t vertices = *reinterpret_cast<const uintptr_t*>(data + DataVertices);
        uintptr_t skinData = *reinterpret_cast<const uintptr_t*>(inst + SkinInstanceData);
        uintptr_t bones    = *reinterpret_cast<const uintptr_t*>(inst + SkinInstanceBones);

        if (!count || !vertices || !skinData || !bones || !VrGameMemory::readable(vertices, count * 12u)
         || !VrGameMemory::readable(skinData, SkinDataBoneCount + 4))
          return;

        uint32_t  boneCount = *reinterpret_cast<const uint32_t*>(skinData + SkinDataBoneCount);
        uintptr_t boneData  = *reinterpret_cast<const uintptr_t*>(skinData + SkinDataBones);

        if (!boneCount || boneCount > 255 || !boneData || !VrGameMemory::readable(boneData, boneCount * BoneDataSize)
         || !VrGameMemory::readable(bones, boneCount * 4))
          return;

        std::vector<SkinVertex> all(count);

        for (uint32_t v = 0; v < count; v++) {
          all[v] = SkinVertex();
          all[v].index = uint16_t(v);
        }

        for (uint32_t b = 0; b < boneCount; b++) {
          uintptr_t bd = boneData + b * BoneDataSize;
          uintptr_t weights = *reinterpret_cast<const uintptr_t*>(bd + BoneDataWeights);
          uint16_t  n = *reinterpret_cast<const uint16_t*>(bd + BoneDataWeightCount);

          if (!weights || !n || !VrGameMemory::readable(weights, n * 8u))
            continue;

          for (uint32_t k = 0; k < n; k++) {
            uint16_t v = *reinterpret_cast<const uint16_t*>(weights + k * 8);
            float    w = *reinterpret_cast<const float*>(weights + k * 8 + 4);

            if (v >= count || !(w > 0.0f))
              continue;

            // Kept: the four heaviest
            SkinVertex& sv = all[v];
            uint32_t slot = 0;

            for (uint32_t q = 1; q < 4; q++)
              if (sv.weights[q] < sv.weights[slot])
                slot = q;

            if (w > sv.weights[slot]) {
              sv.weights[slot] = w;
              sv.bones[slot] = uint8_t(b);
            }
          }
        }

        SkinMesh mesh;
        mesh.geometry = geometry;

        for (SkinVertex& sv : all) {
          uint32_t heaviest = 0;
          float total = 0.0f;

          for (uint32_t q = 0; q < 4; q++) {
            total += sv.weights[q];
            if (sv.weights[q] > sv.weights[heaviest])
              heaviest = q;
          }

          if (!(total > 0.0f))
            continue;

          for (uint32_t q = 0; q < 4; q++)
            sv.weights[q] /= total;

          uintptr_t bone = *reinterpret_cast<const uintptr_t*>(bones + sv.bones[heaviest] * 4);
          const char* name = bone && VrGameMemory::readable(bone, 0x0C) ? *reinterpret_cast<const char* const*>(bone + VrGame::ObjectName) : nullptr;
          limbOfBone(name && VrGameMemory::readable(reinterpret_cast<uintptr_t>(name), 4) ? name : nullptr, sv.limb, sv.part);
          mesh.vertices.push_back(sv);
        }

        vertexTotal += uint32_t(mesh.vertices.size());

        if (!mesh.vertices.empty())
          skin.meshes.push_back(std::move(mesh));
      });

      static uint32_t logs = 0;

      if (logs++ < 20)
        Logger::info(str::format("VR: Bullet time: the skin of ", id, ": ", skin.meshes.size(), " skinned mesh(es), ", vertexTotal,
          " vertices weighed to their bones"));

      return !skin.meshes.empty();
    }

    // A vertex where its bones put it now: each bone's world transform after its skin to bone transform
    struct Affine {
      float r[9];
      VrVector3 t;
      float s;
    };

    Affine readAffine(uintptr_t at) {
      Affine a;
      std::memcpy(a.r, reinterpret_cast<const void*>(at), sizeof(a.r));
      std::memcpy(&a.t, reinterpret_cast<const void*>(at + 0x24), sizeof(a.t));
      a.s = *reinterpret_cast<const float*>(at + 0x30);
      return a;
    }

    VrVector3 turn(const Affine& a, const VrVector3& p) {
      return {
        a.r[0] * p.x + a.r[1] * p.y + a.r[2] * p.z,
        a.r[3] * p.x + a.r[4] * p.y + a.r[5] * p.z,
        a.r[6] * p.x + a.r[7] * p.y + a.r[8] * p.z };
    }

    VrVector3 apply(const Affine& a, const VrVector3& p) {
      return {
        (a.r[0] * p.x + a.r[1] * p.y + a.r[2] * p.z) * a.s + a.t.x,
        (a.r[3] * p.x + a.r[4] * p.y + a.r[5] * p.z) * a.s + a.t.y,
        (a.r[6] * p.x + a.r[7] * p.y + a.r[8] * p.z) * a.s + a.t.z };
    }

    bool limbPoints(uint32_t id, uint32_t limb, uint32_t kind, std::vector<VrLimbGlow>& out) {
      if (!id)
        return false;

      ActorSkin* skin = nullptr;

      for (ActorSkin& s : g_skins)
        if (s.id == id)
          skin = &s;

      // Built again now and then (armour changed, a limb shot off)
      if (!skin || GetTickCount64() - skin->built > 10000) {
        if (!skin) {
          if (g_skins.size() > 8)
            g_skins.erase(g_skins.begin());

          g_skins.emplace_back();
          skin = &g_skins.back();
        }

        bool sane = skin->sane || skin->id != id;
        buildSkin(id, *skin);
        skin->sane = sane;
      }

      if (!skin->sane || skin->meshes.empty())
        return false;

      bool part = limb >= 20;
      size_t before = out.size();
      float u = VrGameUnitsPerMetre;
      VrVector3 centre = { };
      uint32_t counted = 0;

      // How many of the limb's vertices, to keep about MostPointsPerLimb of them
      uint32_t inLimb = 0;

      for (const SkinMesh& m : skin->meshes)
        for (const SkinVertex& v : m.vertices)
          inLimb += part ? v.part == limb : v.limb == limb;

      if (!inLimb)
        return false;

      uint32_t step = std::max<uint32_t>(1, inLimb / MostPointsPerLimb), seen = 0;

      for (const SkinMesh& m : skin->meshes) {
        if (!VrGameMemory::readable(m.geometry, GeometrySkin + 4)
         || (*reinterpret_cast<const uint32_t*>(m.geometry + VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled))
          continue;

        uintptr_t data = *reinterpret_cast<const uintptr_t*>(m.geometry + GeometryData);
        uintptr_t inst = *reinterpret_cast<const uintptr_t*>(m.geometry + GeometrySkin);

        if (!data || !inst || !VrGameMemory::readable(data, DataVertices + 4) || !VrGameMemory::readable(inst, SkinInstanceBones + 4))
          continue;

        uintptr_t vertices = *reinterpret_cast<const uintptr_t*>(data + DataVertices);
        uint16_t  count    = *reinterpret_cast<const uint16_t*>(data + DataVertexCount);
        uintptr_t skinData = *reinterpret_cast<const uintptr_t*>(inst + SkinInstanceData);
        uintptr_t bones    = *reinterpret_cast<const uintptr_t*>(inst + SkinInstanceBones);

        if (!vertices || !skinData || !bones || !VrGameMemory::readable(skinData, SkinDataBoneCount + 4))
          continue;

        // 02/11 (user, a print: "inside the NPC, not around him"): each point pushed into the body along its normal
        // by its size, its disc's edge on the skin
        uintptr_t normals = *reinterpret_cast<const uintptr_t*>(data + DataNormals);

        if (normals && VrGameMemory::readable(normals, count * 12u)) {
          VrVector3 n0;
          std::memcpy(&n0, reinterpret_cast<const void*>(normals), sizeof(n0));
          float l0 = vrLength(n0);

          if (!(l0 > 0.9f && l0 < 1.1f))
            normals = 0;
        } else {
          normals = 0;
        }

        uint32_t  boneCount = *reinterpret_cast<const uint32_t*>(skinData + SkinDataBoneCount);
        uintptr_t boneData  = *reinterpret_cast<const uintptr_t*>(skinData + SkinDataBones);

        if (!boneCount || boneCount > 255 || !boneData || !VrGameMemory::readable(boneData, boneCount * BoneDataSize)
         || !VrGameMemory::readable(bones, boneCount * 4) || !VrGameMemory::readable(vertices, count * 12u))
          continue;

        // Each bone's skin to world, once
        std::vector<std::pair<Affine, Affine>> toWorld(boneCount);
        std::vector<uint8_t> ready(boneCount, 0);

        auto bone = [&] (uint32_t b) -> const std::pair<Affine, Affine>* {
          if (!ready[b]) {
            uintptr_t node = *reinterpret_cast<const uintptr_t*>(bones + b * 4);

            if (!node || !VrGameMemory::readable(node + VrGame::ObjectWorldRotation, VrGame::ObjectWorldTransformSize)) {
              ready[b] = 2;
              return nullptr;
            }

            toWorld[b] = { readAffine(boneData + b * BoneDataSize), readAffine(node + VrGame::ObjectWorldRotation) };
            ready[b] = 1;
          }

          return ready[b] == 1 ? &toWorld[b] : nullptr;
        };

        for (const SkinVertex& v : m.vertices) {
          if ((part ? v.part != limb : v.limb != limb) || v.index >= count)
            continue;

          if ((seen++ % step) != 0)
            continue;

          VrVector3 p;
          std::memcpy(&p, reinterpret_cast<const void*>(vertices + v.index * 12u), sizeof(p));
          VrVector3 at = { }, normal = { };
          VrVector3 n = { };

          if (normals)
            std::memcpy(&n, reinterpret_cast<const void*>(normals + v.index * 12u), sizeof(n));

          float total = 0.0f;

          for (uint32_t q = 0; q < 4; q++) {
            if (!(v.weights[q] > 0.0f))
              continue;

            const std::pair<Affine, Affine>* b = bone(v.bones[q]);

            if (!b)
              continue;

            at = at + apply(b->second, apply(b->first, p)) * v.weights[q];
            normal = normal + turn(b->second, turn(b->first, n)) * v.weights[q];
            total += v.weights[q];
          }

          if (!(total > 0.5f))
            continue;

          at = at * (1.0f / total);
          float nl = vrLength(normal);

          if (nl > 0.1f)
            at = at - normal * (PointRadius * u / nl);

          out.push_back({ at, at, -PointRadius * u, kind });
          centre = centre + at;
          counted++;
        }
      }

      if (!counted)
        return false;

      // Checked once: the points about their limb's bone (else the layout is not the expected one: capsules then)
      centre = centre * (1.0f / float(counted));
      VrVector3 pelvis;
      static uint32_t logs = 0;

      if (boneAt(id, "Bip01 Pelvis", pelvis)) {
        float off = vrLength(centre - pelvis) / u;

        if (logs++ < 10)
          Logger::info(str::format("VR: Bullet time: limb ", limb, " drawn from its skin, ", counted, " points, their centre ",
            off, " m from the pelvis"));

        if (off > 2.5f) {
          // 22/11 (the log: this line alone, nothing to tell whose): who, which limb, how far, of how many meshes
          static uint32_t farLogs = 0;

          if (farLogs++ < 10)
            Logger::warn(str::format("VR: Bullet time: the skin's points far from the body, the limbs drawn by capsules (form ", std::hex, id,
              std::dec, ", limb ", limb, ": ", counted, " points, their centre ", off, " m from the pelvis; ", skin->meshes.size(),
              " skinned meshes)"));
          skin->sane = false;
          out.resize(before);
          return false;
        }
      }

      return true;
    }

  }

}
