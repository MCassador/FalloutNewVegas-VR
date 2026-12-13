#pragma once

// 08/12 (eyeq0812, d3d9.vrEyeQuality): the per-eye picture measures of vr_eye_quality.cpp (READ ONLY; plain C++, no Vulkan: tested on
// synthetic pictures by fnv-re\eyeq0812\core_test.cpp). Every picture shown is read per eye as two 256x256 tiles:
//   c - the eye's central half (W/2 x H/2 output px) shrunk to 256x256 (~4 output px a tile px): the shift against the same eye's picture before
//   n - the eye's centre at its own pixels (256x256 output px): sharpness (mean |Laplacian|) and the doubled edges (ghost)
// Shift: a 64x64 phase correlation (the tile averaged 4x4, Hann window) gives the coarse shift and the second peak; a joint SSD block search
// (the 20 most textured 16x16 blocks, +-3 px round the coarse shift, a parabola through the best) the sub-pixel one. Convention: the picture's
// content moved by +s (cur(x) = prev(x - s)), x right, y down.

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <vector>

namespace veqc {

  constexpr int T = 256;   // the tiles' size
  constexpr int C = 64;    // the coarse grid
  using cf = std::complex<float>;

  struct Fft64 {
    cf  tw[C / 2];
    int rev[C];
    Fft64() {
      for (int k = 0; k < C / 2; k++)
        tw[k] = std::polar(1.0f, float(-2.0 * 3.14159265358979 * k / C));
      int bits = 0;
      while ((1 << bits) < C) bits++;
      for (int i = 0; i < C; i++) {
        int r = 0;
        for (int b = 0; b < bits; b++)
          if (i & (1 << b)) r |= 1 << (bits - 1 - b);
        rev[i] = r;
      }
    }
    void run(cf* a, bool inv) const {
      for (int i = 0; i < C; i++)
        if (i < rev[i]) std::swap(a[i], a[rev[i]]);
      for (int len = 2; len <= C; len <<= 1) {
        const int half = len >> 1, step = C / len;
        for (int i = 0; i < C; i += len)
          for (int j = 0; j < half; j++) {
            // (by hand: std::complex's operator* checks for NaN / inf through a slow call without -ffast-math)
            const float wr = tw[j * step].real(), wi = inv ? -tw[j * step].imag() : tw[j * step].imag();
            const float br = a[i + j + half].real(), bi = a[i + j + half].imag();
            const float vr = br * wr - bi * wi, vi = br * wi + bi * wr;
            const float ur = a[i + j].real(), ui = a[i + j].imag();
            a[i + j] = cf(ur + vr, ui + vi);
            a[i + j + half] = cf(ur - vr, ui - vi);
          }
      }
    }
    void run2(cf* a, bool inv) const {
      for (int y = 0; y < C; y++)
        run(a + y * C, inv);
      cf col[C];
      for (int x = 0; x < C; x++) {
        for (int y = 0; y < C; y++) col[y] = a[y * C + x];
        run(col, inv);
        for (int y = 0; y < C; y++) a[y * C + x] = col[y];
      }
    }
  };

  inline const Fft64& fft() {
    static const Fft64 f;
    return f;
  }

  struct Pic {
    float c[T * T];       // the central half, luma 0..255
    float n[T * T];       // the centre at its own pixels, luma 0..255
    float lap[T * T];     // n's Laplacian (0 on the border)
    cf    f[C * C];       // c's coarse grid spectrum (windowed, mean removed)
    float sharp = 0.0f;   // mean |Laplacian| of n's middle 192x192
    float cTex = 0.0f;    // c's mean |gradient| (a flat picture: no shift measured)
  };

  /// RGBA8 (R G B A bytes) to luma
  inline void toLuma(const uint8_t* rgba, float* out, int count) {
    for (int i = 0; i < count; i++)
      out[i] = 0.299f * rgba[i * 4 + 0] + 0.587f * rgba[i * 4 + 1] + 0.114f * rgba[i * 4 + 2];
  }

