#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "vr_gpu_pass.h"

#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  bool     g_vrGpuPassOn = false;
  uint64_t g_vrGpuPassCounts[4] = { };

  namespace {

    constexpr uint32_t Ring = 6, MaxMarks = 384, MaxLabels = 64, MaxDepth = 16, FrameEye = 2;

    struct Label {
      const char* name;
      bool        ours;
    };

    struct Mark {
      uint16_t label = 0;
      uint8_t  eye = FrameEye;
      uint64_t counts[4] = { };
    };

    struct Set {
      IDirect3DQuery9* q[MaxMarks] = { };
      Mark             m[MaxMarks];
      uint32_t         used = 0;
      bool             closed = false, overflow = false;
    };

    struct Sum {
      double   ms[3] = { };       // eye 0, eye 1, outside the eyes
      uint64_t n[3][4] = { };     // the same, the device's counts
      uint32_t frames[3] = { };   // frames the zone ran in (each eye / outside)
    };

    std::vector<Label> g_labels;
    Set                g_sets[Ring];
    Sum                g_sum[MaxLabels];
    uint32_t           g_frame = 0;
    bool               g_open = false, g_broken = false;
    IDirect3DDevice9*  g_device = nullptr;
    IDirect3DQuery9*   g_freqQuery = nullptr;
    UINT64             g_freq = 0;
    uint32_t           g_stack[MaxDepth] = { };
    uint32_t           g_depth = 0, g_eye = FrameEye, g_base = 0;
    double             g_eyeMs[2] = { }, g_frameMs = 0.0;
    uint32_t           g_frames = 0, g_missed = 0, g_overflows = 0, g_marksMost = 0;
    bool               g_winStarted = false;
    std::chrono::steady_clock::time_point g_winStart;

    uint32_t labelOf(const char* name, bool ours) {
      for (uint32_t i = 0; i < g_labels.size(); i++) {
        if (g_labels[i].name == name || !std::strcmp(g_labels[i].name, name))
          return i;
      }

      if (g_labels.size() >= MaxLabels)
        return 0;   // (never: the zones are a fixed list)

      g_labels.push_back({ name, ours });
      return uint32_t(g_labels.size() - 1);
    }

    uint32_t current() {
      return g_depth ? g_stack[g_depth - 1] : g_base;
    }

    void mark(uint32_t label) {
      if (!g_open || g_broken || !g_device)
        return;

      Set& s = g_sets[g_frame % Ring];

      if (s.used >= MaxMarks) {
        s.overflow = true;
        return;
      }

      uint32_t k = s.used;

      if (!s.q[k] && (FAILED(g_device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &s.q[k])) || !s.q[k])) {
        g_broken = true;
        Logger::warn("VR: GPU pass times: no timestamp query on this device: off");
        return;
      }

      s.m[k].label = uint16_t(label);
      s.m[k].eye = uint8_t(g_eye);
      std::memcpy(s.m[k].counts, g_vrGpuPassCounts, sizeof(s.m[k].counts));
      s.q[k]->Issue(D3DISSUE_END);
      s.used++;
    }

    void harvest(Set& s) {
      const uint32_t used = s.used;
      const bool closed = s.closed, overflow = s.overflow;
      s.used = 0;
      s.closed = false;
      s.overflow = false;

      if (!closed || used < 2 || !g_freq)
        return;

      if (overflow) {
        g_overflows++;
        return;
      }

      static UINT64 t[MaxMarks];

      for (uint32_t k = 0; k < used; k++) {
        if (s.q[k]->GetData(&t[k], sizeof(UINT64), 0) != S_OK) {
          g_missed++;
          return;
        }
      }

      const double toMs = 1000.0 / double(g_freq);
      bool ran[MaxLabels][3] = { };

      for (uint32_t k = 0; k + 1 < used; k++) {
        const Mark& a = s.m[k];
        const Mark& b = s.m[k + 1];
        const double ms = t[k + 1] >= t[k] ? double(t[k + 1] - t[k]) * toMs : 0.0;
        const uint32_t e = std::min<uint32_t>(a.eye, FrameEye);
        Sum& sum = g_sum[a.label];
        sum.ms[e] += ms;

        for (uint32_t c = 0; c < 4; c++)
          sum.n[e][c] += b.counts[c] - a.counts[c];

        ran[a.label][e] = true;

        if (e < 2)
          g_eyeMs[e] += ms;
      }

      for (uint32_t l = 0; l < MaxLabels; l++)
        for (uint32_t e = 0; e < 3; e++)
          g_sum[l].frames[e] += ran[l][e] ? 1u : 0u;

      g_frameMs += t[used - 1] >= t[0] ? double(t[used - 1] - t[0]) * toMs : 0.0;
      g_marksMost = std::max(g_marksMost, used);
      g_frames++;
    }

    std::string num(double v) {
      char text[32];
      std::snprintf(text, sizeof(text), "%.2f", v);
      return text;
    }

    void logWindow(double seconds) {
      const double f = std::max(1u, g_frames);

      struct Row { uint32_t label; double ms; };
      std::vector<Row> eyeRows, frameRows;

      for (uint32_t l = 0; l < g_labels.size(); l++) {
        const Sum& s = g_sum[l];
        const double eyeAvg = (s.ms[0] + s.ms[1]) / (2.0 * f);

        if (s.frames[0] || s.frames[1])
          eyeRows.push_back({ l, eyeAvg });

        if (s.frames[2])
          frameRows.push_back({ l, s.ms[2] / f });
      }

      std::sort(eyeRows.begin(), eyeRows.end(), [] (const Row& a, const Row& b) { return a.ms > b.ms; });
      std::sort(frameRows.begin(), frameRows.end(), [] (const Row& a, const Row& b) { return a.ms > b.ms; });

      const double eyeL = g_eyeMs[0] / f, eyeR = g_eyeMs[1] / f, eyeAvg = (eyeL + eyeR) * 0.5;
      std::string line = str::format("VR: Stats gpupass: win=", num(seconds), " frames=", g_frames, " missed=", g_missed, " overflow=", g_overflows,
        " marks_max=", g_marksMost, " eye_ms=", num(eyeAvg), " eye_l_ms=", num(eyeL), " eye_r_ms=", num(eyeR), " frame_ms=", num(g_frameMs / f),
        " | an eye (ms L|R, a frame an eye: draws rt clears copies; * ours):");

      double game = 0.0, ours = 0.0, unmarked = 0.0;
      uint64_t tot[4] = { };

      for (const Row& r : eyeRows) {
        const Sum& s = g_sum[r.label];
        const Label& lb = g_labels[r.label];
        double n[4];

        for (uint32_t c = 0; c < 4; c++) {
          n[c] = double(s.n[0][c] + s.n[1][c]) / (2.0 * f);
          tot[c] += s.n[0][c] + s.n[1][c];
        }

        line += str::format(" ", lb.ours ? "*" : "", lb.name, "=", num(r.ms), "(", num(s.ms[0] / f), "|", num(s.ms[1] / f), ") d", num(n[0]),
          " rt", num(n[1]), " c", num(n[2]), " s", num(n[3]), ";");

        if (!std::strcmp(lb.name, "eye_unmarked"))
          unmarked += r.ms;
        else if (lb.ours)
          ours += r.ms;
        else
          game += r.ms;
      }

      line += " | outside the eyes (ms a frame):";
      double outside = 0.0;

      for (const Row& r : frameRows) {
        const Sum& s = g_sum[r.label];
        const Label& lb = g_labels[r.label];
        line += str::format(" ", lb.ours ? "*" : "", lb.name, "=", num(r.ms), " d", num(double(s.n[2][0]) / f), " rt", num(double(s.n[2][1]) / f),
          " c", num(double(s.n[2][2]) / f), " s", num(double(s.n[2][3]) / f), ";");
        outside += r.ms;
      }

      Logger::info(line);

      // the summary: an eye's game passes / ours / unmarked, the top three, the counts an eye
      std::string top;

      for (uint32_t i = 0; i < eyeRows.size() && i < 3; i++)
        top += str::format(i ? "," : "", g_labels[eyeRows[i].label].name, ":", num(eyeRows[i].ms));

      Logger::info(str::format("VR: Stats gpupass_sum: win=", num(seconds), " frames=", g_frames, " eye_ms=", num(eyeAvg),
        " game_ms=", num(game), " ours_ms=", num(ours), " unmarked_ms=", num(unmarked), " unmarked_pct=", eyeAvg > 0.0 ? num(unmarked * 100.0 / eyeAvg) : std::string("-"),
        " outside_eyes_ms=", num(outside), " draws_eye=", num(double(tot[0]) / (2.0 * f)), " rt_sets_eye=", num(double(tot[1]) / (2.0 * f)),
        " clears_eye=", num(double(tot[2]) / (2.0 * f)), " copies_eye=", num(double(tot[3]) / (2.0 * f)), " top=", top));

      for (Sum& s : g_sum)
        s = Sum();

      g_eyeMs[0] = g_eyeMs[1] = g_frameMs = 0.0;
      g_frames = g_missed = g_overflows = g_marksMost = 0;
    }

  }


  void vrGpuPassConfigure(bool on) {
    g_vrGpuPassOn = on;
    Logger::info(on
      ? "VR: GPU pass times ON (gpupass1012, d3d9.vrGpuPassTimes, measure only): timestamps on the game's queue at the game's passes and ours, "
        "read 6 frames later (never waited for); lines 'VR: Stats gpupass' and 'VR: Stats gpupass_sum' every 5 s"
      : "VR: GPU pass times off (d3d9.vrGpuPassTimes False)");
  }


  void vrGpuPassFrameBegin(IDirect3DDevice9* device) {
    if (!g_vrGpuPassOn || g_broken || !device)
      return;

    if (!g_winStarted) {
      g_winStarted = true;
      g_winStart = std::chrono::steady_clock::now();
    }

    if (!g_freq) {
      if (!g_freqQuery) {
        if (FAILED(device->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &g_freqQuery)) || !g_freqQuery) {
          g_broken = true;
          Logger::warn("VR: GPU pass times: no timestamp frequency query on this device: off");
          return;
        }

        g_freqQuery->Issue(D3DISSUE_END);
      } else {
        UINT64 freq = 0;

        if (g_freqQuery->GetData(&freq, sizeof(freq), 0) == S_OK && freq)
          g_freq = freq;
      }
    }

    Set& s = g_sets[g_frame % Ring];

    if (g_open) {
      // the last frame never ended (no submit): its marks thrown away, the same set used again
      s.used = 0;
      s.closed = false;
      s.overflow = false;
    } else {
      harvest(s);   // what this set measured Ring frames ago
    }

    g_device = device;
    g_open = true;
    g_depth = 0;
    g_eye = FrameEye;
    g_base = labelOf("before_eyes", false);
    mark(g_base);

    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - g_winStart).count();

    if (seconds >= 5.0) {
      logWindow(seconds);
      g_winStart = std::chrono::steady_clock::now();
    }
  }


  void vrGpuPassFrameEnd() {
    if (!g_open)
      return;

    g_eye = FrameEye;
    g_depth = 0;
    g_base = labelOf("end", false);
    mark(g_base);
    g_sets[g_frame % Ring].closed = true;
    g_open = false;
    g_frame++;
  }


  void vrGpuPassEyeBegin(uint32_t eye) {
    if (!g_open)
      return;

    g_eye = std::min<uint32_t>(eye, FrameEye);
    g_depth = 0;
    g_base = labelOf("eye_unmarked", false);
    mark(g_base);
  }


  void vrGpuPassEyeEnd(uint32_t eye) {
    if (!g_open)
      return;

    g_eye = FrameEye;
    g_depth = 0;
    g_base = labelOf(eye == 0 ? "between_eyes" : "after_eyes", false);
    mark(g_base);
  }


  uint32_t vrGpuPassPush(const char* label, bool ours) {
    if (!g_open || g_broken || g_depth >= MaxDepth)
      return ~0u;

    const uint32_t id = labelOf(label, ours);
    g_stack[g_depth++] = id;
    mark(id);
    return g_depth;
  }


  void vrGpuPassPop(uint32_t token) {
    if (!g_open || token == 0 || token > g_depth)
      return;

    g_depth = token - 1;
    mark(current());
  }

}
