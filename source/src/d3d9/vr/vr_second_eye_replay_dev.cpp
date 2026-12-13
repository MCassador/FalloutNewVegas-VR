#include "vr_second_eye_replay_dev.h"

#include "../d3d9_device.h"
#include "../d3d9_common_buffer.h"
#include "../d3d9_shader.h"
#include "../d3d9_vertex_declaration.h"

#include "vr_actor_mask.h"

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <unordered_set>

// 10/12 (replay1012, d3d9.vrSecondEyeReplay, default False): the device's side of the second-eye replay (see vr_second_eye_replay.h).
// As MODWVR's DXVK (StereoBeginPass 0x1003a030: the chunk flushed, the recording flag, kept chunks, a snapshot, everything bound again;
// StereoReplay 0x1003a790: the kept chunks run in one CS command, then the constant buffers, clip planes and all state bound again,
// 0x1003ab40 / 0x1003a4c0), with our own constants: each draw's constants of the recording written twice into our buffer, the left
// eye's and the right eye's (rewritten, vr_second_eye_replay.cpp); the bind picks the right eye's while the chunks run again.

namespace dxvk {

  bool     g_vrRepSuppress   = false;
  uint64_t g_vrRepSuppressed = 0;
  bool     g_vrRepCompare    = false;
  bool     g_vrRepEnabled    = false;

  namespace {

    using Clock = std::chrono::high_resolution_clock;

    constexpr VkDeviceSize ArenaSize  = 4ull << 20;
    constexpr VkDeviceSize ArenaAlign = 256u;
    // 10/12 (replay1012c): a draw of a shader without a rule sends the frame the old way. MODWVR draws it in the right eye with the left
    // eye's constants (0x100568e0: the game's constants mirrored into both copies at the top, an unplanned draw only counted, +0xbe20);
    // 4de06746e2f7 did the same and the user saw plants wrong in the right eye: the check showed that shader's constants differ between
    // the eyes (vs:(unnamed) up to 35). Only a check frame (drawn the old way anyway) keeps recording past it, for the check's data.
    constexpr uint32_t     UnknownToldMax = 40u;
    constexpr uint32_t     UnknownDumpMax = 4u;
    constexpr size_t       MaxSamples = 4000u;

    struct PendingCopy {
      uint8_t* l;
      uint8_t* r;
      size_t   size;
    };

    // The check (d3d9.vrSecondEyeReplayCheck): one draw of the left eye, its values and the right eye's foreseen ones
    struct Sample {
      const void*             vs = nullptr;
      const void*             ps = nullptr;
      const VrRepShaderRule*  vsRule = nullptr;
      const VrRepShaderRule*  psRule = nullptr;
      std::vector<float>      vsL, psL;
      std::vector<VrRepPatch> vsP, psP;
      // 10/12 (replay1012d): the draw's buffers too (pairs by shaders alone mixed draws of the same shader: skin_chain up to 322)
      const void*             vb = nullptr;
      uint32_t                vbOffset = 0;
      const void*             ib = nullptr;
    };

    struct Record {
      bool        active  = false;   // recording now
      bool        done    = false;   // recorded this frame (not yet replayed or dropped)
      uint64_t    frame   = ~0ull;
      uint32_t    refused = VrRepReasonCount;
      std::string refusedName;
      bool        sampling = false;

      std::vector<DxvkCsChunkRef> chunks;
      std::vector<PendingCopy>    pending;
      std::unordered_set<const D3D9CommonBuffer*> direct;
      std::vector<Sample>         samples;

      uint32_t draws   = 0;
      uint32_t patched = 0;
      uint32_t uploads = 0;
      uint32_t unplanned = 0;   // 10/12 (replay1012b): draws with the left eye's constants (a shader without a rule)
      VkDeviceSize arenaBytes = 0;

      IDirect3DSurface9* rt[caps::MaxSimultaneousRenderTargets] = { };
      IDirect3DSurface9* ds = nullptr;
      D3DVIEWPORT9       vp = { };

      void clear() {
        active = false;
        done = false;
        refused = VrRepReasonCount;
        refusedName.clear();
        sampling = false;
        chunks.clear();
        pending.clear();
        direct.clear();
        samples.clear();
        draws = patched = uploads = unplanned = 0;
        arenaBytes = 0;
      }
    };

    struct NameErr {
      uint64_t count = 0;
      double   maxErr = 0.0;
    };

    struct Window {
      Clock::time_point start = Clock::now();
      uint64_t frames = 0, replayed = 0, old = 0;
      uint64_t reasons[VrRepReasonCount] = { };
      uint64_t draws = 0, consts = 0, uploads = 0, unplanned = 0;
      double   rightReplayMs = 0.0, rightOldMs = 0.0;
      uint64_t rightReplayN = 0, rightOldN = 0;
      // 10/12 (replay1012d): per part (0 = before the depth resolve, 1 = after); a 0391-4de0-a840 'rec' summed both parts' times over the
      // frames whose part 1 was recorded too: with part 0 recorded and part 1 refused every frame, 252-550 ms
      double   leftRecMs[2] = { }, leftPlainMs[2] = { };
      uint64_t leftRecN[2] = { }, leftPlainN[2] = { };
      uint64_t suppressedAtStart = 0;
      VkDeviceSize arenaBytes = 0;
      std::string lastWhy;
    };

    struct CheckWindow {
      uint64_t frames = 0, draws = 0, paired = 0, unpaired = 0;
      uint64_t ruleRegs = 0, ruleBad = 0;
      double   ruleMaxErr = 0.0;
      std::string ruleWorst;
      std::map<std::string, NameErr> ruleBadNames;
      std::map<std::string, NameErr> unknown;   // not rewritten, yet different in the right eye
      // 10/12 (replay1012c): skinned draws, the whole chain (our SkinModelViewProj x the left eye's Bones against the game's right eye's
      // pair): the drawn place (NDC) of each bone's origin and axes, and the vertex-to-eye vector (EyePosition)
      uint64_t skinDraws = 0, skinBones = 0, skinBad = 0;
      // 10/12 (replay1012d): the palette's own test: right eye's Bones = left eye's with the translation moved by -(posR - posL), the
      // rotation the same (= a palette relative to the camera)
      uint64_t palCamRel = 0;
      double   palMaxDev = 0.0, palRotMaxDev = 0.0;
      // 10/12 (replay1012e): only points the eye sees (in front, 0 <= z <= w, |NDC| <= 1.2: a bone at the eye made NDC 85-718 in log
      // 0049), in pixels of the eye's width; our SkinModelViewProj against the ideal one (the game's right x T(-(posR - posL)): equal
      // = the rewrite exact, the rest is the palette); bones carried with the eye (right = left, the move not in the palette)
      uint64_t skinVisible = 0, skinVisBad = 0, skinEyeCarried = 0;
      double   skinVisMaxPx = 0.0, skinIdealMaxErr = 0.0;
      std::string skinWorst;
      double   skinMaxErr = 0.0, skinEyeMaxErr = 0.0;
    };

    struct State {
      bool on = false;
      bool check = false;
      bool sessionOff = false;
      D3D9DeviceEx* device = nullptr;

      // This frame's eyes (from the left eye's culling)
      uint64_t    eyesFrame = ~0ull;
      uint32_t    eyesWhy = VrRepReasonCount;
      VrRepEyes   eyes;
      VrRepCamera rightForeseen;

      Record  rec[2];
      Record* cur = nullptr;

      // Our constants' buffers. 10/12 (replay1012b): one per binding (stages and slot), as DXVK's own constant buffers: a new storage
      // (invalidateBuffer) moves every binding of the buffer to it, and only the binding being set is bound again there. With one buffer
      // for all bindings (0391b5c3a908) a full buffer mid-pass moved the other bindings (the pixel shaders' shared block, fixed function,
      // clip planes...) to the new storage at their old offsets, where newer draws' constants were: the left eye's colored artifacts.
      struct Arena {
        Rc<DxvkBuffer> buffer;
        uint8_t*       map = nullptr;
        VkDeviceSize   off = 0;
        uint64_t       gen = ~0ull;   // the recording it got its storage in
      };

