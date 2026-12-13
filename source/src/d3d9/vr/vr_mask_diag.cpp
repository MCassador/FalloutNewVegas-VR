// 05/12 (dlss-helper-analise.md 4): measure-only split of FSR 3.1's transparency mask (item C) by the game's pass groups. See vr_mask_diag.h.
//
// How: the game's BSShaderAccumulator::FinishAccumulating_Standard_PostResolveDepth (0x00B65C60) draws, in this order:
//   G1  RenderPassGroup(0x288, 0x289) at 0x00B65D0B (with, before it, the water refraction's image-space copy and offscreen switch)
//   G2  RenderPassGroup(0x28A, 0x2AB) at 0x00B65D20
//   G3  RenderPassGroup(0x2AC, 0x2CE) at 0x00B65D35
//   U   UpdatePasses(bool)            at 0x00B65D78 (the sorted alpha passes)
//   G5  RenderPassGroup(0x2CF, 0x2D7) at 0x00B65DA2 (the depth buffer turned off before it)
// On one frame in N, the scene's target (the one bound when the eye's RenderScenePostResolveDepth starts) is sampled before and after
// each: 12 bands of 8 rows across the eye's viewport, resolved (MSAA) or copied into a band picture, shrunk 16x across, and read back
// one sample later (the GPU long done: no wait). Per pixel the change is item C's: |after - before| / max(luma, 0.02); counted
// > 0.065 (item C at the MODWVR way's strength 2: 0.04 + 0.05/2) and > 0.25 (strong), and any change at all.
// Cost: one eye per sampled frame (1 in d3d9.vrMaskDiagEvery, 90 by default, eyes in turn): 12x6 band resolves/copies (~11 MB read each
// snapshot; each also ends DXVK's render pass on the scene's target, which with MSAA may cost a decompression) + 6 shrinks + 6 read-backs;
// estimated <= ~3 ms of GPU on that one frame (NOT measured), i.e. < 0.05 ms a frame on average; CPU ~0.5 ms on it. Nothing drawn changes.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <map>
#include <vector>

#include "vr_mask_diag.h"
#include "vr_game_memory.h"