  inline void prepare(Pic& p) {
    // the coarse grid
    static float hann[C];
    static bool hannMade = false;
    if (!hannMade) {
      for (int i = 0; i < C; i++) hann[i] = 0.5f - 0.5f * std::cos(2.0f * 3.14159265f * (i + 0.5f) / C);
      hannMade = true;
    }
    float g[C * C];
    double mean = 0.0;
    for (int y = 0; y < C; y++)
      for (int x = 0; x < C; x++) {
        float s = 0.0f;
        for (int v = 0; v < 4; v++) {
          const float* row = p.c + (y * 4 + v) * T + x * 4;
          s += row[0] + row[1] + row[2] + row[3];
        }
        g[y * C + x] = s * (1.0f / 16.0f);
        mean += g[y * C + x];
      }
    mean /= double(C * C);
    for (int y = 0; y < C; y++)
      for (int x = 0; x < C; x++)
        p.f[y * C + x] = cf((g[y * C + x] - float(mean)) * hann[x] * hann[y], 0.0f);
    fft().run2(p.f, false);

    double tex = 0.0;
    for (int y = 1; y < T - 1; y += 2)
      for (int x = 1; x < T - 1; x += 2)
        tex += std::fabs(p.c[y * T + x + 1] - p.c[y * T + x - 1]) + std::fabs(p.c[(y + 1) * T + x] - p.c[(y - 1) * T + x]);
    p.cTex = float(tex / double(((T - 2) / 2) * ((T - 2) / 2)) * 0.5);

    // the Laplacian of the centre
    std::memset(p.lap, 0, sizeof(p.lap));
    for (int y = 1; y < T - 1; y++)
      for (int x = 1; x < T - 1; x++) {
        const float* r = p.n + y * T + x;
        p.lap[y * T + x] = 4.0f * r[0] - r[-1] - r[1] - r[-T] - r[T];
      }
    double s = 0.0;
    for (int y = 32; y < T - 32; y++)
      for (int x = 32; x < T - 32; x++)
        s += std::fabs(p.lap[y * T + x]);
    p.sharp = float(s / double((T - 64) * (T - 64)));
  }

  struct Shift {
    bool  ok = false, fine = false;
    float x = 0.0f, y = 0.0f;       // tile px (256 of the central half)
    float peak = 0.0f, pk2 = 0.0f;  // the coarse correlation's peak and its second peak / the peak
    int   blocks = 0;
  };