      std::map<uint64_t, Arena> arenas;
      Arena*         arenaNow = nullptr;
      uint64_t       gen = 0;
      VkDeviceSize   lastDelta = 0;

      // 10/12 (replay1012b): the shaders without a rule (name and why -> draws), the session's
      std::map<std::string, uint64_t> unknown;
      uint32_t unknownTold = 0;
      bool     unknownTopTold = false;
      bool     namesTold = false;
      Clock::time_point unknownSince;
      uint32_t unknownDumps = 0;
      std::unordered_set<const VrRepShaderRule*> tableTold;
      std::unordered_set<std::string> unknownRegsTold;

      // 10/12 (replay1012c): the constants uploaded last while recording (a draw's own upload only when its right-eye values change)
      const VrRepShaderRule*  upVsRule = nullptr;
      const VrRepShaderRule*  upPsRule = nullptr;
      std::vector<VrRepPatch> upVsP, upPsP;

      // 10/12 (replay1012c): the recording's cost on the game's thread (per window)
      double   costDrawUs = 0.0, costCopyUs = 0.0;
      uint64_t costUploads = 0, costForced = 0, costDraws = 0;

      // The draw being recorded
      VrRepXform              xf;
      std::vector<VrRepPatch> vsP, psP;

      // The right eye
      bool     plan = false;
      uint64_t planFrame = ~0ull;
      bool     checkFrame = false;
      uint64_t checkFrameId = ~0ull;
      uint32_t checkPart = 0;
      size_t   checkIndex = 0;
      Clock::time_point lastCheck = Clock::now();
      double   rightMs = 0.0;
      bool     rightReplayed = false;

      uint64_t frameCounted = ~0ull;
      bool     frameReasonSet = false;

      Window      win;
      CheckWindow chk;
      bool        told = false;
    };

    State g_rep;

    // CS thread
    struct RestoreEntry {
      Rc<DxvkBuffer>             buffer;
      Rc<DxvkResourceAllocation> storage;
    };

    std::vector<RestoreEntry> s_restore;
    std::atomic<uint64_t>     s_csReplayUs = { 0u };
    std::atomic<uint64_t>     s_csReplays  = { 0u };

    std::string f2(double v) {
      char b[32];
      std::snprintf(b, sizeof(b), "%.2f", v);
      return b;
    }

    std::string g3(double v) {
      char b[32];
      std::snprintf(b, sizeof(b), "%.3g", v);
      return b;
    }

    void noteFrameReason(uint32_t reason, const std::string& why) {
      if (!g_rep.frameReasonSet) {
        g_rep.frameReasonSet = true;
        g_rep.win.reasons[reason]++;
        g_rep.win.old++;

        if (!why.empty())
          g_rep.win.lastWhy = std::string(vrRepReasonName(reason)) + ":" + why;
      }
    }

    bool sameCamera(const VrRepCamera& a, const VrRepCamera& b) {
      for (uint32_t i = 0; i < 9; i++) {
        if (std::abs(a.rot[i] - b.rot[i]) > 1e-5)
          return false;
      }

      for (uint32_t i = 0; i < 3; i++) {
        if (std::abs(a.pos[i] - b.pos[i]) > 1e-2 + 1e-6 * std::abs(a.pos[i]))
          return false;
      }

      for (uint32_t i = 0; i < 4; i++) {
        if (std::abs(a.fr[i] - b.fr[i]) > 1e-5)
          return false;
      }

      return true;
    }

    void logWindow() {
      auto& w = g_rep.win;
      double seconds = std::chrono::duration<double>(Clock::now() - w.start).count();

      if (seconds < 5.0)
        return;

      std::string reasons;

      for (uint32_t r = 0; r < VrRepReasonCount; r++) {
        if (w.reasons[r])
          reasons += str::format(" ", vrRepReasonName(r), "=", w.reasons[r]);
      }

      uint64_t csUs = s_csReplayUs.exchange(0u);
      uint64_t csN  = s_csReplays.exchange(0u);

      Logger::info(str::format("VR: Stats replay on=1 window_s=", f2(seconds), " frames=", w.frames, " replayed=", w.replayed,
        " old=", w.old, " draws_replayed=", w.draws, " consts_rewritten=", w.consts, " uploads_skipped=", w.uploads,
        " refused[", reasons.empty() ? std::string(" none") : reasons, " ]",
        " last_refusal=", w.lastWhy.empty() ? std::string("-") : w.lastWhy,
        " right_scene_ms old=", w.rightOldN ? f2(w.rightOldMs / double(w.rightOldN)) : std::string("-"),
        " replay=", w.rightReplayN ? f2(w.rightReplayMs / double(w.rightReplayN)) : std::string("-"),
        " left_scene_ms rec=", w.leftRecN[0] ? f2(w.leftRecMs[0] / double(w.leftRecN[0])) : std::string("-"),
        "+", w.leftRecN[1] ? f2(w.leftRecMs[1] / double(w.leftRecN[1])) : std::string("-"),
        " (", w.leftRecN[0], "/", w.leftRecN[1], " passes)",
        " plain=", w.leftPlainN[0] ? f2(w.leftPlainMs[0] / double(w.leftPlainN[0])) : std::string("-"),
        "+", w.leftPlainN[1] ? f2(w.leftPlainMs[1] / double(w.leftPlainN[1])) : std::string("-"),
        " (", w.leftPlainN[0], "/", w.leftPlainN[1], " passes)",
        " cs_replay_ms=", csN ? f2(double(csUs) / 1000.0 / double(csN)) : std::string("-"),
        " right_draws_left_out=", g_vrRepSuppressed - w.suppressedAtStart,
        " draws_left_consts=", w.unplanned,
        " rec_cost[ ondraw_ms=", w.frames ? f2(g_rep.costDrawUs / 1000.0 / double(w.frames)) : std::string("-"),
        " second_copy_ms=", w.frames ? f2(g_rep.costCopyUs / 1000.0 / double(w.frames)) : std::string("-"),
        " draws=", w.frames ? g_rep.costDraws / w.frames : 0u,
        " uploads=", w.frames ? g_rep.costUploads / w.frames : 0u,
        " forced=", w.frames ? g_rep.costForced / w.frames : 0u, " per frame ]",
        " arena_kb_frame=", w.replayed + w.old ? (w.arenaBytes >> 10) / std::max<uint64_t>(1u, w.frames) : 0u,
        g_rep.sessionOff ? " SESSION_OFF" : ""));

      auto& c = g_rep.chk;

      if (g_rep.check && c.frames) {
        std::string bad, unk;
        uint32_t n = 0;

        for (const auto& e : c.ruleBadNames) {
          if (n++ < 8)
            bad += str::format(" ", e.first, ":", e.second.count, "/", g3(e.second.maxErr));
        }

        n = 0;

        for (const auto& e : c.unknown) {
          if (n++ < 12)
            unk += str::format(" ", e.first, ":", e.second.count, "/", g3(e.second.maxErr));
        }

        Logger::info(str::format("VR: Stats replay_check frames=", c.frames, " draws_right=", c.draws, " paired=", c.paired,
          " unpaired=", c.unpaired, " rule_regs=", c.ruleRegs, " rule_bad=", c.ruleBad, " rule_max_err=", g3(c.ruleMaxErr),
          " worst=", c.ruleWorst.empty() ? std::string("-") : c.ruleWorst,
          " bad_by_name[", bad.empty() ? std::string(" none") : bad, " ]",
          " not_rewritten_but_differs[", unk.empty() ? std::string(" none") : unk, " ]",
          " skin_chain draws=", c.skinDraws, " bones=", c.skinBones, " bad=", c.skinBad, " max_ndc_err=", g3(c.skinMaxErr),
          " eye_vec_max_err=", g3(c.skinEyeMaxErr),
          " palette_camera_relative=", c.palCamRel, "/", c.skinBones, " max_dev=", g3(c.palMaxDev), " rot_max_dev=", g3(c.palRotMaxDev),
          " eye_carried_bones=", c.skinEyeCarried, " visible_points=", c.skinVisible, " visible_bad_over_1px=", c.skinVisBad,
          " visible_max_px=", g3(c.skinVisMaxPx), " skinmvp_vs_ideal_max_err=", g3(c.skinIdealMaxErr)));

        if (!c.skinWorst.empty())
          Logger::info(str::format("VR: Stats replay_check skin worst visible: ", c.skinWorst));

        c = CheckWindow();
      }

      // 10/12 (replay1012b): the game's shader names known (Data/Shaders/shaderpackage*.sdp), once
      if (!g_rep.namesTold && w.frames) {
        g_rep.namesTold = true;
        Logger::info(str::format("VR: Replay shader names: ", vrRepShaderNamesKnown(),
          " from the game's packages (Data/Shaders/shaderpackage*.sdp; 0 = not found, the shaders named by hash)"));
      }

      // 10/12 (replay1012b): the shaders without a rule, top 10 by draws, once a session (a minute after the first)
      if (!g_rep.unknownTopTold && !g_rep.unknown.empty()
       && std::chrono::duration<double>(Clock::now() - g_rep.unknownSince).count() >= 60.0) {
        g_rep.unknownTopTold = true;
        std::vector<std::pair<uint64_t, std::string>> top;

        for (const auto& e : g_rep.unknown)
          top.push_back({ e.second, e.first });

        std::sort(top.begin(), top.end(), [] (const auto& a, const auto& b) { return a.first > b.first; });
        std::string list;

        for (size_t i = 0; i < top.size() && i < 10u; i++)
          list += str::format(" [", top[i].second, " draws=", top[i].first, "]");

        Logger::info(str::format("VR: Replay unknown shaders top10 (of ", top.size(), "):", list));
      }

      w = Window();
      w.suppressedAtStart = g_vrRepSuppressed;
      g_rep.costDrawUs = g_rep.costCopyUs = 0.0;
      g_rep.costUploads = g_rep.costForced = g_rep.costDraws = 0;
    }

