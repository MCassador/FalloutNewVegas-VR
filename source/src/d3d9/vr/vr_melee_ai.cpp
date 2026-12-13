// 07/12 (npcfrente0712): the NPCs' melee AI against the player measured; see vr_melee_ai.h for the game's side (decomp addresses).
// Code new to FNVVR (GPL-3, as the rest); nothing copied from another mod.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_melee_ai.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_space.h"
#include "vr_math.h"

namespace dxvk {

  namespace {

    using SelectDodgeFn   = uint32_t  (__cdecl*)(void* style, uint32_t dodgerAttacking, uint32_t targetAttacking, float distance,
                                                 float reach, uint32_t favorLeftRight, uint32_t targetRanged, uint32_t restrictions);
    using ThisCallFn      = uintptr_t (__fastcall*)(uintptr_t self, void* unused);
    using IsActorFn       = bool      (__fastcall*)(uintptr_t self, void* unused);

    // The game (FalloutNV.exe 1.4.0.525; decomp and the bytes read in FalloutNV.mem)
    constexpr uintptr_t SelectDodgeDirection = 0x00644A70;   // CombatFormulas::SelectDodgeDirection (__cdecl, 8 arguments, add esp 0x20)
    constexpr uintptr_t SelectDodgeCallSite  = 0x009CD77B;   // its call in CombatProcedureAttackMelee::ManeuverDecision (0x009CD5E0)
    constexpr uintptr_t GetCombatController  = 0x008A02D0;   // Actor::GetCombatController (__thiscall; 0 out of combat)
    constexpr uintptr_t GetAnimAction        = 0x008A7570;   // Actor::GetAnimAction (__thiscall; 2-6 attacking, 7 blocking)
    constexpr uintptr_t GetMovementFlags     = 0x008846E0;   // Actor::GetMovementFlags (__thiscall; 1 fwd 2 back 4 left 8 right)
    constexpr uintptr_t MeleeProcVtable      = 0x01090C04;   // CombatProcedureAttackMelee (its constructor 0x009CC0C0)
    constexpr uintptr_t CtrlActionProc       = 0x84;         // CombatController: the action procedure
    constexpr uintptr_t CtrlMoveProc         = 0x88;         //   the movement procedure
    constexpr uintptr_t CtrlAttacker         = 0xBC;         //   0x0097AE90
    constexpr uintptr_t CtrlTarget           = 0xC0;         //   0x004030B0
    constexpr uintptr_t CtrlStyle            = 0xF4;         //   0x00980070, TESCombatStyle*
    constexpr uintptr_t ProcMoveState        = 0x10;         // CombatProcedureAttackMelee::SetMode 0x009CF660
    constexpr uintptr_t ProcAttackState      = 0x14;         //   SetCombatState 0x009CF6D0
    constexpr uintptr_t ProcSpecial          = 0x50;         //   ManeuverDecision's "special" (favour left / right)
    constexpr uintptr_t ProcReach            = 0x58;         //   GetCurrentAttackReach 0x009CE560 (cached)
    constexpr uintptr_t ProcDistance         = 0x5C;         //   GetDistanceBetweenFacingActors' (0x009A64D0) cache, 0x009CFD20
    constexpr uintptr_t StyleDodgeChance     = 0x58;         // TESCombatStyle 0x00644A30 (int8)
    constexpr uintptr_t StyleDodgeLeftRight  = 0x59;         //   'Dodge L/R chance' (uint8, SelectDodgeDirection)
    constexpr uintptr_t StyleDodgeAttackMult = 0xC4;         //   0x00644A50: under attack
    constexpr uintptr_t StyleDodgeIdleMult   = 0xC8;         //   0x009A1260: not under attack
    constexpr uintptr_t StyleLeftRightMin    = 0x5C;         //   dodge L/R timer (0x00639B20; max +0x60)
    constexpr uintptr_t StyleBackMin         = 0x6C;         //   dodge back timer (0x009A7C40; max +0x70, 0x0051B860)
    constexpr uint32_t  MaxActors            = 4096;
    // 07/12 b (npcfrente0712b): CombatProcedureAttackMelee::ManeuverDecision (0x009CD5E0, __thiscall, no argument) is called at these
    // two places only (HandleEngage's 'else', HandleIdle while the target attacks; the whole exe scanned): the procedure it runs for
    // is kept while it runs, so the dodge choice inside knows whom the NPC fights (only against the player is anything changed)
    constexpr uintptr_t ManeuverDecision     = 0x009CD5E0;
    constexpr uintptr_t ManeuverCallEngage   = 0x009CD5CB;
    constexpr uintptr_t ManeuverCallIdle     = 0x009CDEEE;
    constexpr uintptr_t GameTimeMultiplier   = 0x011AC3A0;   // the game's time multiplier (bullet time, the hit stop)