  inline void shiftBetween(const Pic& prev, const Pic& cur, Shift& out) {
    out = Shift();
    if (prev.cTex < 0.5f || cur.cTex < 0.5f)
      return;
    // coarse: phase correlation
    static cf x[C * C];   // (one worker thread calls it)
    for (int i = 0; i < C * C; i++) {
      const float ar = cur.f[i].real(), ai = cur.f[i].imag(), br = prev.f[i].real(), bi = -prev.f[i].imag();
      const float vr = ar * br - ai * bi, vi = ar * bi + ai * br;
      const float m = std::sqrt(vr * vr + vi * vi);
      x[i] = m > 1e-6f ? cf(vr / m, vi / m) : cf(0.0f, 0.0f);
    }
    fft().run2(x, true);
    int bx = 0, by = 0;
    float best = -1e30f;
    for (int i = 0; i < C * C; i++)
      if (x[i].real() > best) { best = x[i].real(); bx = i % C; by = i / C; }
    const float norm = 1.0f / float(C * C);
    out.peak = best * norm;
    float second = 0.0f;
    for (int y = 0; y < C; y++)
      for (int xx = 0; xx < C; xx++) {
        int ddx = std::abs(xx - bx), ddy = std::abs(y - by);
        ddx = std::min(ddx, C - ddx);
        ddy = std::min(ddy, C - ddy);
        if (ddx <= 2 && ddy <= 2) continue;
        second = std::max(second, x[y * C + xx].real());
      }
    out.pk2 = best > 0.0f ? std::max(0.0f, second) / best : 0.0f;
    auto at = [&] (int xx, int yy) { return x[((yy + C) % C) * C + ((xx + C) % C)].real(); };
    auto para = [] (float a, float b, float c) { const float d = a - 2.0f * b + c; return std::fabs(d) > 1e-9f ? std::clamp(0.5f * (a - c) / d, -0.5f, 0.5f) : 0.0f; };
    float cx = float(bx > C / 2 ? bx - C : bx) + para(at(bx - 1, by), at(bx, by), at(bx + 1, by));
    float cy = float(by > C / 2 ? by - C : by) + para(at(bx, by - 1), at(bx, by), at(bx, by + 1));
    if (out.peak < 0.03f)
      return;   // (no match: a cut, a flat picture)
    out.ok = true;
    out.x = cx * 4.0f;
    out.y = cy * 4.0f;

    // fine: joint SSD of the most textured blocks round the coarse shift
    const int sx = int(std::lround(out.x)), sy = int(std::lround(out.y));
    constexpr int B = 16, R = 3, NB = 20;
    struct Blk { int x, y; float e; };
    Blk cand[(T / B) * (T / B)];
    int nc = 0;
    for (int by2 = B; by2 + B <= T - B; by2 += B)
      for (int bx2 = B; bx2 + B <= T - B; bx2 += B) {
        // the prev block's window must stay inside
        const int px0 = bx2 - sx - R, py0 = by2 - sy - R;
        if (px0 < 0 || py0 < 0 || px0 + B + 2 * R > T || py0 + B + 2 * R > T)
          continue;
        float e = 0.0f;
        for (int v = 0; v < B; v += 2)
          for (int u = 0; u < B; u += 2) {
            const float* q = cur.c + (by2 + v) * T + bx2 + u;
            e += std::fabs(q[1] - q[0]) + std::fabs(q[T] - q[0]);
          }
        cand[nc++] = { bx2, by2, e };
      }
    if (nc < 4)
      return;
    const int nb = std::min(nc, NB);
    std::partial_sort(cand, cand + nb, cand + nc, [] (const Blk& a, const Blk& b) { return a.e > b.e; });
    if (cand[nb - 1].e < 64.0f * 2.0f)   // (an average |step| under 2 luma: too flat to trust the fine search)
      return;
    float E[2 * R + 1][2 * R + 1] = { };
    for (int k = 0; k < nb; k++) {
      const Blk& b = cand[k];
      for (int dy = -R; dy <= R; dy++)
        for (int dx = -R; dx <= R; dx++) {
          float e = 0.0f;
          for (int v = 0; v < B; v++) {
            const float* q = cur.c + (b.y + v) * T + b.x;
            const float* p = prev.c + (b.y + v - sy - dy) * T + b.x - sx - dx;
            float e0 = 0.0f, e1 = 0.0f, e2 = 0.0f, e3 = 0.0f;   // (four sums: the adds vectorise without -ffast-math)
            for (int u = 0; u < B; u += 4) {
              const float d0 = q[u] - p[u], d1 = q[u + 1] - p[u + 1], d2 = q[u + 2] - p[u + 2], d3 = q[u + 3] - p[u + 3];
              e0 += d0 * d0; e1 += d1 * d1; e2 += d2 * d2; e3 += d3 * d3;
            }
            e += (e0 + e1) + (e2 + e3);
          }
          E[dy + R][dx + R] += e;
        }
    }
    int mx = 0, my = 0;
    float me = 1e30f;
    for (int dy = -R; dy <= R; dy++)
      for (int dx = -R; dx <= R; dx++)
        if (E[dy + R][dx + R] < me) { me = E[dy + R][dx + R]; mx = dx; my = dy; }
    float fx = float(mx), fy = float(my);
    if (mx > -R && mx < R) fx += para(E[my + R][mx + R - 1], E[my + R][mx + R], E[my + R][mx + R + 1]);
    if (my > -R && my < R) fy += para(E[my + R - 1][mx + R], E[my + R][mx + R], E[my + R + 1][mx + R]);
    out.x = float(sx) + fx;
    out.y = float(sy) + fy;
    out.fine = true;
    out.blocks = nb;
  }