    // 10/12 (replay1012b): a draw of a shader without a rule
    bool noteUnknown(const VrRepShaderRule* rule) {
      std::string key = str::format(rule->pixel ? "ps " : "vs ", rule->id, " (", rule->why, ")");

      if (g_rep.unknown.empty())
        g_rep.unknownSince = Clock::now();

      if (g_rep.unknown[key]++ == 0 && g_rep.unknownTold < UnknownToldMax) {
        g_rep.unknownTold++;
        Logger::info(str::format("VR: Replay unknown shader #", g_rep.unknownTold, ": ", key,
          "; a frame that draws it goes the old way (10/12 replay1012c; a check frame records on)"));
        return true;
      }

      return false;
    }

    // 10/12 (replay1012c): a shader without a rule, its bytecode in the log (to work out a rule offline)
    void dumpShader(const char* stage, const VrRepShaderRule* rule, const uint32_t* code, size_t words, bool blendWeights, bool positionT) {
      if (g_rep.unknownDumps >= UnknownDumpMax || !code)
        return;

      g_rep.unknownDumps++;
      words = std::min<size_t>(words, 4096u);
      constexpr size_t PerLine = 64;
      size_t lines = (words + PerLine - 1) / PerLine;

      Logger::info(str::format("VR: Replay unknown shader bytecode ", stage, " ", rule->id, ": ", words, " tokens, ", lines,
        " lines; this draw's vertex declaration: blend weights ", blendWeights ? "yes" : "no", ", POSITIONT ", positionT ? "yes" : "no",
        "; registers read up to c", int32_t(rule->readMax) - 1));

      for (size_t l = 0; l < lines; l++) {
        std::string hex;
        hex.reserve(PerLine * 9);

        for (size_t i = l * PerLine; i < words && i < (l + 1) * PerLine; i++) {
          char b[10];
          std::snprintf(b, sizeof(b), "%08x ", code[i]);
          hex += b;
        }

        Logger::info(str::format("VR: Replay unknown shader bytecode ", rule->id, " [", l + 1, "/", lines, "]: ", hex));
      }
    }

    bool samePatches(const std::vector<VrRepPatch>& a, const std::vector<VrRepPatch>& b) {
      if (a.size() != b.size())
        return false;

      for (size_t i = 0; i < a.size(); i++) {
        if (a[i].reg != b[i].reg || std::memcmp(a[i].v, b[i].v, sizeof(a[i].v)) != 0)
          return false;
      }

      return true;
    }