    const char* const MoveNames[]   = { "ENGAGE", "IDLE", "DODGE", "CLOSE", "ADVANCE" };
    const char* const AttackNames[] = { "ATTACK", "BLOCK", "HOLD", "DONE" };

    VrMeleeAiConfig    g_config;
    std::atomic<bool>  g_faceOn   { false };
    bool               g_hooked   = false;
    bool               g_tried    = false;
    SelectDodgeFn      g_original = nullptr;
    bool               g_maneuverHooked = false;
    thread_local uintptr_t g_maneuverProc = 0;   // the CombatProcedureAttackMelee whose ManeuverDecision runs now

    // The dodges chosen (from the game's AI, the main thread with bUseThreadedAI 0; a mutex all the same)
    struct DodgeCounts {
      uint32_t way[5]      = { };   // none, forward, back, left, right
      uint32_t suppressed  = 0;     // left / right taken out (d3d9.vrMeleeAiFaceOn, against the player)
      uint32_t tooClose    = 0;     // back chosen because he was nearer than half his reach (SelectDodgeDirection's rule)
      uint32_t closeTaken  = 0;     //   of them taken out (d3d9.vrMeleeAiFaceOn, against the player)
      uint32_t vsPlayer    = 0;     // choices of NPCs fighting the player
      uint32_t targetAtk   = 0;     // with the target (the player or not) attacking (anim action 2)
      float    distSum     = 0.0f;
      float    reachSum    = 0.0f;
      uint32_t count       = 0;
    };

    std::mutex   g_mutex;
    DodgeCounts  g_dodges;
    uint32_t     g_lines = 0;
    std::chrono::steady_clock::time_point g_lineAt = { };
    float        g_lineTokens = 4.0f;

    template<typename T>
    T rd(uintptr_t base, uintptr_t offset) {
      return *reinterpret_cast<const T*>(base + offset);
    }

    bool readable(uintptr_t address, size_t size) {
      return address && VrGameMemory::readable(address, size);
    }

    uintptr_t player() {
      return readable(VrGame::Player, 4) ? rd<uintptr_t>(VrGame::Player, 0) : 0;
    }

    uint32_t formId(uintptr_t form) {
      return readable(form + VrGame::FormId, 4) ? rd<uint32_t>(form, VrGame::FormId) : 0;
    }

    // At most 4 lines a second and g_config.maxLines a session (the summaries apart)
    bool lineAllowed() {
      auto now = std::chrono::steady_clock::now();
      g_lineTokens = std::min(4.0f, g_lineTokens + 4.0f * std::chrono::duration<float>(now - g_lineAt).count());
      g_lineAt = now;

      if (g_lines >= g_config.maxLines || g_lineTokens < 1.0f)
        return false;

      g_lineTokens -= 1.0f;
      g_lines++;
      return true;
    }

    uint32_t wayIndex(uint32_t way) {
      return way == 1 ? 1 : way == 2 ? 2 : way == 4 ? 3 : way == 8 ? 4 : 0;
    }

    const char* wayName(uint32_t flags) {
      return flags & 4 ? "LEFT" : flags & 8 ? "RIGHT" : flags & 1 ? "FORWARD" : flags & 2 ? "BACK" : "none";
    }

    // Whom the NPC of this melee procedure fights is the player (procedure +4 = its CombatController, +0xC0 the target)
    bool procAgainstPlayer(uintptr_t proc) {
      uintptr_t self = player();

      if (!self || !readable(proc + 4, 4))
        return false;

      uintptr_t ctrl = rd<uintptr_t>(proc, 4);
      return readable(ctrl + CtrlTarget, 4) && rd<uintptr_t>(ctrl, CtrlTarget) == self;
    }