  /// Doubled edges: the Laplacian's normalised autocorrelation at 3..16 px along x, y and the motion (ux uy, a unit vector or 0); the
  /// highest (a sound picture ~0.0-0.15, an edge copied at that offset with weight a: ~a(1-a)/(a^2+(1-a)^2), 0.3 -> 0.36)
  inline float ghost(const Pic& p, float ux, float uy, int* offX = nullptr, int* offY = nullptr) {
    float dirf[3][2] = { { 1.0f, 0.0f }, { 0.0f, 1.0f }, { ux, uy } };
    const int nd = (ux * ux + uy * uy > 0.25f) ? 3 : 2;
    float best = 0.0f;
    int bdx = 0, bdy = 0;
    constexpr int A = 64, Z = T - 64;   // the middle 128x128
    double a2 = 0.0;
    for (int y = A; y < Z; y += 2)
      for (int x = A; x < Z; x++)
        a2 += double(p.lap[y * T + x]) * p.lap[y * T + x];
    for (int d = 0; d < nd; d++) {
      int lastX = 1 << 20, lastY = 1 << 20;
      for (int k = 3; k <= 16; k++) {
        const int dx = int(std::lround(dirf[d][0] * k)), dy = int(std::lround(dirf[d][1] * k));
        if ((dx == lastX && dy == lastY) || (dx == 0 && dy == 0)) continue;
        lastX = dx; lastY = dy;
        double num = 0.0;
        for (int y = A; y < Z; y += 2) {   // (every 2nd row: half the cost, the same answer within ~0.01)
          const float* r0 = p.lap + y * T;
          const float* r1 = p.lap + (y + dy) * T + dx;
          float n0 = 0.0f, n1 = 0.0f, n2 = 0.0f, n3 = 0.0f;
          for (int x = A; x < Z; x += 4) {
            n0 += r0[x] * r1[x]; n1 += r0[x + 1] * r1[x + 1]; n2 += r0[x + 2] * r1[x + 2]; n3 += r0[x + 3] * r1[x + 3];
          }
          num += double((n0 + n1) + (n2 + n3));
        }
        const double den = a2;   // (the shifted window's energy ~ the base's: the same picture)
        const float r = den > 1e-6 ? float(num / den) : 0.0f;
        if (r > best) { best = r; bdx = dx; bdy = dy; }
      }
    }
    if (offX) *offX = bdx;
    if (offY) *offY = bdy;
    return best;
  }

  struct Lens { float l = 0.0f, r = 0.0f, t = 0.0f, b = 0.0f; };   // tangents: left (< 0) right, up (> 0) down

  inline void rotate(const float q[4], const float v[3], float o[3]) {   // q = x y z w
    const float tx = 2.0f * (q[1] * v[2] - q[2] * v[1]);
    const float ty = 2.0f * (q[2] * v[0] - q[0] * v[2]);
    const float tz = 2.0f * (q[0] * v[1] - q[1] * v[0]);
    o[0] = v[0] + q[3] * tx + (q[1] * tz - q[2] * ty);
    o[1] = v[1] + q[3] * ty + (q[2] * tx - q[0] * tz);
    o[2] = v[2] + q[3] * tz + (q[0] * ty - q[1] * tx);
  }

  /// Where a far world point at the centre of picture 0 lands in picture 1 (output px, x right y down), from the two pictures' eye
  /// orientations (OpenXR: -Z forward, +Y up) and lenses; false: behind
  inline bool predictShift(const float q0[4], const Lens& l0, const float q1[4], const Lens& l1, float W, float H, float& dx, float& dy) {
    if (l0.r <= l0.l || l0.t <= l0.b || l1.r <= l1.l || l1.t <= l1.b)
      return false;
    const float d[3] = { 0.5f * (l0.l + l0.r), 0.5f * (l0.t + l0.b), -1.0f };
    float w[3], o[3];
    rotate(q0, d, w);
    const float qi[4] = { -q1[0], -q1[1], -q1[2], q1[3] };
    rotate(qi, w, o);
    if (o[2] > -1e-3f)
      return false;
    const float ux = o[0] / -o[2], uy = o[1] / -o[2];
    dx = (ux - l1.l) / (l1.r - l1.l) * W - 0.5f * W;
    dy = (l1.t - uy) / (l1.t - l1.b) * H - 0.5f * H;
    return std::isfinite(dx) && std::isfinite(dy);
  }

}