    // 10/12 (replay1012c): the check of a skinned draw as a chain. FNV's skinned shaders: world = Bones (4x3 rows) x vertex, clip =
    // SkinModelViewProj x world; the Bones differ between the eyes (the palette is relative to the camera), so the rewrite keeps the
    // left eye's Bones and moves the eye in SkinModelViewProj instead: register by register that differs from the game's right eye,
    // the drawn place must not
    void checkSkinChain(const VrRepShaderRule* rule, const std::vector<float>& left, const std::vector<VrRepPatch>& patches,
        const float* right, double widthPx) {
      const VrRepItem* clip = nullptr;
      const VrRepItem* bones = nullptr;
      const VrRepItem* eye = nullptr;

      for (const auto& it : rule->items) {
        if (!clip && it.kind == VrRepKind::Clip && it.main && it.name.compare(0, 4, "Skin") == 0)
          clip = &it;
        if (!eye && it.kind == VrRepKind::EyePoint)
          eye = &it;
      }

      for (const auto& it : rule->names) {
        if (it.name == "Bones")
          bones = &it;
      }

      uint32_t regs = uint32_t(left.size() / 4u);

      if (!clip || !bones || uint32_t(clip->reg) + 4u > regs)
        return;

      auto ours = [&] (uint32_t reg, uint32_t i) -> double {
        for (const auto& p : patches) {
          if (p.reg == reg)
            return double(p.v[i]);
        }
        return double(left[reg * 4u + i]);
      };
      auto game = [&] (uint32_t reg, uint32_t i) -> double {
        return double(right[reg * 4u + i]);
      };

      auto& c = g_rep.chk;
      c.skinDraws++;
      static const double verts[4][3] = { { 0, 0, 0 }, { 10, 0, 0 }, { 0, 10, 0 }, { 0, 0, 10 } };
      const double delta[3] = { g_rep.eyes.posR[0] - g_rep.eyes.posL[0], g_rep.eyes.posR[1] - g_rep.eyes.posL[1],
                                g_rep.eyes.posR[2] - g_rep.eyes.posL[2] };

      // (replay1012e) ours against the game's right eye's SkinModelViewProj moved by -(posR - posL)
      for (uint32_t r = 0; r < 4; r++) {
        uint32_t reg = clip->reg + r;
        double mag = 1.0;

        for (uint32_t i = 0; i < 4; i++)
          mag = std::max(mag, std::abs(game(reg, i)));

        double ideal3 = game(reg, 3) - (game(reg, 0) * delta[0] + game(reg, 1) * delta[1] + game(reg, 2) * delta[2]);

        for (uint32_t i = 0; i < 4; i++) {
          double want = i == 3 ? ideal3 : game(reg, i);
          c.skinIdealMaxErr = std::max(c.skinIdealMaxErr, std::abs(ours(reg, i) - want) / mag);
        }
      }

      for (uint32_t b = 0; b + 1u <= bones->count / 3u; b++) {
        uint32_t base = bones->reg + 3u * b;

        if (base + 3u > regs)
          break;

        double n = 0.0;
        for (uint32_t i = 0; i < 3; i++)
          n += double(left[base * 4u + i]) * double(left[base * 4u + i]);

        if (!(n > 0.01 && n < 100.0))
          continue;   // a palette entry not in use

        c.skinBones++;
        double worst = 0.0, eyeWorst = 0.0;

        {
          double dev = 0.0, rot = 0.0;

          for (uint32_t r = 0; r < 3; r++) {
            uint32_t reg = base + r;
            dev = std::max(dev, std::abs(game(reg, 3) - double(left[reg * 4u + 3]) + (g_rep.eyes.posR[r] - g_rep.eyes.posL[r])));

            for (uint32_t i = 0; i < 3; i++)
              rot = std::max(rot, std::abs(game(reg, i) - double(left[reg * 4u + i])));
          }

          c.palMaxDev = std::max(c.palMaxDev, dev);
          c.palRotMaxDev = std::max(c.palRotMaxDev, rot);

          if (dev < 0.05 && rot < 1e-3)
            c.palCamRel++;

          // (replay1012e) the bone the same in both eyes while the eyes are apart: carried with the eye
          double same = 0.0, dlen = std::sqrt(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);

          for (uint32_t r = 0; r < 3; r++)
            same = std::max(same, std::abs(game(base + r, 3) - double(left[(base + r) * 4u + 3])));

          if (dlen > 0.5 && same < 0.05 && rot < 1e-3)
            c.skinEyeCarried++;
        }

        for (const auto& v : verts) {
          double wo[3], wg[3];

          for (uint32_t r = 0; r < 3; r++) {
            uint32_t reg = base + r;
            wo[r] = double(left[reg * 4u + 0]) * v[0] + double(left[reg * 4u + 1]) * v[1] + double(left[reg * 4u + 2]) * v[2] + double(left[reg * 4u + 3]);
            wg[r] = game(reg, 0) * v[0] + game(reg, 1) * v[1] + game(reg, 2) * v[2] + game(reg, 3);
          }

          double co[4], cg[4];

          for (uint32_t r = 0; r < 4; r++) {
            uint32_t reg = clip->reg + r;
            co[r] = ours(reg, 0) * wo[0] + ours(reg, 1) * wo[1] + ours(reg, 2) * wo[2] + ours(reg, 3);
            cg[r] = game(reg, 0) * wg[0] + game(reg, 1) * wg[1] + game(reg, 2) * wg[2] + game(reg, 3);
          }

          if (std::abs(co[3]) > 1e-3 && std::abs(cg[3]) > 1e-3) {
            worst = std::max(worst, std::abs(co[0] / co[3] - cg[0] / cg[3]));
            worst = std::max(worst, std::abs(co[1] / co[3] - cg[1] / cg[3]));
          }

          // (replay1012e) a point the right eye sees: its error in pixels
          if (cg[3] > 1e-3 && cg[2] >= 0.0 && cg[2] <= cg[3] && std::abs(cg[0] / cg[3]) <= 1.2 && std::abs(cg[1] / cg[3]) <= 1.2
           && co[3] > 1e-3) {
            double px = 0.5 * widthPx * std::max(std::abs(co[0] / co[3] - cg[0] / cg[3]), std::abs(co[1] / co[3] - cg[1] / cg[3]));
            c.skinVisible++;

            if (px > 1.0)
              c.skinVisBad++;

            if (px > c.skinVisMaxPx) {
              c.skinVisMaxPx = px;
              c.skinWorst = str::format(rule->id, " bone ", b, " (", g3(px), " px; w ", g3(cg[3]), "; translation left ", g3(left[base * 4u + 3]),
                ",", g3(left[(base + 1) * 4u + 3]), ",", g3(left[(base + 2) * 4u + 3]), " right ", g3(game(base, 3)), ",", g3(game(base + 1, 3)), ",",
                g3(game(base + 2, 3)), "; posR - posL ", g3(delta[0]), ",", g3(delta[1]), ",", g3(delta[2]), "; ndc ours ", g3(co[0] / co[3]), ",",
                g3(co[1] / co[3]), " game ", g3(cg[0] / cg[3]), ",", g3(cg[1] / cg[3]), ")");
            }
          }

          if (eye && uint32_t(eye->reg) < regs) {
            double len = 1.0, err = 0.0;

            for (uint32_t i = 0; i < 3; i++) {
              double vo = wo[i] - ours(eye->reg, i);
              double vg = wg[i] - game(eye->reg, i);
              len += vg * vg;
              err = std::max(err, std::abs(vo - vg));
            }

            eyeWorst = std::max(eyeWorst, err / std::sqrt(len));
          }
        }

        c.skinMaxErr = std::max(c.skinMaxErr, worst);
        c.skinEyeMaxErr = std::max(c.skinEyeMaxErr, eyeWorst);

        if (worst > 1e-3)
          c.skinBad++;
      }
    }

    // 10/12 (replay1012c): a shader without a rule at a check frame: its registers that differ between the eyes, once a shader
    void logUnknownRegs(const VrRepShaderRule* rule, const std::vector<float>& left, const float* right) {
      if (rule->ok || g_rep.unknownRegsTold.size() >= 8u || !g_rep.unknownRegsTold.insert(rule->id).second)
        return;

      std::string list;
      uint32_t n = 0, total = 0;
      uint32_t regs = uint32_t(left.size() / 4u);

      for (uint32_t reg = 0; reg < regs; reg++) {
        bool differs = false;

        for (uint32_t i = 0; i < 4; i++)
          differs |= left[reg * 4u + i] != right[reg * 4u + i];

        if (!differs)
          continue;

        total++;

        if (n++ < 64) {
          list += str::format(" c", reg, " L(", g3(left[reg * 4u]), ",", g3(left[reg * 4u + 1]), ",", g3(left[reg * 4u + 2]), ",",
            g3(left[reg * 4u + 3]), ") R(", g3(right[reg * 4u]), ",", g3(right[reg * 4u + 1]), ",", g3(right[reg * 4u + 2]), ",",
            g3(right[reg * 4u + 3]), ")");
        }
      }

      Logger::info(str::format("VR: Replay unknown shader registers ", rule->pixel ? "ps " : "vs ", rule->id, " at a check frame: ",
        total, " of ", regs, " differ between the eyes:", list));
    }

    void dropRecord(uint32_t part) {
      g_rep.rec[part].clear();
      g_rep.rec[part].frame = ~0ull;
    }

    // The check: the right eye's draw against the left eye's same draw (its foreseen right-eye values)
    void compareDraw(const Sample& s, const VrRepShaderRule* rule, const std::vector<float>& left,
        const std::vector<VrRepPatch>& patches, const float* right, uint32_t regs) {
      auto& c = g_rep.chk;
      uint32_t count = std::min<uint32_t>(regs, uint32_t(left.size() / 4u));

      for (uint32_t reg = 0; reg < count; reg++) {
        // 10/12 (replay1012d): only what the shader reads (its defs and the registers it never reads are not drawn with)
        if (reg < rule->readMask.size() && !rule->readMask[reg])
          continue;

        const VrRepPatch* p = nullptr;

        for (const auto& patch : patches) {
          if (patch.reg == reg) {
            p = &patch;
            break;
          }
        }

        double err = 0.0, mag = 0.0;

        for (uint32_t i = 0; i < 4; i++) {
          double want = p ? double(p->v[i]) : double(left[reg * 4u + i]);
          double got  = double(right[reg * 4u + i]);
          err = std::max(err, std::abs(want - got));
          mag = std::max(mag, std::abs(got));
        }

        double rel = err / (1.0 + mag);

        if (p) {
          c.ruleRegs++;

          if (rel > c.ruleMaxErr) {
            c.ruleMaxErr = rel;
            c.ruleWorst = str::format(rule->id, ":", rule->nameOf(reg));   // 10/12 (replay1012c): with the shader
          }

          if (rel > 1e-3) {
            c.ruleBad++;
            auto& e = c.ruleBadNames[str::format(rule->id, ":", rule->nameOf(reg))];
            e.count++;
            e.maxErr = std::max(e.maxErr, rel);
          }
        } else if (rel > 1e-4) {
          auto& e = c.unknown[str::format(rule->pixel ? "ps:" : "vs:", rule->nameOf(reg))];
          e.count++;
          e.maxErr = std::max(e.maxErr, rel);
        }
      }

      (void) s;
    }

  }