    void __fastcall maneuverHook(uintptr_t proc, void* unused) {
      uintptr_t was = g_maneuverProc;
      g_maneuverProc = proc;
      reinterpret_cast<void (__fastcall*)(uintptr_t, void*)>(ManeuverDecision)(proc, unused);
      g_maneuverProc = was;
    }

    // 07/12 b (npcfrente0712b; the log 2320-lento, decomp): SelectDodgeDirection answers BACK whenever the distance is under half the
    // reach ('fTargetDistance < fWeaponReach * 0.5'), the very place the NPC walks to (ComputeFaceTargetDistance = reach * 0.5 +
    // extents); the player stepping in to punch keeps him there: all 10 BACKs of that log at -20 to 50 cm (reach 91), and a BACK dodge
    // (HandleDodge 0x009CDB00) is only ended by the style's back timer or a wall: he went 46 -> 192 cm, came back, and again. Left /
    // right: the style's 50 %, sideways the whole timer. Against the player with d3d9.vrMeleeAiFaceOn: no left / right, and no BACK made
    // by 'too close'; the NPC stays and the game's next roll (or MeleeDecision) has him attack. NPC against NPC untouched
    uint32_t __cdecl selectDodgeHook(void* style, uint32_t dodgerAttacking, uint32_t targetAttacking, float distance, float reach,
                                     uint32_t favorLeftRight, uint32_t targetRanged, uint32_t restrictions) {
      uint32_t way = g_original(style, dodgerAttacking, targetAttacking, distance, reach, favorLeftRight, targetRanged, restrictions) & 0xFFFF;
      bool vsPlayer = g_maneuverProc && procAgainstPlayer(g_maneuverProc);
      bool sideways = (way & 0xF) == 4 || (way & 0xF) == 8;
      bool tooClose = (way & 0xF) == 2 && distance < reach * 0.5f;
      bool faceOn = vsPlayer && g_faceOn.load();
      bool taken = faceOn && (sideways || tooClose);

      {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_dodges.way[wayIndex(way & 0xF)]++;
        g_dodges.suppressed += faceOn && sideways ? 1 : 0;
        g_dodges.tooClose   += tooClose ? 1 : 0;
        g_dodges.closeTaken += faceOn && tooClose ? 1 : 0;
        g_dodges.vsPlayer   += vsPlayer ? 1 : 0;
        g_dodges.targetAtk  += (targetAttacking & 0xFF) ? 1 : 0;
        g_dodges.distSum    += distance;
        g_dodges.reachSum   += reach;
        g_dodges.count++;

        if (g_config.diag && lineAllowed()) {
          uint8_t chance = 0, leftRight = 0;
          float lr[2] = { }, back[2] = { };
          uintptr_t st = reinterpret_cast<uintptr_t>(style);

          if (readable(st, 0xCC)) {
            chance    = rd<uint8_t>(st, StyleDodgeChance);
            leftRight = rd<uint8_t>(st, StyleDodgeLeftRight);
            lr[0] = rd<float>(st, StyleLeftRightMin);  lr[1] = rd<float>(st, StyleLeftRightMin + 4);
            back[0] = rd<float>(st, StyleBackMin);     back[1] = rd<float>(st, StyleBackMin + 4);
          }

          Logger::info(str::format("VR: Melee AI dodge: a melee NPC ", vsPlayer ? "fighting US" : g_maneuverProc ? "fighting another" : "(whom: unknown)",
            " chose ", wayName(way), tooClose ? " (too close: under half his reach)" : "",
            taken ? " -> TAKEN OUT (d3d9.vrMeleeAiFaceOn: no dodge, he stays)" : "",
            "; his target attacking ", (targetAttacking & 0xFF) ? 1 : 0, ", he attacking ", (dodgerAttacking & 0xFF) ? 1 : 0,
            ", distance ", int(distance / VrGameUnitsPerMetre * 100.0f), " cm, reach ", int(reach / VrGameUnitsPerMetre * 100.0f),
            " cm, favour L/R ", (favorLeftRight & 0xFF) ? 1 : 0, ", target ranged ", (targetRanged & 0xFF) ? 1 : 0,
            ", restrictions ", restrictions & 0xF, "; his combat style ", std::hex, formId(reinterpret_cast<uintptr_t>(style)), std::dec,
            ": dodge chance ", int(int8_t(chance)), " %, L/R chance ", int(leftRight), " %, L/R timer ", lr[0], "-", lr[1], " s, back timer ",
            back[0], "-", back[1], " s (game time)"));
        }
      }

      return taken ? 0u : way;
    }