#include "../../util/com/com_pointer.h"
#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  namespace {

    constexpr uint32_t Shots  = 6;    // before, after G1, G2, G3, U, G5
    constexpr uint32_t Bands  = 12;
    constexpr uint32_t BandH  = 8;
    constexpr uint32_t Shrink = 16;
    constexpr uint32_t Ring   = 2;

    constexpr uintptr_t RenderPassGroupFn = 0x00B63770;
    constexpr uintptr_t UpdatePassesFn    = 0x00B650C0;
    constexpr uintptr_t SiteG1 = 0x00B65D0B, SiteG2 = 0x00B65D20, SiteG3 = 0x00B65D35, SiteU = 0x00B65D78, SiteG5 = 0x00B65DA2;

    using RenderPassGroupT = void (__fastcall*)(void* accumulator, void* unused, uint32_t first, uint32_t last, uint32_t flag, int32_t which);
    using UpdatePassesT    = void (__fastcall*)(void* accumulator, void* unused, uint32_t flag);

    bool     g_on = false;
    bool     g_hooked = false;
    uint32_t g_every = 90;
    IDirect3DDevice9* g_device = nullptr;

    uint64_t g_frame = 0;         // counted at each eye 1's end
    bool     g_active = false;    // inside a sampled eye's post-resolve draw
    uint32_t g_eye = 0;
    uint32_t g_taken = 0;         // bit k: snapshot k taken this eye
    uint32_t g_calls[5] = { };    // calls of each site this eye

    struct Eye {
      Com<IDirect3DSurface9> scene;
      D3DSURFACE_DESC        desc = { };
      RECT                   view = { };
      Com<IDirect3DSurface9> band;           // vpW x Bands*BandH, the scene's format, no MSAA
      Com<IDirect3DSurface9> small[Shots];   // vpW/Shrink x Bands*BandH
      Com<IDirect3DSurface9> sys[Ring][Shots];
      bool     pending[Ring] = { };
      uint32_t pendingTaken[Ring] = { };
      uint32_t pendingCalls[Ring][5] = { };
      uint32_t w = 0, h = 0;
      uint32_t slot = 0;
    } g_eyes[2];

    bool     g_failed = false;
    std::vector<float> g_half;   // half -> float table

    // ---- v2: the alpha passes' draws -------------------------------------------------------------------------------------------
    constexpr uintptr_t RenderPassFn = 0x00B994F0;   // BSBatchRenderer::RenderPassImmediately (pass, pass type, alpha test, alpha pass, geometry states), cdecl
    constexpr uintptr_t RenderPassSites[] = { 0x004E9B18, 0x004ECE62, 0x00B64CEC, 0x00B64FD1, 0x00B999C8, 0x00B99FE4, 0x00B9A2A1, 0x00B9B1FE, 0x00C03F89 };
    constexpr uint32_t  MaxDraws = 768;               // per sampled eye

    using RenderPassT = void (__cdecl*)(void* pass, uint32_t passType, uint32_t alphaTest, uint32_t alphaPass, uint32_t geometryStates);

    struct DrawRec {
      char     geom[40], parent[40], shader[40], prop[40];
      uint32_t passType;
      uint32_t blend, src, dst, zwrite;
    };

    struct DrawSlot {
      std::vector<DrawRec>                 recs;
      std::vector<Com<IDirect3DQuery9>>    queries;   // made once, reused
      uint32_t used = 0, overflow = 0;
      uint64_t eyePixels = 0;                         // the eye's samples (width x height x MSAA samples)
      bool     pending = false;
    };

    bool     g_draws = false;       // v2 ready (its hooks taken, queries can be made)
    bool     g_inAlpha = false;     // inside the sorted alpha passes of a sampled eye
    bool     g_inPass = false;      // (re-entry guard)
    DrawSlot g_drawSlots[2][2];     // [eye][ring slot]
    uint32_t g_drawSites = 0;

    struct DrawAgg { double pct = 0.0; uint32_t draws = 0; };
    std::map<std::string, DrawAgg> g_winDraws;     // this window, keyed by what the draw is
    std::map<std::string, DrawAgg> g_winShaders;   // the same by shader class only
    uint64_t g_winDrawEyes = 0, g_winDrawCount = 0, g_winDrawLost = 0, g_winDrawOverflow = 0;

    bool inGameImage(uintptr_t p) { return p >= 0x00400000 && p < 0x01400000; }

    void copyName(char* out, size_t size, uintptr_t text) {
      out[0] = 0;
      if (!text || !VrGameMemory::readable(text, 1))
        return;
      bool whole = VrGameMemory::readable(text, size);   // (one check for the usual case; char by char only near a region's end)
      size_t i = 0;
      for (; i + 1 < size && (whole || VrGameMemory::readable(text + i, 1)); i++) {
        char c = *reinterpret_cast<const char*>(text + i);
        if (!c) break;
        out[i] = (c >= 32 && c < 127 && c != '|') ? c : '?';
      }
      out[i] = 0;
    }

    // an NiObject's name (NiObjectNET +0x08) after checking it looks like a game object
    void objectName(char* out, size_t size, uintptr_t object) {
      out[0] = 0;
      if (!object || !VrGameMemory::readable(object, 0x1C) || !inGameImage(*reinterpret_cast<const uintptr_t*>(object)))
        return;
      copyName(out, size, *reinterpret_cast<const uintptr_t*>(object + 0x08));
    }

    // the MSVC RTTI class name of an object (vtable[-1] -> complete object locator -> type descriptor + 8)
    void className(char* out, size_t size, uintptr_t object) {
      out[0] = 0;
      if (!object || !VrGameMemory::readable(object, 4))
        return;
      uintptr_t vt = *reinterpret_cast<const uintptr_t*>(object);
      if (!inGameImage(vt) || !VrGameMemory::readable(vt - 4, 4))
        return;
      uintptr_t col = *reinterpret_cast<const uintptr_t*>(vt - 4);
      if (!inGameImage(col) || !VrGameMemory::readable(col + 0x0C, 4))
        return;
      uintptr_t td = *reinterpret_cast<const uintptr_t*>(col + 0x0C);
      if (!inGameImage(td))
        return;
      char raw[64];
      copyName(raw, sizeof(raw), td + 8);   // ".?AVBSShaderPPLightingProperty@@"
      const char* b = raw;
      if (b[0] == '.' && b[1] == '?' && b[2] == 'A' && (b[3] == 'V' || b[3] == 'U'))
        b += 4;
      size_t i = 0;
      for (; i + 1 < size && b[i] && b[i] != '@'; i++)
        out[i] = b[i];
      out[i] = 0;
    }

    bool g_passGeometryOn = false;   // 05/12 round 3 step 2: g_vrPassGeometry kept (the actor vectors)

    void __cdecl renderPassDiag(void* pass, uint32_t passType, uint32_t alphaTest, uint32_t alphaPass, uint32_t geometryStates);

    // 05/12 round 3 step 2: the pass's geometry (BSRenderPass +0x00) while the game draws it, then the diagnostic's body as before
    void __cdecl renderPassHook(void* pass, uint32_t passType, uint32_t alphaTest, uint32_t alphaPass, uint32_t geometryStates) {
      void* saved = g_vrPassGeometry;

      if (g_passGeometryOn)
        g_vrPassGeometry = pass && VrGameMemory::readable(uintptr_t(pass), 4) ? *reinterpret_cast<void* const*>(pass) : nullptr;

      renderPassDiag(pass, passType, alphaTest, alphaPass, geometryStates);
      g_vrPassGeometry = saved;
    }

    void __cdecl renderPassDiag(void* pass, uint32_t passType, uint32_t alphaTest, uint32_t alphaPass, uint32_t geometryStates) {
      if (!g_inAlpha || g_inPass || !g_device) {
        reinterpret_cast<RenderPassT>(RenderPassFn)(pass, passType, alphaTest, alphaPass, geometryStates);
        return;
      }

      DrawSlot& ds = g_drawSlots[g_eye][g_eyes[g_eye].slot];
      IDirect3DQuery9* q = nullptr;

      if (ds.used < MaxDraws) {
        if (ds.queries.size() <= ds.used) {
          Com<IDirect3DQuery9> made;
          if (FAILED(g_device->CreateQuery(D3DQUERYTYPE_OCCLUSION, &made)) || !made) {
            g_draws = false;
            Logger::warn("VR: Mask diag: occlusion queries cannot be made: the per-draw part is off");
          } else {
            ds.queries.push_back(made);
          }
        }
        if (g_draws && ds.queries.size() > ds.used)
          q = ds.queries[ds.used].ptr();
      } else {
        ds.overflow++;
      }

      g_inPass = true;
      if (q) q->Issue(D3DISSUE_BEGIN);
      reinterpret_cast<RenderPassT>(RenderPassFn)(pass, passType, alphaTest, alphaPass, geometryStates);
      if (q) q->Issue(D3DISSUE_END);
      g_inPass = false;

      if (!q)
        return;

      // what the draw was (only read: pointers checked, nothing written)
      DrawRec& r = ds.recs[ds.used];
      r = DrawRec();
      r.passType = passType & 0xFFFF;
      uintptr_t geom = 0;
      if (pass && VrGameMemory::readable(reinterpret_cast<uintptr_t>(pass), 8))
        geom = *reinterpret_cast<const uintptr_t*>(pass);
      if (geom && VrGameMemory::readable(geom, 0xC4) && inGameImage(*reinterpret_cast<const uintptr_t*>(geom))) {
        objectName(r.geom, sizeof(r.geom), geom);
        uintptr_t parent = *reinterpret_cast<const uintptr_t*>(geom + 0x18);
        objectName(r.parent, sizeof(r.parent), parent);
        className(r.prop, sizeof(r.prop), *reinterpret_cast<const uintptr_t*>(geom + 0x9C));
        className(r.shader, sizeof(r.shader), *reinterpret_cast<const uintptr_t*>(geom + 0xC0));
      }
      DWORD v = 0;
      g_device->GetRenderState(D3DRS_ALPHABLENDENABLE, &v); r.blend = v;
      g_device->GetRenderState(D3DRS_SRCBLEND, &v);         r.src = v;
      g_device->GetRenderState(D3DRS_DESTBLEND, &v);        r.dst = v;
      g_device->GetRenderState(D3DRS_ZWRITEENABLE, &v);     r.zwrite = v;
      ds.used++;
    }

    // a slot's queries from a sample ago, added to the window (never waits: an unfinished query is counted as lost)
    void resolveDraws(DrawSlot& ds) {
      if (!ds.pending)
        return;
      ds.pending = false;
      g_winDrawEyes++;
      g_winDrawOverflow += ds.overflow;
      double scale = ds.eyePixels ? 100.0 / double(ds.eyePixels) : 0.0;

      for (uint32_t i = 0; i < ds.used; i++) {
        DWORD px = 0;
        if (ds.queries[i]->GetData(&px, sizeof(px), 0) != S_OK) {
          g_winDrawLost++;
          continue;
        }
        const DrawRec& r = ds.recs[i];
        std::string key = str::format(r.shader[0] ? r.shader : "?", " | ", r.prop[0] ? r.prop : "?", " | '", r.geom, "' under '", r.parent,
          "' | pass 0x", std::hex, r.passType, std::dec, " | blend ", r.blend ? str::format(r.src, "/", r.dst) : std::string("off"),
          r.zwrite ? " zwrite" : "");
        DrawAgg& a = g_winDraws[key];
        a.pct += double(px) * scale;
        a.draws++;
        DrawAgg& b = g_winShaders[str::format(r.shader[0] ? r.shader : "?", "/", r.prop[0] ? r.prop : "?")];
        b.pct += double(px) * scale;
        b.draws++;
        g_winDrawCount++;
      }
      ds.used = 0;
      ds.overflow = 0;
    }

    void logDraws(double secs) {
      if (!g_draws || !g_winDrawEyes)
        return;
      auto top = [] (const std::map<std::string, DrawAgg>& m, size_t n) {
        std::vector<std::pair<std::string, DrawAgg>> v(m.begin(), m.end());
        std::sort(v.begin(), v.end(), [] (const auto& x, const auto& y) { return x.second.pct > y.second.pct; });
        if (v.size() > n) v.resize(n);
        return v;
      };
      std::string shaders;
      for (auto& s : top(g_winShaders, 8))
        shaders += str::format(shaders.empty() ? "" : "; ", s.first, " ", s.second.pct / double(g_winDrawEyes), " % (", s.second.draws, " draws)");
      Logger::info(str::format("VR: Mask diag draws over ", secs, " s: ", g_winDrawEyes, " sampled eyes, ", g_winDrawCount, " alpha draws measured (",
        g_winDrawLost, " not ready, ", g_winDrawOverflow, " past ", MaxDraws, " a sample); pixels covered per sampled eye, overdraw counted, by shader/property: ", shaders));
      uint32_t k = 0;
      for (auto& d : top(g_winDraws, 12))
        Logger::info(str::format("VR: Mask diag draws   #", ++k, " ", d.second.pct / double(g_winDrawEyes), " % (", d.second.draws, " draws): ", d.first));
      g_winDraws.clear();
      g_winShaders.clear();
      g_winDrawEyes = g_winDrawCount = g_winDrawLost = g_winDrawOverflow = 0;
    }

    // the 5-s window
    std::chrono::steady_clock::time_point g_winStart;
    uint64_t g_winEyes = 0, g_winPixels = 0;
    uint64_t g_winC[6] = { }, g_winS[6] = { }, g_winAny[6] = { };   // 0..4 the groups, 5 the whole (before -> after G5)
    uint64_t g_winCalls[5] = { };
    double   g_winCpuMs = 0.0;

    void fail(const std::string& why) {
      if (!g_failed)
        Logger::warn(str::format("VR: Mask diag: off for this session: ", why));
      g_failed = true;
      g_active = false;
    }

    void buildHalf() {
      g_half.resize(65536);
      for (uint32_t h = 0; h < 65536; h++) {
        uint32_t s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023;
        float v;
        if (e == 0)       v = std::ldexp(float(m), -24);
        else if (e == 31) v = m ? 0.0f : 65504.0f;   // (NaN / Inf counted as bright)
        else              v = std::ldexp(float(m | 1024), int(e) - 25);
        g_half[h] = s ? -v : v;
      }
    }

    bool decode(const D3DLOCKED_RECT& lr, D3DFORMAT fmt, uint32_t x, uint32_t y, float rgb[3]) {
      const uint8_t* row = static_cast<const uint8_t*>(lr.pBits) + size_t(y) * size_t(lr.Pitch);
      if (fmt == D3DFMT_A16B16G16R16F) {
        const uint16_t* p = reinterpret_cast<const uint16_t*>(row) + x * 4;
        rgb[0] = g_half[p[0]]; rgb[1] = g_half[p[1]]; rgb[2] = g_half[p[2]];
        return true;
      }
      if (fmt == D3DFMT_A8R8G8B8 || fmt == D3DFMT_X8R8G8B8) {
        const uint8_t* p = row + x * 4;
        rgb[0] = p[2] / 255.0f; rgb[1] = p[1] / 255.0f; rgb[2] = p[0] / 255.0f;
        return true;
      }
      return false;
    }

    void snapshot(uint32_t k) {
      if (!g_active || k >= Shots || (g_taken & (1u << k)))
        return;

      Eye& e = g_eyes[g_eye];
      bool msaa = e.desc.MultiSampleType != D3DMULTISAMPLE_NONE;
      LONG vw = e.view.right - e.view.left, vh = e.view.bottom - e.view.top;

      for (uint32_t b = 0; b < Bands; b++) {
        LONG y = e.view.top + LONG((uint64_t(vh) * (2 * b + 1)) / (2 * Bands)) - LONG(BandH / 2);
        y = std::clamp<LONG>(y, e.view.top, e.view.bottom - LONG(BandH));
        RECT src = { e.view.left, y, e.view.left + vw, y + LONG(BandH) };
        RECT dst = { 0, LONG(b * BandH), vw, LONG((b + 1) * BandH) };

        if (FAILED(g_device->StretchRect(e.scene.ptr(), &src, e.band.ptr(), &dst, D3DTEXF_NONE))) {
          fail(str::format("a band of the scene could not be ", msaa ? "resolved" : "copied"));
          return;
        }
      }

      if (FAILED(g_device->StretchRect(e.band.ptr(), nullptr, e.small[k].ptr(), nullptr, D3DTEXF_LINEAR))) {
        fail("the band picture could not be shrunk");
        return;
      }

      g_taken |= 1u << k;
    }

    template<uint32_t K>
    void __fastcall groupHook(void* accumulator, void* unused, uint32_t first, uint32_t last, uint32_t flag, int32_t which) {
      reinterpret_cast<RenderPassGroupT>(RenderPassGroupFn)(accumulator, unused, first, last, flag, which);

      if (g_active) {
        g_calls[K - 1]++;
        snapshot(K);
      }
    }

    void __fastcall updateHook(void* accumulator, void* unused, uint32_t flag) {
      bool measure = g_active && g_draws;
      g_inAlpha = measure;   // 05/12 v2: the draws inside are queried
      reinterpret_cast<UpdatePassesT>(UpdatePassesFn)(accumulator, unused, flag);
      g_inAlpha = false;

      if (g_active) {
        g_calls[3]++;
        snapshot(4);
        if (measure)
          g_drawSlots[g_eye][g_eyes[g_eye].slot].pending = true;
      }
    }

    bool prepare(Eye& e) {
      Com<IDirect3DSurface9> target;
      D3DSURFACE_DESC desc = { };
      D3DVIEWPORT9 vp = { };

      if (FAILED(g_device->GetRenderTarget(0, &target)) || !target || FAILED(target->GetDesc(&desc)) || FAILED(g_device->GetViewport(&vp)))
        return false;

      if (desc.Format != D3DFMT_A16B16G16R16F && desc.Format != D3DFMT_A8R8G8B8 && desc.Format != D3DFMT_X8R8G8B8) {
        fail(str::format("the scene's format ", uint32_t(desc.Format), " is not read by this diagnostic"));
        return false;
      }

      uint32_t vw = std::min<uint32_t>(vp.Width, desc.Width - std::min<uint32_t>(vp.X, desc.Width));
      uint32_t vh = std::min<uint32_t>(vp.Height, desc.Height - std::min<uint32_t>(vp.Y, desc.Height));

      if (vw < 64 || vh < 64)
        return false;

      bool remake = !e.band || e.desc.Format != desc.Format || e.w != vw || e.h != vh;

      if (remake) {
        uint32_t sw = std::max(4u, vw / Shrink), sh = Bands * BandH;
        e.band = nullptr;
        for (uint32_t k = 0; k < Shots; k++) {
          e.small[k] = nullptr;
          for (uint32_t r = 0; r < Ring; r++)
            e.sys[r][k] = nullptr;
        }
        for (uint32_t r = 0; r < Ring; r++)
          e.pending[r] = false;

        bool ok = SUCCEEDED(g_device->CreateRenderTarget(vw, sh, desc.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &e.band, nullptr));
        for (uint32_t k = 0; k < Shots && ok; k++) {
          ok = SUCCEEDED(g_device->CreateRenderTarget(sw, sh, desc.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &e.small[k], nullptr));
          for (uint32_t r = 0; r < Ring && ok; r++)
            ok = SUCCEEDED(g_device->CreateOffscreenPlainSurface(sw, sh, desc.Format, D3DPOOL_SYSTEMMEM, &e.sys[r][k], nullptr));
        }

        if (!ok) {
          fail("its small pictures could not be made");
          return false;
        }

        e.w = vw;
        e.h = vh;
        Logger::info(str::format("VR: Mask diag: eye ", g_eye, " scene ", desc.Width, "x", desc.Height, " format ", uint32_t(desc.Format),
          " multisample ", uint32_t(desc.MultiSampleType), ", viewport ", vp.X, ",", vp.Y, " ", vw, "x", vh, ": ", Bands, " bands of ", BandH,
          " rows sampled, shrunk to ", sw, "x", sh, " (", double(sw) * sh * 8 * Ring * Shots / 1048576.0, " MB read-back memory)"));
      }

      e.scene = target;
      e.desc = desc;
      e.view = { LONG(vp.X), LONG(vp.Y), LONG(vp.X + vw), LONG(vp.Y + vh) };
      return true;
    }

    // a ring slot's read-backs (one sample old: the GPU finished them long ago)
    void count(Eye& e, uint32_t r) {
      if (!e.pending[r])
        return;

      e.pending[r] = false;
      uint32_t taken = e.pendingTaken[r];

      if (!(taken & 1u))
        return;

      D3DLOCKED_RECT lr[Shots] = { };
      bool locked[Shots] = { };

      for (uint32_t k = 0; k < Shots; k++)
        if (taken & (1u << k))
          locked[k] = SUCCEEDED(e.sys[r][k]->LockRect(&lr[k], nullptr, D3DLOCK_READONLY));

      D3DSURFACE_DESC sd = { };
      e.sys[r][0]->GetDesc(&sd);
      // each step compares with the last snapshot taken before it (a group not called = no change)
      uint32_t prevOf[Shots] = { };
      uint32_t last = 0;
      for (uint32_t k = 1; k < Shots; k++) {
        prevOf[k] = last;
        if ((taken & (1u << k)) && locked[k])
          last = k;
      }

      auto luma = [] (const float c[3]) { return 0.299f * c[0] + 0.587f * c[1] + 0.114f * c[2]; };
      uint64_t pixels = 0;

      for (uint32_t y = 0; y < sd.Height; y++) {
        for (uint32_t x = 0; x < sd.Width; x++) {
          float c[Shots][3] = { };
          for (uint32_t k = 0; k < Shots; k++)
            if (locked[k] && (taken & (1u << k)))
              decode(lr[k], sd.Format, x, y, c[k]);

          auto judge = [&] (const float* o, const float* f, uint32_t idx) {
            float d = std::sqrt((f[0] - o[0]) * (f[0] - o[0]) + (f[1] - o[1]) * (f[1] - o[1]) + (f[2] - o[2]) * (f[2] - o[2]));
            if (!(d == d)) d = 1.0f;
            float change = d / std::max(std::max(luma(f), luma(o)), 0.02f);
            if (change > 0.065f) g_winC[idx]++;
            if (change > 0.25f)  g_winS[idx]++;
            if (d > 1.0e-4f)     g_winAny[idx]++;
          };

          for (uint32_t k = 1; k < Shots; k++)
            if ((taken & (1u << k)) && locked[k])
              judge(c[prevOf[k]], c[k], k - 1);

          judge(c[0], c[last], 5);
          pixels++;
        }
      }

      for (uint32_t k = 0; k < Shots; k++)
        if (locked[k])
          e.sys[r][k]->UnlockRect();

      g_winPixels += pixels;
      g_winEyes++;
      for (uint32_t i = 0; i < 5; i++)
        g_winCalls[i] += e.pendingCalls[r][i];
    }

    std::string pct(uint64_t n) {
      return g_winPixels ? str::format(double(n) * 100.0 / double(g_winPixels)) : std::string("-");
    }

    void logWindow() {
      auto now = std::chrono::steady_clock::now();
      if (std::chrono::duration<double>(now - g_winStart).count() < 5.0)
        return;

      double secs = std::chrono::duration<double>(now - g_winStart).count();
      g_winStart = now;

      if (!g_winEyes) {
        Logger::info(str::format("VR: Mask diag over ", secs, " s: no sampled eye (not in the world?)"));
        return;
      }

      static const char* names[6] = { "0x288-289 (+water refraction)", "0x28A-2AB", "0x2AC-2CE", "sorted alpha (UpdatePasses)",
                                      "0x2CF-2D7 (depth off)", "WHOLE (= item C's pair)" };
      std::string parts;
      for (uint32_t i = 0; i < 6; i++)
        parts += str::format(i ? " | " : "", names[i], " ", pct(g_winC[i]), " % (strong ", pct(g_winS[i]), ", any ", pct(g_winAny[i]), ")");

      Logger::info(str::format("VR: Mask diag over ", secs, " s, ", g_winEyes, " sampled eyes (1 frame in ", g_every, "), item C's change > 0.065 per group: ",
        parts, " | calls per sampled eye ", double(g_winCalls[0]) / g_winEyes, " ", double(g_winCalls[1]) / g_winEyes, " ",
        double(g_winCalls[2]) / g_winEyes, " ", double(g_winCalls[3]) / g_winEyes, " ", double(g_winCalls[4]) / g_winEyes,
        " | the game's thread ", g_winCpuMs / double(g_winEyes), " ms per sampled eye"));

      logDraws(secs);
      g_winEyes = g_winPixels = 0;
      std::fill(std::begin(g_winC), std::end(g_winC), 0);
      std::fill(std::begin(g_winS), std::end(g_winS), 0);
      std::fill(std::begin(g_winAny), std::end(g_winAny), 0);
      std::fill(std::begin(g_winCalls), std::end(g_winCalls), 0);
      g_winCpuMs = 0.0;
    }

  }


  void* g_vrPassGeometry = nullptr;


  bool vrMaskDiagInstallPassHook() {
    if (!g_drawSites) {
      for (uintptr_t site : RenderPassSites)
        if (VrGameMemory::redirectCall(site, RenderPassFn, reinterpret_cast<const void*>(&renderPassHook)))
          g_drawSites++;
    }

    g_passGeometryOn = g_drawSites > 0;
    Logger::info(str::format("VR: Actor vectors: the geometry of each pass the game draws kept while it draws (", g_drawSites,
      " of 9 calls to RenderPassImmediately 0x00B994F0 taken)"));
    return g_passGeometryOn;
  }


  void vrMaskDiagConfigure(bool on, uint32_t every) {
    g_every = std::max(1u, every);

    if (!on) {
      Logger::info("VR: Mask diag off (d3d9.vrMaskDiag)");
      return;
    }

    bool g1 = VrGameMemory::redirectCall(SiteG1, RenderPassGroupFn, reinterpret_cast<const void*>(&groupHook<1>));
    bool g2 = VrGameMemory::redirectCall(SiteG2, RenderPassGroupFn, reinterpret_cast<const void*>(&groupHook<2>));
    bool g3 = VrGameMemory::redirectCall(SiteG3, RenderPassGroupFn, reinterpret_cast<const void*>(&groupHook<3>));
    bool u  = VrGameMemory::redirectCall(SiteU,  UpdatePassesFn,    reinterpret_cast<const void*>(&updateHook));
    bool g5 = VrGameMemory::redirectCall(SiteG5, RenderPassGroupFn, reinterpret_cast<const void*>(&groupHook<5>));
    g_hooked = g1 || g2 || g3 || u || g5;

    // 05/12 v2: the draws of the sorted alpha passes (only with the UpdatePasses call taken; each site passes straight through
    // unless a sampled eye is inside those passes)
    if (u) {
      for (uintptr_t site : RenderPassSites)
        if (!g_drawSites || !g_passGeometryOn)   // (05/12 round 3: not again when the actor vectors took them)
          if (VrGameMemory::redirectCall(site, RenderPassFn, reinterpret_cast<const void*>(&renderPassHook)))
            g_drawSites++;
      g_draws = g_drawSites > 0;
      for (auto& eye : g_drawSlots)
        for (auto& slot : eye)
          slot.recs.resize(MaxDraws);
    }
    Logger::info(str::format("VR: Mask diag v2: the alpha passes' draws ", g_draws ? "measured" : "NOT measured", " (", g_drawSites,
      " of 9 calls to RenderPassImmediately 0x00B994F0 taken); lines 'VR: Mask diag draws' every 5 s"));
    g_on = g_hooked;
    buildHalf();
    g_winStart = std::chrono::steady_clock::now();

    Logger::info(str::format("VR: Mask diag (d3d9.vrMaskDiag, MEASURE ONLY, nothing drawn changes): one frame in ", g_every,
      " (d3d9.vrMaskDiagEvery); the post-resolve calls 0x00B65D0B ", g1 ? "taken" : "NOT found", ", 0x00B65D20 ", g2 ? "taken" : "NOT found",
      ", 0x00B65D35 ", g3 ? "taken" : "NOT found", ", 0x00B65D78 ", u ? "taken" : "NOT found", ", 0x00B65DA2 ", g5 ? "taken" : "NOT found",
      "; a line 'VR: Mask diag over' every 5 s"));
  }


  void vrMaskDiagSetDevice(IDirect3DDevice9* device) {
    g_device = device;
  }


  void vrMaskDiagSceneBegin(uint32_t eye) {
    g_active = false;

    // one eye per sampled frame, the eyes taken in turn (the cost of a sample is one eye's)
    if (!g_on || g_failed || !g_device || eye > 1 || (g_frame % g_every) != 0 || eye != uint32_t((g_frame / g_every) % 2))
      return;

    g_eye = eye;

    if (!prepare(g_eyes[eye]))
      return;

    g_taken = 0;
    std::fill(std::begin(g_calls), std::end(g_calls), 0);

    // 05/12 v2: this slot's draws from its last sample read before the slot is used again
    {
      Eye& e = g_eyes[eye];
      DrawSlot& ds = g_drawSlots[eye][e.slot];
      resolveDraws(ds);
      ds.used = 0;
      ds.overflow = 0;
      ds.eyePixels = uint64_t(e.view.right - e.view.left) * uint64_t(e.view.bottom - e.view.top)
                   * uint64_t(e.desc.MultiSampleType >= D3DMULTISAMPLE_2_SAMPLES ? uint32_t(e.desc.MultiSampleType) : 1u);
    }

    g_active = true;
    snapshot(0);
  }


  void vrMaskDiagSceneEnd(uint32_t eye) {
    if (eye > 1)
      return;

    if (g_active && g_eye == eye) {
      g_active = false;
      auto t0 = std::chrono::steady_clock::now();
      Eye& e = g_eyes[eye];
      uint32_t r = e.slot;
      e.slot = (e.slot + 1) % Ring;
      count(e, r);   // the sample taken Ring samples ago in this slot

      bool ok = true;
      for (uint32_t k = 0; k < Shots && ok; k++)
        if (g_taken & (1u << k))
          ok = SUCCEEDED(g_device->GetRenderTargetData(e.small[k].ptr(), e.sys[r][k].ptr()));

      if (!ok) {
        fail("a read-back could not be asked for");
      } else {
        e.pending[r] = true;
        e.pendingTaken[r] = g_taken;
        std::copy(std::begin(g_calls), std::end(g_calls), e.pendingCalls[r]);
      }

      g_winCpuMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      e.scene = nullptr;
    }

    if (eye == 1) {
      g_frame++;
      if (g_on && !g_failed)
        logWindow();
    }
  }

}