  void vrRepAttach(D3D9DeviceEx* device) {
    if (!g_rep.device)
      g_rep.device = device;
  }


  void vrRepDetach(D3D9DeviceEx* device) {
    if (g_rep.device == device) {
      g_rep.device = nullptr;
      g_rep.rec[0].clear();
      g_rep.rec[1].clear();
      g_rep.cur = nullptr;
      g_rep.arenas.clear();
      g_rep.arenaNow = nullptr;
    }
  }


  void vrRepCsNoteRestore(const Rc<DxvkBuffer>& buffer) {
    for (const auto& e : s_restore) {
      if (e.buffer == buffer)
        return;
    }

    s_restore.push_back({ buffer, buffer->storage() });
  }


  void vrRepConfigure(bool on, bool check) {
    g_rep.on = on;
    g_rep.check = on && check;
    g_vrRepEnabled = on;

    Logger::info(str::format("VR: Second-eye replay ", on ? "ON" : "off", " (d3d9.vrSecondEyeReplay",
      on ? str::format("; check ", g_rep.check ? "on" : "off", ", d3d9.vrSecondEyeReplayCheck") : std::string(),
      on ? "; the left eye's world scene recorded and run again for the right eye, the camera's constants rewritten)" : ")"));
  }


  bool vrRepOn() {
    return g_rep.on;
  }


  void vrRepNoteLeft(uint64_t frame, const VrRepCamera& l, const VrRepCamera& r) {
    if (!g_rep.on)
      return;

    g_rep.eyesFrame = frame;
    g_rep.eyesWhy = VrRepReasonCount;
    g_rep.rightForeseen = r;

    // The eyes parallel: each axis of the right eye the left's (rotation columns: forward, up, right)
    for (uint32_t a = 0; a < 3; a++) {
      double d = 0.0;

      for (uint32_t k = 0; k < 3; k++)
        d += l.rot[k * 3 + a] * r.rot[k * 3 + a];

      if (d < 1.0 - 2e-6)
        g_rep.eyesWhy = VrRepEyesTurned;
    }

    // The right eye's place in the left eye's view axes
    double w[3] = { r.pos[0] - l.pos[0], r.pos[1] - l.pos[1], r.pos[2] - l.pos[2] };
    double loc[3];

    for (uint32_t a = 0; a < 3; a++)
      loc[a] = l.rot[0 * 3 + a] * w[0] + l.rot[1 * 3 + a] * w[1] + l.rot[2 * 3 + a] * w[2];

    VrRepEyes& e = g_rep.eyes;
    e.d[0] = loc[2];
    e.d[1] = loc[1];
    e.d[2] = loc[0];

    e.hxL = (l.fr[1] - l.fr[0]) * 0.5;  e.cxL = (l.fr[1] + l.fr[0]) * 0.5;
    e.hyL = (l.fr[2] - l.fr[3]) * 0.5;  e.cyL = (l.fr[2] + l.fr[3]) * 0.5;
    e.hxR = (r.fr[1] - r.fr[0]) * 0.5;  e.cxR = (r.fr[1] + r.fr[0]) * 0.5;
    e.hyR = (r.fr[2] - r.fr[3]) * 0.5;  e.cyR = (r.fr[2] + r.fr[3]) * 0.5;

    if (!(std::abs(e.hxL) > 1e-6 && std::abs(e.hyL) > 1e-6 && std::abs(e.hxR) > 1e-6 && std::abs(e.hyR) > 1e-6))
      g_rep.eyesWhy = VrRepNotWorld;

    for (uint32_t k = 0; k < 3; k++) {
      e.posL[k] = l.pos[k];
      e.posR[k] = r.pos[k];
    }

    if (!g_rep.told && g_rep.eyesWhy == VrRepReasonCount) {
      g_rep.told = true;
      Logger::info(str::format("VR: Second-eye replay: the right eye ", f2(e.d[0]), " right, ", f2(e.d[1]), " up, ", f2(e.d[2]),
        " ahead of the left (game units); tangents left eye ", f2(l.fr[0]), "/", f2(l.fr[1]), "/", f2(l.fr[2]), "/", f2(l.fr[3]),
        ", right eye ", f2(r.fr[0]), "/", f2(r.fr[1]), "/", f2(r.fr[2]), "/", f2(r.fr[3])));
    }
  }


  bool vrRepLeftBegin(uint32_t part, uint64_t frame, bool worldCamera) {
    if (!g_rep.on || part > 1)
      return false;

    if (part == 0) {
      logWindow();

      if (g_rep.frameCounted != frame) {
        g_rep.frameCounted = frame;
        g_rep.frameReasonSet = false;
        g_rep.win.frames++;
      }

      // Last frame's records not replayed: let go
      dropRecord(0);
      dropRecord(1);
      g_rep.plan = false;
    }

    Record& r = g_rep.rec[part];
    uint32_t reason = VrRepReasonCount;

    if (g_rep.sessionOff)
      reason = VrRepSessionOff;
    else if (!g_rep.device)
      reason = VrRepOff;
    else if (!worldCamera)
      reason = VrRepNotWorld;
    else if (g_rep.eyesFrame != frame)
      reason = VrRepNoSinglePass;
    else if (g_rep.eyesWhy != VrRepReasonCount)
      reason = g_rep.eyesWhy;
    else if (r.frame == frame)
      reason = VrRepNotWorld;   // a second scene pass of the eye this frame
    else if (part == 1 && !(g_rep.rec[0].done && g_rep.rec[0].frame == frame && g_rep.rec[0].refused == VrRepReasonCount))
      reason = g_rep.rec[0].frame == frame && g_rep.rec[0].refused != VrRepReasonCount ? g_rep.rec[0].refused : VrRepPartMissing;

    if (reason != VrRepReasonCount) {
      if (r.frame != frame) {
        r.clear();
        r.frame = frame;
      }

      r.refused = reason;
      r.done = true;

      // The other part's recording useless too. 10/12 (replay1012b): its refusal's name kept (it was wiped: last_refusal=- in 0391b5c3a908)
      if (part == 1) {
        std::string why = g_rep.rec[0].frame == frame ? g_rep.rec[0].refusedName : std::string();
        dropRecord(0), g_rep.rec[0].frame = frame, g_rep.rec[0].refused = reason, g_rep.rec[0].done = true;
        g_rep.rec[0].refusedName = why;
        r.refusedName = why;
      }

      return false;
    }

    r.clear();
    r.frame = frame;

    if (part == 0) {
      double since = std::chrono::duration<double>(Clock::now() - g_rep.lastCheck).count();
      g_rep.checkFrame = g_rep.check && since >= 5.0;

      if (g_rep.checkFrame)
        g_rep.lastCheck = Clock::now();
    }

    r.sampling = g_rep.checkFrame;

    if (!g_rep.device->VrRepBegin(part)) {
      r.refused = VrRepOff;
      r.done = true;
      return false;
    }

    r.active = true;
    return true;
  }


  void vrRepLeftEnd(uint32_t part, double ms) {
    if (part > 1 || !g_rep.device)
      return;

    g_rep.device->VrRepEnd(part);
    Record& r = g_rep.rec[part];
    r.active = false;
    r.done = true;

    if (r.draws == 0 && r.refused == VrRepReasonCount)
      r.refused = VrRepNoDraws;

    g_rep.win.leftRecMs[part] += ms;
    g_rep.win.leftRecN[part]++;
    g_rep.win.arenaBytes += r.arenaBytes;
  }


  void vrRepLeftPlain(uint32_t part, double ms) {
    if (!g_rep.on)
      return;

    if (part > 1)
      return;

    g_rep.win.leftPlainMs[part] += ms;
    g_rep.win.leftPlainN[part]++;
  }