    // One NPC followed while he fights the player in melee
    struct Track {
      uintptr_t actor      = 0;
      uint32_t  id         = 0;
      int32_t   move       = -1;
      int32_t   attack     = -1;
      uint32_t  samples    = 0;
      uint32_t  inMove[5]  = { };
      uint32_t  sideways   = 0;     // samples whose movement flags go left / right
      uint32_t  sideNoDodge = 0;    //   of them, not in DODGE (pathing, our stagger's walk, ...)
      uint32_t  dodges[5]  = { };   // DODGE entries by way
      uint32_t  attacks    = 0;     // attack state turned ATTACK
      uint32_t  blocks     = 0;
      uint32_t  weAttack   = 0;     // samples with the player's anim action 2-6
      uint32_t  weBlock    = 0;     //   7
      uint32_t  lastWay    = 0;     // the DODGE's way at the last look
      uint32_t  down       = 0;     // samples knocked down / getting up (left out of the rest: his state is stale then)
      uint32_t  slow       = 0;     // samples with the game's time under 0.9 (bullet time, the hit stop)
      float     distSum    = 0.0f;  // m, ref to ref
      float     faceSum    = 0.0f;  // degrees his heading off the way to us
      float     aroundSum  = 0.0f;  // degrees he is off where we face
      float     camSum     = 0.0f;  // cm the game's camera from our ref, across
      std::chrono::steady_clock::time_point seen = { };
      std::chrono::steady_clock::time_point since = { };
    };

    std::vector<Track> g_tracks;
    std::chrono::steady_clock::time_point g_nextLook = { };
    DodgeCounts g_dodgesAtSummary;

    float degreesOff(float a, float b) {
      return std::fabs(std::remainder(a - b, 6.2831853f)) * 57.29578f;
    }

    // The game's camera, across from the player's ref (cm): where the eyes were last frame against where the AI places us
    float cameraAcross(uintptr_t self) {
      using GetWorldCameraFn = uintptr_t (__cdecl*)();
      uintptr_t camera = reinterpret_cast<GetWorldCameraFn>(VrGame::GetWorldCamera)();

      if (!readable(camera + VrGame::CameraWorldTranslation, 12) || !readable(self + VrGame::RefLocation, 12))
        return -1.0f;

      VrVector3 eye = rd<VrVector3>(camera, VrGame::CameraWorldTranslation);
      VrVector3 me  = rd<VrVector3>(self, VrGame::RefLocation);
      return std::sqrt((eye.x - me.x) * (eye.x - me.x) + (eye.y - me.y) * (eye.y - me.y)) / VrGameUnitsPerMetre * 100.0f;
    }