  bool vrRepRightDecide(uint64_t frame, const VrRepCamera& right) {
    g_rep.plan = false;

    if (!g_rep.on)
      return false;

    const Record& a = g_rep.rec[0];
    const Record& b = g_rep.rec[1];
    uint32_t reason = VrRepReasonCount;
    std::string why;

    if (!(a.done && a.frame == frame && b.done && b.frame == frame)) {
      reason = VrRepPartMissing;
    } else if (a.refused != VrRepReasonCount || b.refused != VrRepReasonCount) {
      const Record& r = a.refused != VrRepReasonCount ? a : b;
      reason = r.refused;
      why = r.refusedName;
    } else if (!sameCamera(right, g_rep.rightForeseen)) {
      reason = VrRepRightMoved;
    } else if (a.sampling) {
      reason = VrRepCheckFrame;
    }

    if (reason != VrRepReasonCount) {
      noteFrameReason(reason, why);

      if (reason == VrRepCheckFrame) {
        // The right eye drawn the old way, its draws compared with the left eye's recorded ones
        g_rep.checkFrameId = frame;
        g_rep.chk.frames++;
      } else {
        dropRecord(0);
        dropRecord(1);
      }

      return false;
    }

    g_rep.plan = true;
    g_rep.planFrame = frame;
    return true;
  }


  bool vrRepRightBegin(uint32_t part, uint64_t frame) {
    g_rep.rightReplayed = false;

    if (!g_rep.on || part > 1 || !g_rep.device)
      return false;

    if (!g_rep.plan || g_rep.planFrame != frame) {
      if (g_rep.check && g_rep.checkFrameId == frame) {
        g_rep.checkPart = part;
        g_rep.checkIndex = 0;
        g_vrRepCompare = true;
      } else {
        const Record& a = g_rep.rec[0];
        const Record& b = g_rep.rec[1];
        uint32_t reason = a.frame == frame && a.refused != VrRepReasonCount ? a.refused
                        : b.frame == frame && b.refused != VrRepReasonCount ? b.refused
                        : g_rep.eyesFrame != frame ? uint32_t(VrRepNoSinglePass) : uint32_t(VrRepPartMissing);
        noteFrameReason(reason, a.frame == frame ? a.refusedName : std::string());
      }

      return false;
    }

    if (!g_rep.device->VrRepRun(part)) {
      // The right eye's targets are not the ones recorded: drawn there anyway (the game's draws of the right eye are gone),
      // and no replay for the rest of the session (as MODWVR's "replay OFF for this session")
      g_rep.sessionOff = true;
      Logger::err("VR: Second-eye replay OFF for this session: the right eye's scene targets (or viewport) are not the left eye's");
    }

    g_rep.rightReplayed = true;
    g_vrRepSuppress = true;
    return true;
  }


  void vrRepRightEnd(uint32_t part, bool replayed, double ms) {
    g_vrRepSuppress = false;
    g_vrRepCompare = false;

    if (!g_rep.on)
      return;

    g_rep.rightMs += ms;

    if (part != 1)
      return;

    if (replayed) {
      g_rep.win.replayed++;
      g_rep.win.rightReplayMs += g_rep.rightMs;
      g_rep.win.rightReplayN++;
    } else {
      g_rep.win.rightOldMs += g_rep.rightMs;
      g_rep.win.rightOldN++;
    }

    g_rep.rightMs = 0.0;
    g_rep.plan = false;

    if (g_rep.checkFrameId != ~0ull) {
      g_rep.checkFrameId = ~0ull;
      dropRecord(0);
      dropRecord(1);
    }
  }


  // ---- the device ----


  bool D3D9DeviceEx::VrRepBegin(uint32_t part) {
    D3D9DeviceLock lock = LockDevice();

    if (m_vrRepRecording || part > 1)
      return false;

    Record& r = g_rep.rec[part];

    // The commands so far go as they are; the recording's in kept chunks
    if (!m_csChunk->empty())
      EmitCsChunk(std::move(m_csChunk));

    m_vrRepRecording = true;
    g_rep.cur = &r;
    m_csChunk = AllocCsChunk();

    // Our constants' buffers: each gets a new storage at its first use in this recording (VrRepCbAlloc; the replay sets it again there)
    g_rep.gen++;
    g_rep.upVsRule = g_rep.upPsRule = nullptr;
    g_rep.upVsP.clear();
    g_rep.upPsP.clear();

    // The UP buffer's storage now (the game's draws from memory)
    if (m_upBuffer != nullptr && m_vrUpStorage != nullptr) {
      EmitCs([
        cBuffer = m_upBuffer,
        cSlice  = m_vrUpStorage
      ] (DxvkContext* ctx) {
        vrRepCsPin(ctx, cBuffer, cSlice);
      });
    }

    // Everything bound again inside the recording
    VrRepResync();

    for (uint32_t i = 0; i < caps::MaxSimultaneousRenderTargets; i++)
      r.rt[i] = m_state.renderTargets[i].ptr();

    r.ds = m_state.depthStencil.ptr();
    r.vp = m_state.viewport;
    return true;
  }


  void D3D9DeviceEx::VrRepArenaNew() {
    auto& a = *g_rep.arenaNow;
    Rc<DxvkResourceAllocation> slice = a.buffer->allocateStorage();
    a.map = reinterpret_cast<uint8_t*>(slice->mapPtr());
    a.off = 0;
    a.gen = g_rep.gen;

    // Only this binding is on the buffer (it is bound again right after, VrRepCbAlloc)
    EmitCs([
      cBuffer = a.buffer,
      cSlice  = std::move(slice)
    ] (DxvkContext* ctx) mutable {
      vrRepCsInvalidate(ctx, cBuffer, cSlice);
    });
  }


  void D3D9DeviceEx::VrRepEnd(uint32_t part) {
    D3D9DeviceLock lock = LockDevice();

    if (!m_vrRepRecording)
      return;

    Record& r = g_rep.rec[part];

    if (!m_csChunk->empty())
      EmitCsChunk(std::move(m_csChunk));

    m_vrRepRecording = false;
    g_rep.cur = nullptr;
    m_csChunk = AllocCsChunk();

    // The constants that are not the shaders' (fixed function, clip planes, the pixel shaders' shared block): the same for the right eye
    for (const auto& p : r.pending)
      std::memcpy(p.r, p.l, p.size);

    r.pending.clear();

    // The game's own constant buffers and all state again
    VrRepResync();
  }


  bool D3D9DeviceEx::VrRepRun(uint32_t part) {
    D3D9DeviceLock lock = LockDevice();
    Record& r = g_rep.rec[part];

    bool same = r.ds == m_state.depthStencil.ptr() && std::memcmp(&r.vp, &m_state.viewport, sizeof(r.vp)) == 0;

    for (uint32_t i = 0; i < caps::MaxSimultaneousRenderTargets; i++)
      same &= r.rt[i] == m_state.renderTargets[i].ptr();

    FlushCsChunk();

    EmitCs([
      cChunks = std::move(r.chunks)
    ] (DxvkContext* ctx) mutable {
      auto start = Clock::now();
      g_dxvkCsReplay = true;

      for (auto& chunk : cChunks)
        chunk->executeAll(ctx);

      g_dxvkCsReplay = false;

      for (auto& e : s_restore)
        ctx->invalidateBuffer(e.buffer, std::move(e.storage));

      s_restore.clear();
      s_csReplayUs += uint64_t(std::chrono::duration<double, std::micro>(Clock::now() - start).count());
      s_csReplays++;
    });

    VrRepResync();

    g_rep.win.draws   += r.draws;
    g_rep.win.consts  += r.patched;
    g_rep.win.uploads += r.uploads;
    g_rep.win.unplanned += r.unplanned;

    r.clear();
    r.frame = ~0ull;
    return same;
  }


  void D3D9DeviceEx::VrRepResync() {
    for (auto& cb : m_constantBuffers)
      cb.VrRebind();

    m_consts[uint32_t(D3D9ShaderType::VertexShader)].dirty = true;
    m_consts[uint32_t(D3D9ShaderType::PixelShader)].dirty  = true;

    for (uint32_t i = 0; i <= uint32_t(D3D9DeviceDirtyFlag::SpecializationEntries); i++)
      m_dirty.set(D3D9DeviceDirtyFlag(i));

    m_textureSlotTracking.textureDirty      = ~0u;
    m_textureSlotTracking.samplerStateDirty = ~0u;
    m_iaState.primitiveType = D3DPRIMITIVETYPE(0);

    Rc<DxvkShader> vs = UseProgrammableVS()
      ? GetCommonShader(m_state.vertexShader)->GetShader()
      : m_ffModules.GetShader<D3D9ShaderType::VertexShader>();
    Rc<DxvkShader> ps = UseProgrammablePS()
      ? GetCommonShader(m_state.pixelShader)->GetShader()
      : m_ffModules.GetShader<D3D9ShaderType::PixelShader>();

    EmitCs([
      cVs = std::move(vs),
      cPs = std::move(ps)
    ] (DxvkContext* ctx) mutable {
      ctx->bindShader<VK_SHADER_STAGE_VERTEX_BIT>(dxvkCsTake(cVs));
      ctx->bindShader<VK_SHADER_STAGE_FRAGMENT_BIT>(dxvkCsTake(cPs));
    });

    BindBlendFactor();
    BindDepthStencilReference();
  }


  void D3D9DeviceEx::VrRepKeepChunk(const DxvkCsChunkRef& chunk) {
    if (g_rep.cur)
      g_rep.cur->chunks.push_back(chunk);
  }