    void summary(Track& t, float seconds) {
      if (!t.samples)
        return;

      float n = float(std::max(t.samples, 1u));
      DodgeCounts all;

      {
        std::lock_guard<std::mutex> lock(g_mutex);
        all = g_dodges;
      }

      const DodgeCounts& was = g_dodgesAtSummary;
      Logger::info(str::format("VR: Melee AI over ", int(seconds + 0.5f), " s: ", std::hex, t.id, std::dec, " in melee with us [NPCs lutam de frente ",
        g_faceOn.load() ? "ON" : "off", "], ", t.samples, " looks on his feet (", t.down, " more knocked down / getting up, left out; ",
        int(100.0f * t.slow / n), "% in slow motion): engage ", int(100.0f * t.inMove[0] / n), "% idle ", int(100.0f * t.inMove[1] / n), "% DODGE ", int(100.0f * t.inMove[2] / n),
        "% close ", int(100.0f * t.inMove[3] / n), "% advance ", int(100.0f * t.inMove[4] / n), "%; dodges begun: left ", t.dodges[3],
        " right ", t.dodges[4], " forward ", t.dodges[1], " back ", t.dodges[2], "; going sideways ", int(100.0f * t.sideways / n),
        "% of the looks (", int(100.0f * t.sideNoDodge / n), "% outside a dodge); attacks begun ", t.attacks, ", blocks ", t.blocks,
        "; mean ", int(100.0f * t.distSum / n), " cm from us, facing us ", int(t.faceSum / n), " deg off, ", int(t.aroundSum / n),
        " deg off where we face; the camera ", int(t.camSum / n), " cm across from our body; we attacking ", int(100.0f * t.weAttack / n),
        "% blocking ", int(100.0f * t.weBlock / n), "% (the game's anim action); all melee NPCs' dodge choices since the last summary: none ",
        all.way[0] - was.way[0], " fwd ", all.way[1] - was.way[1], " back ", all.way[2] - was.way[2], " left ", all.way[3] - was.way[3],
        " right ", all.way[4] - was.way[4], " (", all.vsPlayer - was.vsPlayer, " against us), back for being under half the reach ",
        all.tooClose - was.tooClose, ", taken out: left / right ", all.suppressed - was.suppressed, ", too-close back ", all.closeTaken - was.closeTaken,
        ", with the target attacking ", all.targetAtk - was.targetAtk, " (d3d9.vrMeleeAiDiag)"));

      Track fresh;
      fresh.actor = t.actor;
      fresh.id    = t.id;
      fresh.move  = t.move;
      fresh.attack = t.attack;
      fresh.seen  = t.seen;
      fresh.since = std::chrono::steady_clock::now();
      t = fresh;
    }

    void look(uintptr_t self) {
      if (!readable(VrGame::ProcessActors, sizeof(uintptr_t)) || !readable(VrGame::ProcessHighEnd, sizeof(uint32_t)))
        return;

      auto actors = rd<const uintptr_t*>(VrGame::ProcessActors, 0);
      uint32_t end = rd<uint32_t>(VrGame::ProcessHighEnd, 0);

      if (!actors || end > MaxActors || !readable(reinterpret_cast<uintptr_t>(actors), end * sizeof(uintptr_t))
       || !readable(self + VrGame::RefLocation, 12))
        return;

      auto now = std::chrono::steady_clock::now();
      VrVector3 me = rd<VrVector3>(self, VrGame::RefLocation);
      float myHeading = rd<float>(self, VrGame::RefHeading);
      int32_t myAction = int32_t(reinterpret_cast<ThisCallFn>(GetAnimAction)(self, nullptr));
      bool weAttack = myAction >= 2 && myAction <= 6;
      bool weBlock  = myAction == 7;
      float camera = -1.0f;
      bool slowMotion = readable(GameTimeMultiplier, 4) && rd<float>(GameTimeMultiplier, 0) < 0.9f;

      for (uint32_t i = 0; i < end; i++) {
        uintptr_t actor = actors[i];

        if (!actor || actor == self || !readable(actor, 0x200) || !readable(rd<uintptr_t>(actor, 0) + 0x104, 4))
          continue;

        if (!reinterpret_cast<IsActorFn>(rd<uintptr_t>(rd<uintptr_t>(actor, 0), VrGame::RefIsActorSlot))(actor, nullptr))
          continue;

        VrVector3 him = rd<VrVector3>(actor, VrGame::RefLocation);
        float dx = me.x - him.x, dy = me.y - him.y;
        float apart = std::sqrt(dx * dx + dy * dy) / VrGameUnitsPerMetre;

        if (apart > 8.0f || !readable(actor + VrGame::ActorProcess, 4) || !rd<uintptr_t>(actor, VrGame::ActorProcess))
          continue;

        uintptr_t ctrl = reinterpret_cast<ThisCallFn>(GetCombatController)(actor, nullptr);

        if (!readable(ctrl, CtrlStyle + 4) || rd<uintptr_t>(ctrl, CtrlAttacker) != actor || rd<uintptr_t>(ctrl, CtrlTarget) != self)
          continue;

        uintptr_t proc = rd<uintptr_t>(ctrl, CtrlActionProc);

        if (!readable(proc, ProcDistance + 4) || rd<uintptr_t>(proc, 0) != MeleeProcVtable)
          continue;

        int32_t move   = rd<int32_t>(proc, ProcMoveState);
        int32_t attack = rd<int32_t>(proc, ProcAttackState);
        uint32_t flags = uint32_t(reinterpret_cast<ThisCallFn>(GetMovementFlags)(actor, nullptr)) & 0xFFFF;
        float heading = rd<float>(actor, VrGame::RefHeading);
        float faceOff = degreesOff(std::atan2(dx, dy), heading);
        float around  = degreesOff(std::atan2(-dx, -dy), myHeading);

        if (camera < 0.0f)
          camera = cameraAcross(self);

        Track* t = nullptr;

        for (Track& k : g_tracks)
          if (k.actor == actor)
            t = &k;

        if (!t) {
          if (g_tracks.size() >= 8)
            continue;

          g_tracks.push_back(Track());
          t = &g_tracks.back();
          t->actor = actor;
          t->id    = formId(actor);
          t->since = now;
        }

        t->seen = now;

        // Knocked down or getting up (the process's GetKnockedState, table +0x40C, as vr_npc_touch.cpp's knockStage): his melee
        // procedure is not run then and its state is stale (the 2320 log: 'DODGE RIGHT 100%' 5 m away = one thrown by a finisher)
        {
          uintptr_t process = rd<uintptr_t>(actor, VrGame::ActorProcess);
          uintptr_t table = readable(process, 4) ? rd<uintptr_t>(process, 0) : 0;
          uintptr_t fn = readable(table + 0x40C, 4) ? rd<uintptr_t>(table, 0x40C) : 0;

          if (fn && VrGameMemory::readable(fn, 4)
           && (reinterpret_cast<uint32_t (__fastcall*)(uintptr_t, void*)>(fn)(process, nullptr) & 0xFF) != 0) {
            t->down++;
            t->move = -1;
            continue;
          }
        }

        t->samples++;
        t->slow += slowMotion ? 1 : 0;

        if (move >= 0 && move <= 4)
          t->inMove[move]++;

        bool side = (flags & 0xC) != 0;
        t->sideways    += side ? 1 : 0;
        t->sideNoDodge += side && move != 2 ? 1 : 0;
        t->weAttack    += weAttack ? 1 : 0;
        t->weBlock     += weBlock ? 1 : 0;
        t->distSum     += apart;
        t->faceSum     += faceOff;
        t->aroundSum   += around;
        t->camSum      += std::max(camera, 0.0f);

        if (move == 2 && (t->move != 2 || (flags & 0xF) != t->lastWay))
          t->dodges[wayIndex(flags & 0xF)]++;

        t->lastWay = move == 2 ? (flags & 0xF) : 0;

        if (attack == 0 && t->attack != 0)
          t->attacks++;

        if (attack == 1 && t->attack != 1)
          t->blocks++;

        if ((move != t->move || attack != t->attack) && g_config.diag) {
          std::lock_guard<std::mutex> lock(g_mutex);

          if (lineAllowed()) {
            uintptr_t style = rd<uintptr_t>(ctrl, CtrlStyle);
            uintptr_t moveProc = rd<uintptr_t>(ctrl, CtrlMoveProc);
            float reach = rd<float>(proc, ProcReach), dist = rd<float>(proc, ProcDistance);

            Logger::info(str::format("VR: Melee AI state: ", std::hex, t->id, std::dec, " ",
              t->move >= 0 && t->move <= 4 ? MoveNames[t->move] : "-", " -> ", move >= 0 && move <= 4 ? MoveNames[move] : "?",
              move == 2 ? std::string(" ") + wayName(flags) : std::string(), " (attack ", attack >= 0 && attack <= 3 ? AttackNames[attack] : "?",
              "); his movement flags ", std::hex, flags, std::dec, ", ", int(apart * 100.0f), " cm from us (the game's melee distance ",
              dist >= 0.0f ? int(dist / VrGameUnitsPerMetre * 100.0f) : -1, " cm, reach ", reach >= 0.0f ? int(reach / VrGameUnitsPerMetre * 100.0f) : -1,
              " cm), facing us ", int(faceOff), " deg off, ", int(around), " deg off where we face, special ", int(rd<uint8_t>(proc, ProcSpecial)),
              "; the camera ", int(camera), " cm across from our body; our anim action ", myAction, "; his style ", std::hex, formId(style), std::dec,
              " (dodge ", readable(style, 0xCC) ? int(rd<int8_t>(style, StyleDodgeChance)) : -1, " %, L/R ",
              readable(style, 0xCC) ? int(rd<uint8_t>(style, StyleDodgeLeftRight)) : -1, " %, x", readable(style, 0xCC) ? rd<float>(style, StyleDodgeAttackMult) : 0.0f,
              " under attack, x", readable(style, 0xCC) ? rd<float>(style, StyleDodgeIdleMult) : 0.0f, " not), movement procedure vtable ", std::hex,
              readable(moveProc, 4) ? rd<uintptr_t>(moveProc, 0) : 0, std::dec));
          }
        }

        t->move   = move;
        t->attack = attack;
      }
    }

  }