  void* D3D9DeviceEx::VrRepCbAlloc(uint32_t kind, VkShaderStageFlags stages, VkDeviceSize size) {
    size = align(size, ArenaAlign);

    // 10/12 (replay1012b): the binding's own buffer
    auto& a = g_rep.arenas[(uint64_t(stages) << 32) | uint64_t(kind)];

    if (a.buffer == nullptr) {
      DxvkBufferCreateInfo info;
      info.size   = ArenaSize;
      info.usage  = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
      info.stages = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      info.access = VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
      info.debugName = "VR second-eye constants";

      a.buffer = m_dxvkDevice->createBuffer(info,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    }

    if (a.gen != g_rep.gen || a.off + 2u * size > ArenaSize) {
      g_rep.arenaNow = &a;
      VrRepArenaNew();
    }

    uint8_t* l = a.map + a.off;
    uint8_t* r = l + size;

    EmitCs([
      cBuffer = a.buffer,
      cStages = stages,
      cSlot   = kind,
      cOffset = a.off,
      cSize   = size
    ] (DxvkContext* ctx) {
      ctx->bindUniformBuffer(cStages, cSlot, DxvkBufferSlice(cBuffer, g_dxvkCsReplay ? cOffset + cSize : cOffset, cSize));
    });

    a.off += 2u * size;
    g_rep.lastDelta = size;

    if (g_rep.cur) {
      g_rep.cur->arenaBytes += 2u * size;

      bool shaderConstants = kind == uint32_t(CbvIndex::VSStaticConstants)
                          || kind == uint32_t(CbvIndex::VSDynamicConstants)
                          || kind == uint32_t(CbvIndex::PSStaticConstants);

      if (!shaderConstants)
        g_rep.cur->pending.push_back({ l, r, size_t(size) });
    }

    return l;
  }


  void D3D9DeviceEx::VrRepRefuse(uint32_t reason) {
    Record* r = g_rep.cur;

    if (r && r->refused == VrRepReasonCount)
      r->refused = reason;

    if (r && reason == VrRepUpload)
      r->uploads++;
  }


  void D3D9DeviceEx::VrRepNoteUpload() {
    if (g_rep.cur)
      g_rep.cur->uploads++;
  }


  bool D3D9DeviceEx::VrRepHolds(const D3D9CommonBuffer* buffer) const {
    for (const auto& r : g_rep.rec) {
      if ((r.active || r.done) && r.refused == VrRepReasonCount && r.direct.count(buffer))
        return true;
    }

    return false;
  }


  Rc<DxvkResourceAllocation> D3D9DeviceEx::VrRepPinSlow(D3D9CommonBuffer* buffer) {
    if (!buffer || !g_rep.cur || buffer->GetMapMode() != D3D9_COMMON_BUFFER_MAP_MODE_DIRECT)
      return Rc<DxvkResourceAllocation>();

    g_rep.cur->direct.insert(buffer);
    return buffer->GetMappedSlice();
  }


  void D3D9DeviceEx::VrRepOnDraw() {
    Record* r = g_rep.cur;

    if (m_vrRepRecording && r) {
      // 10/12 (replay1012c): no longer every draw's constants uploaded again (4de06746e2f7: left_scene_ms 1.8-2.75 recording against
      // 0.4-0.6 plain); a draw uploads them (twice) when the game changed them or their right-eye values differ from the last upload's
      const auto costStart = Clock::now();
      struct CostNote {
        Clock::time_point at;
        ~CostNote() { g_rep.costDrawUs += std::chrono::duration<double, std::micro>(Clock::now() - at).count(); }
      } costNote = { costStart };
      g_rep.costDraws++;
      r->draws++;

      g_rep.vsP.clear();
      g_rep.psP.clear();
      g_rep.xf = VrRepXform();

      if (r->refused != VrRepReasonCount)
        return;

      uint32_t reason = VrRepReasonCount;
      const char* name = nullptr;
      std::string why;   // 10/12 (replay1012b): the shader and the constant
      const VrRepShaderRule* vsRule = nullptr;
      const VrRepShaderRule* psRule = nullptr;
      const VrRepShaderRule* unknown = nullptr;

      if (g_vrActorMaskNow) {
        reason = VrRepActorMask;
      } else if (m_state.renderStates[D3DRS_CLIPPLANEENABLE] != 0) {
        reason = VrRepClipPlanes;
      } else {
        bool vsUnknown = false;

        if (UseProgrammableVS()) {
          vsRule = m_state.vertexShader->VrRepRule();

          // 10/12 (replay1012d): a shader without CTAB with its table from ours, once
          if (unlikely(vsRule->table != nullptr) && g_rep.tableTold.insert(vsRule).second)
            Logger::info(str::format("VR: Replay shader ", vsRule->id, " without CTAB: its table from ours (", vsRule->table,
              "); rule ", vsRule->ok ? "ok" : vsRule->why.c_str()));

          if (!vsRule->ok) {
            // 10/12 (replay1012b): refused per draw, not per frame (as MODWVR): this draw with the left eye's constants
            unknown = vsRule, vsUnknown = true;
          } else {
            reason = vrRepRewrite(*vsRule, reinterpret_cast<const float*>(m_state.vsConsts->fConsts),
              caps::MaxFloatConstantsSoftware, g_rep.eyes, g_rep.xf, g_rep.vsP, &name);

            if (reason != VrRepReasonCount)
              why = str::format("vs ", vsRule->id, " ", name ? name : "");
          }
        } else if (!(m_state.vertexDecl != nullptr && m_state.vertexDecl->TestFlag(D3D9VertexDeclFlag::HasPositionT))) {
          reason = VrRepFixedFunction;
        }

        if (reason == VrRepReasonCount && !vsUnknown && UseProgrammablePS()) {
          psRule = m_state.pixelShader->VrRepRule();
          VrRepXform xf = g_rep.xf;

          if (!psRule->ok) {
            unknown = psRule;   // the vertex shader's rows rewritten still (the draw in its place), the pixel shader's the left eye's
          } else {
            reason = vrRepRewrite(*psRule, reinterpret_cast<const float*>(m_state.psConsts->fConsts),
              caps::MaxSM3FloatConstantsPS, g_rep.eyes, xf, g_rep.psP, &name);

            if (reason != VrRepReasonCount)
              why = str::format("ps ", psRule->id, " ", name ? name : "");
          }
        }
      }

      if (reason == VrRepReasonCount && (g_rep.vsP.size() > 32u || g_rep.psP.size() > 32u)) {
        reason = VrRepShaderUnknown;
        why = str::format("more than 32 camera registers: vs ", vsRule ? vsRule->id : std::string("-"),
          " ps ", psRule ? psRule->id : std::string("-"));
      }

      if (reason == VrRepReasonCount && unknown) {
        if (noteUnknown(unknown)) {
          // its bytecode in the log, once (up to 4 shaders)
          std::vector<uint32_t> code;
          UINT size = 0;
          bool pixel = unknown->pixel;
          HRESULT hr = pixel ? m_state.pixelShader->GetFunction(nullptr, &size) : m_state.vertexShader->GetFunction(nullptr, &size);

          if (SUCCEEDED(hr) && size >= 8) {
            code.resize((size + 3u) / 4u);
            hr = pixel ? m_state.pixelShader->GetFunction(code.data(), &size) : m_state.vertexShader->GetFunction(code.data(), &size);

            if (SUCCEEDED(hr))
              dumpShader(pixel ? "ps" : "vs", unknown, code.data(), code.size(),
                m_state.vertexDecl != nullptr && m_state.vertexDecl->TestFlag(D3D9VertexDeclFlag::HasBlendWeight),
                m_state.vertexDecl != nullptr && m_state.vertexDecl->TestFlag(D3D9VertexDeclFlag::HasPositionT));
          }
        }

        if (unknown == vsRule)
          g_rep.vsP.clear();

        g_rep.psP.clear();
        r->unplanned++;

        // 10/12 (replay1012c): the frame the old way (a check frame records on: it is drawn the old way anyway)
        if (!r->sampling) {
          reason = VrRepShaderUnknown;
          why = str::format("a shader without a rule: ", unknown->pixel ? "ps " : "vs ", unknown->id, " (", unknown->why, ")");
        }
      }

      if (reason != VrRepReasonCount) {
        r->refused = reason;
        r->refusedName = why;
        g_rep.vsP.clear();
        g_rep.psP.clear();
        return;
      }

      r->patched += uint32_t(g_rep.vsP.size() + g_rep.psP.size());

      // 10/12 (replay1012c): this draw's constants uploaded (twice) only when the game changed them or the right eye's differ from the
      // last upload's; else the draw keeps the binding of the last upload, whose right-eye half is this draw's
      for (uint32_t k = 0; k < 2; k++) {
        auto& consts = m_consts[uint32_t(k ? D3D9ShaderType::PixelShader : D3D9ShaderType::VertexShader)];
        const VrRepShaderRule* rule = k ? psRule : vsRule;
        const VrRepShaderRule*& upRule = k ? g_rep.upPsRule : g_rep.upVsRule;
        const std::vector<VrRepPatch>& now = k ? g_rep.psP : g_rep.vsP;
        std::vector<VrRepPatch>& up = k ? g_rep.upPsP : g_rep.upVsP;

        if (!consts.dirty && (rule != upRule || !samePatches(now, up))) {
          consts.dirty = true;
          g_rep.costForced++;
        }

        if (consts.dirty) {
          upRule = rule;
          up = now;
          g_rep.costUploads++;
        }
      }

      if (r->sampling && r->samples.size() < MaxSamples) {
        Sample s;
        s.vs = m_state.vertexShader.ptr();
        s.vb = m_state.vertexBuffers[0].vertexBuffer.ptr();
        s.vbOffset = m_state.vertexBuffers[0].offset;
        s.ib = m_state.indices.ptr();
        s.ps = m_state.pixelShader.ptr();
        s.vsRule = vsRule;
        s.psRule = psRule;

        if (vsRule) {
          const float* c = reinterpret_cast<const float*>(m_state.vsConsts->fConsts);
          s.vsL.assign(c, c + std::min<uint32_t>(vsRule->readMax, caps::MaxFloatConstantsSoftware) * 4u);
          s.vsP = g_rep.vsP;
        }

        if (psRule) {
          const float* c = reinterpret_cast<const float*>(m_state.psConsts->fConsts);
          s.psL.assign(c, c + std::min<uint32_t>(psRule->readMax, caps::MaxSM3FloatConstantsPS) * 4u);
          s.psP = g_rep.psP;
        }

        r->samples.push_back(std::move(s));
      }

      return;
    }

    if (g_vrRepCompare) {
      // The check: the right eye drawn the old way, its draw against the left eye's same draw
      Record& left = g_rep.rec[g_rep.checkPart];
      size_t index = g_rep.checkIndex++;
      g_rep.chk.draws++;

      if (index >= left.samples.size()) {
        g_rep.chk.unpaired++;
        return;
      }

      const Sample& s = left.samples[index];

      if (s.vs != m_state.vertexShader.ptr() || s.ps != m_state.pixelShader.ptr()
       || s.vb != m_state.vertexBuffers[0].vertexBuffer.ptr() || s.vbOffset != m_state.vertexBuffers[0].offset
       || s.ib != m_state.indices.ptr()) {
        g_rep.chk.unpaired++;
        return;
      }

      g_rep.chk.paired++;

      if (s.vsRule) {
        compareDraw(s, s.vsRule, s.vsL, s.vsP, reinterpret_cast<const float*>(m_state.vsConsts->fConsts), s.vsRule->readMax);
        checkSkinChain(s.vsRule, s.vsL, s.vsP, reinterpret_cast<const float*>(m_state.vsConsts->fConsts),
          double(std::max<DWORD>(1u, m_state.viewport.Width)));   // (replay1012c; the eye's width in pixels: replay1012e)
        logUnknownRegs(s.vsRule, s.vsL, reinterpret_cast<const float*>(m_state.vsConsts->fConsts));
      }

      if (s.psRule)
        compareDraw(s, s.psRule, s.psL, s.psP, reinterpret_cast<const float*>(m_state.psConsts->fConsts), s.psRule->readMax);
    }
  }


  void D3D9DeviceEx::VrRepSecondCopy(bool pixel, const D3D9ConstantBufferCopy* layout, const D3D9ConstantBufferCopyArgs& args) {
    Record* r = g_rep.cur;

    if (!r || r->refused != VrRepReasonCount)
      return;

    const auto costStart = Clock::now();   // 10/12 (replay1012c)
    struct CostNote {
      Clock::time_point at;
      ~CostNote() { g_rep.costCopyUs += std::chrono::duration<double, std::micro>(Clock::now() - at).count(); }
    } costNote = { costStart };

    const auto& patches = pixel ? g_rep.psP : g_rep.vsP;
    Vector4* api = pixel ? m_state.psConsts->fConsts : m_state.vsConsts->fConsts;
    ptrdiff_t delta = ptrdiff_t(g_rep.lastDelta);

    D3D9ConstantBufferCopyArgs a = args;

    if (a.floatBuffer) a.floatBuffer = reinterpret_cast<char*>(a.floatBuffer) + delta;
    if (a.intBuffer)   a.intBuffer   = reinterpret_cast<char*>(a.intBuffer)   + delta;
    if (a.boolBuffer)  a.boolBuffer  = reinterpret_cast<char*>(a.boolBuffer)  + delta;

    // The right eye's values put in place for the copy, the left eye's back after it
    Vector4 saved[32];
    size_t count = std::min<size_t>(patches.size(), 32u);

    for (size_t i = 0; i < count; i++) {
      saved[i] = api[patches[i].reg];
      api[patches[i].reg] = Vector4(patches[i].v[0], patches[i].v[1], patches[i].v[2], patches[i].v[3]);
    }

    layout->copyConstantData(a);

    for (size_t i = count; i-- > 0; )
      api[patches[i].reg] = saved[i];
  }

}