  void vrMeleeAiConfigure(const VrMeleeAiConfig& config) {
    g_config = config;
    g_config.everyS   = std::clamp(g_config.everyS, 0.05f, 5.0f);
    g_config.summaryS = std::clamp(g_config.summaryS, 2.0f, 120.0f);
    g_faceOn = config.faceOn;

    if (!g_tried) {
      g_tried = true;
      g_original = reinterpret_cast<SelectDodgeFn>(SelectDodgeDirection);
      g_hooked = VrGameMemory::redirectCall(SelectDodgeCallSite, SelectDodgeDirection, reinterpret_cast<const void*>(&selectDodgeHook));
      bool engage = VrGameMemory::redirectCall(ManeuverCallEngage, ManeuverDecision, reinterpret_cast<const void*>(&maneuverHook));
      bool idle   = VrGameMemory::redirectCall(ManeuverCallIdle, ManeuverDecision, reinterpret_cast<const void*>(&maneuverHook));
      g_maneuverHooked = engage && idle;

      if (!g_maneuverHooked)
        Logger::warn(str::format("VR: Melee AI: ManeuverDecision's calls: engage ", engage ? "hooked" : "NOT found", ", idle ", idle ? "hooked" : "NOT found",
          ": whom a dodging NPC fights is unknown where not found, NPCs lutam de frente does nothing there"));
    }

    Logger::info(str::format("VR: Melee AI: ", g_hooked ? "the melee NPCs' dodge choice (the call at 0x9cd77b) followed" : "the dodge call NOT found (0x9cd77b)",
      "; NPCs lutam de frente ", g_faceOn.load() ? "ON (a melee NPC fighting US: no dodge left / right, no BACK for being under half his reach; NPC against NPC untouched)"
      : "off (the game's dodges)", g_maneuverHooked ? "" : " [ManeuverDecision's calls NOT all hooked]",
      " (d3d9.vrMeleeAiFaceOn); measured ", g_config.diag ? "ON" : "off", " (d3d9.vrMeleeAiDiag: every ", g_config.everyS, " s, a summary every ",
      g_config.summaryS, " s, at most ", g_config.maxLines, " state lines)"));
  }


  bool vrMeleeAiFaceOn() {
    return g_faceOn.load();
  }


  void vrMeleeAiSetFaceOn(bool on, const char* source) {
    if (g_faceOn.exchange(on) != on)
      Logger::info(str::format("VR: Melee AI: NPCs lutam de frente ", on ? "ON" : "off", " (", source ? source : "?", ")",
        g_hooked ? "" : "; the dodge call was NOT found: no effect"));
  }


  void vrMeleeAiOnMainLoop() {
    if (!g_config.diag)
      return;

    auto now = std::chrono::steady_clock::now();

    if (now < g_nextLook)
      return;

    g_nextLook = now + std::chrono::microseconds(int64_t(g_config.everyS * 1e6f));
    uintptr_t self = player();

    if (!self)
      return;

    look(self);

    // A summary for each one followed for g_config.summaryS; the ones gone a while dropped (their last summary written)
    for (size_t i = 0; i < g_tracks.size(); ) {
      Track& t = g_tracks[i];
      float span = std::chrono::duration<float>(now - t.since).count();
      bool gone = std::chrono::duration<float>(now - t.seen).count() > 3.0f;

      if (span >= g_config.summaryS || (gone && t.samples)) {
        summary(t, span);

        std::lock_guard<std::mutex> lock(g_mutex);
        g_dodgesAtSummary = g_dodges;
      }

      if (gone) {
        g_tracks.erase(g_tracks.begin() + i);
        continue;
      }

      i++;
    }
  }

}
