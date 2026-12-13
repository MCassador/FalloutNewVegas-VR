#pragma once

// 08/12 (eyefault0812, d3d9.vrEyeFaultDetect): the pure maths of the eye-fault recorder (no Vulkan, no DXVK; tested off the game by
// fnv-re\eyefault0812\core_test.cpp). Pictures are 256x256 per eye (the GPU's read-back), luminance 0..255.
//
// The stereo check: both eyes resampled into ONE grid of directions (tangents in the left eye's frame, the part both lenses see, the
// right eye's own rotation taken out), so that a point of the world is on the SAME row in both and to the right in the left eye by
// ipd / depth (>= 0). Each textured 8x8 tile of the right eye is searched for in the left one over rows -2..+2 and columns dMin..dMax:
// a sound pair matches with row 0 and a column >= 0 (disocclusions and transparencies leave a few tiles without a match). One eye from
// another lens, another time or another place makes many tiles match off their row, at a negative column, or nowhere.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace dxvk {
namespace vref {

  constexpr int Src = 256, Grid = 128, Tile = 8, Tiles = Grid / Tile, Small = 64;

  struct Lens { float l = -1.0f, r = 1.0f, t = 1.0f, b = -1.0f; };   // tangents: left < right, top > bottom (row 0 = top)
  struct Quat { float x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f; };

  inline Quat qConj(const Quat& q) { return { -q.x, -q.y, -q.z, q.w }; }

  inline Quat qMul(const Quat& a, const Quat& b) {
    return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
             a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
             a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
             a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
  }

  inline void qRotate(const Quat& q, const float v[3], float o[3]) {
    const float tx = 2.0f * (q.y * v[2] - q.z * v[1]), ty = 2.0f * (q.z * v[0] - q.x * v[2]), tz = 2.0f * (q.x * v[1] - q.y * v[0]);
    o[0] = v[0] + q.w * tx + (q.y * tz - q.z * ty);
    o[1] = v[1] + q.w * ty + (q.z * tx - q.x * tz);
    o[2] = v[2] + q.w * tz + (q.x * ty - q.y * tx);
  }

  /// the angle of a rotation (degrees)
  inline float qAngleDeg(const Quat& q) {
    const float w = std::min(1.0f, std::fabs(q.w));
    return 2.0f * std::acos(w) * 57.29578f;
  }

  inline uint8_t luma(const uint8_t* rgba) {
    return uint8_t((54u * rgba[0] + 183u * rgba[1] + 19u * rgba[2]) >> 8);
  }

  /// the 256x256 RGBA picture to luminance
  inline void toLuma(const uint8_t* rgba, uint8_t* out) {
    for (int i = 0; i < Src * Src; i++)
      out[i] = luma(rgba + size_t(i) * 4);
  }

  /// 256 -> 64 (4x4 box), luminance as float
  inline void toSmall(const uint8_t* lum, float* out) {
    for (int y = 0; y < Small; y++) {
      for (int x = 0; x < Small; x++) {
        uint32_t s = 0;
        for (int j = 0; j < 4; j++) {
          const uint8_t* p = lum + size_t(y * 4 + j) * Src + x * 4;
          s += p[0] + p[1] + p[2] + p[3];
        }
        out[y * Small + x] = float(s) * (1.0f / 16.0f);
      }
    }
  }

  inline float meanOf(const float* a, int n) {
    double s = 0.0;
    for (int i = 0; i < n; i++) s += a[i];
    return n ? float(s / n) : 0.0f;
  }

  inline float spreadOf(const float* a, int n) {
    const float m = meanOf(a, n);
    double s = 0.0;
    for (int i = 0; i < n; i++) s += std::fabs(a[i] - m);
    return n ? float(s / n) : 0.0f;
  }

  /// mean |a(x, y) - b(x + dx, y + dy)| over the 64x64 picture's inside (a border of `border` px left out; every `step`th px)
  inline float diffAt(const float* a, const float* b, int dx, int dy, int border, int step = 1) {
    double s = 0.0;
    int n = 0;
    for (int y = border; y < Small - border; y += step) {
      const int yb = y + dy;
      if (yb < 0 || yb >= Small) continue;
      for (int x = border; x < Small - border; x += step) {
        const int xb = x + dx;
        if (xb < 0 || xb >= Small) continue;
        s += std::fabs(a[y * Small + x] - b[yb * Small + xb]);
        n++;
      }
    }
    return n ? float(s / n) : 255.0f;
  }

  /// the shift of b against a (64 px) within +-range that makes them most alike: dx / dy, the difference there and unshifted
  inline void bestShift(const float* a, const float* b, int range, int& dx, int& dy, float& diff, float& diff0, int step = 1) {
    diff0 = diffAt(a, b, 0, 0, range, step);
    diff = diff0;
    dx = dy = 0;
    for (int y = -range; y <= range; y++) {
      for (int x = -range; x <= range; x++) {
        if (!x && !y) continue;
        const float d = diffAt(a, b, x, y, range, step);
        if (d < diff - 0.05f) { diff = d; dx = x; dy = y; }
      }
    }
  }

  // ---- the rectified grid ----------------------------------------------------------------------------------------------------
  struct RectMap {
    bool  valid = false;
    float key[12] = { };
    float tanPerPx = 0.0f;
    float ox0 = 0.0f, ox1 = 0.0f, oy0 = 0.0f, oy1 = 0.0f;   // the grid's tangents (the left eye's frame)
    float lx[Grid * Grid], ly[Grid * Grid], rx[Grid * Grid], ry[Grid * Grid];   // source px (256) of each grid px
  };

  inline void tanOf(const Quat& q, float tx, float ty, float& ox, float& oy, bool& front) {
    const float v[3] = { tx, ty, -1.0f };
    float o[3];
    qRotate(q, v, o);
    front = o[2] < -1e-3f;
    ox = front ? o[0] / -o[2] : 0.0f;
    oy = front ? o[1] / -o[2] : 0.0f;
  }

  /// \p rightToLeft turns the right eye's directions into the left eye's frame (conj(qL) * qR). False: no common part
  inline bool buildMap(RectMap& m, const Lens& L, const Lens& R, const Quat& rightToLeft) {
    const float key[12] = { L.l, L.r, L.t, L.b, R.l, R.r, R.t, R.b, rightToLeft.x, rightToLeft.y, rightToLeft.z, rightToLeft.w };
    bool same = m.valid;
    for (int i = 0; i < 12 && same; i++)
      same = std::fabs(key[i] - m.key[i]) < 1e-4f;
    if (same)
      return true;

    std::memcpy(m.key, key, sizeof(key));
    m.valid = false;

    if (!(L.r - L.l > 0.05f) || !(L.t - L.b > 0.05f) || !(R.r - R.l > 0.05f) || !(R.t - R.b > 0.05f))
      return false;

    // the right lens' edges seen from the left eye (their middles)
    float x0, y0, x1, y1, tmp;
    bool f0, f1, f2, f3;
    tanOf(rightToLeft, R.l, 0.5f * (R.t + R.b), x0, tmp, f0);
    tanOf(rightToLeft, R.r, 0.5f * (R.t + R.b), x1, tmp, f1);
    tanOf(rightToLeft, 0.5f * (R.l + R.r), R.b, tmp, y0, f2);
    tanOf(rightToLeft, 0.5f * (R.l + R.r), R.t, tmp, y1, f3);
    if (!f0 || !f1 || !f2 || !f3)
      return false;

    float ox0 = std::max(L.l, x0), ox1 = std::min(L.r, x1), oy0 = std::max(L.b, y0), oy1 = std::min(L.t, y1);
    const float mx = 0.03f * (ox1 - ox0), my = 0.03f * (oy1 - oy0);
    ox0 += mx; ox1 -= mx; oy0 += my; oy1 -= my;
    if (ox1 - ox0 < 0.2f || oy1 - oy0 < 0.2f)
      return false;

    m.ox0 = ox0; m.ox1 = ox1; m.oy0 = oy0; m.oy1 = oy1;
    m.tanPerPx = (ox1 - ox0) / float(Grid);
    const Quat leftToRight = qConj(rightToLeft);

    for (int j = 0; j < Grid; j++) {
      const float ty = oy1 - (float(j) + 0.5f) / float(Grid) * (oy1 - oy0);
      for (int i = 0; i < Grid; i++) {
        const float tx = ox0 + (float(i) + 0.5f) / float(Grid) * (ox1 - ox0);
        const int k = j * Grid + i;
        m.lx[k] = (tx - L.l) / (L.r - L.l) * float(Src) - 0.5f;
        m.ly[k] = (L.t - ty) / (L.t - L.b) * float(Src) - 0.5f;
        float rxT, ryT;
        bool front;
        tanOf(leftToRight, tx, ty, rxT, ryT, front);
        m.rx[k] = front ? (rxT - R.l) / (R.r - R.l) * float(Src) - 0.5f : -1000.0f;
        m.ry[k] = front ? (R.t - ryT) / (R.t - R.b) * float(Src) - 0.5f : -1000.0f;
      }
    }

    m.valid = true;
    return true;
  }

  inline uint8_t sample(const uint8_t* lum, float x, float y) {
    x = std::min(std::max(x, 0.0f), float(Src - 1));
    y = std::min(std::max(y, 0.0f), float(Src - 1));
    const int x0 = std::min(int(x), Src - 2), y0 = std::min(int(y), Src - 2);
    const float fx = x - float(x0), fy = y - float(y0);
    const uint8_t* p = lum + size_t(y0) * Src + x0;
    const float a = p[0] + (float(p[1]) - p[0]) * fx;
    const float b = p[Src] + (float(p[Src + 1]) - p[Src]) * fx;
    return uint8_t(std::min(255.0f, std::max(0.0f, a + (b - a) * fy + 0.5f)));
  }

  inline void rectify(const uint8_t* lum, const float* xs, const float* ys, uint8_t* out) {
    for (int k = 0; k < Grid * Grid; k++)
      out[k] = sample(lum, xs[k], ys[k]);
  }

  // ---- the stereo search ------------------------------------------------------------------------------------------------------
  inline uint32_t sad8x8(const uint8_t* tile /* 64 bytes, packed */, const uint8_t* b, int stride) {
#if defined(__SSE2__)
    __m128i acc = _mm_setzero_si128();
    for (int r = 0; r < 8; r += 2) {
      const __m128i x = _mm_loadu_si128(reinterpret_cast<const __m128i*>(tile + r * 8));
      const __m128i y = _mm_unpacklo_epi64(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(b + r * stride)),
                                           _mm_loadl_epi64(reinterpret_cast<const __m128i*>(b + (r + 1) * stride)));
      acc = _mm_add_epi64(acc, _mm_sad_epu8(x, y));
    }
    return uint32_t(_mm_cvtsi128_si32(acc)) + uint32_t(_mm_cvtsi128_si32(_mm_srli_si128(acc, 8)));
#else
    uint32_t s = 0;
    for (int r = 0; r < 8; r++)
      for (int c = 0; c < 8; c++)
        s += uint32_t(std::abs(int(tile[r * 8 + c]) - int(b[r * stride + c])));
    return s;
#endif
  }

  struct StereoOut {
    int   tiles = 0, textured = 0;
    int   vert = 0, neg = 0, bad = 0;         // tiles: matched off their row / at a negative column / nowhere
    int   nearT = 0;                          // tiles matched only far to the right (an object a few cm from the eyes: hands, the gun)
    float lumOff = 0.0f;                      // left - right brightness of the matched tiles (median; a lit / tinted eye)
    float lumAll = 0.0f;                      // left - right brightness of the grid at the same places (near tiles left out)
    float vfrac = 0.0f, negfrac = 0.0f, badfrac = 0.0f;
    float resMed = 0.0f;                      // the matches' mean |difference| (0..255), median of the textured tiles
    float relMed = 0.0f;                      // the same over the tile's own spread (0 = same, ~1 = unrelated)
    float vMed = 0.0f, dMed = 0.0f;           // the textured tiles' row / column of their best match (median)
    float vMean = 0.0f;                       // the mean row of the tiles matched off their row (signed)
    int   dMin = 0, dMax = 0;
  };

  constexpr float TextureMin = 3.0f;     // a tile's mean |p - mean| below this is not searched (sky, black, flat walls)
  constexpr float ClearFactor = 1.25f;   // "clearly better": the other choice's cost over this x the best's + 1 per px
  constexpr float BadAbs = 9.0f, BadRel = 0.6f;
  constexpr int   NearExtra = 90;        // the second search of an unmatched tile: up to this many columns further (rows -1..+1; ~5 cm)

  inline float medianOf(float* v, int n) {
    if (n <= 0) return 0.0f;
    std::nth_element(v, v + n / 2, v + n);
    return v[n / 2];
  }

  /// rows -vRange..+vRange, columns dMin..dMax (grid px; + = the tile further right in the LEFT eye); \p flags (Tiles * Tiles, may be
  /// null): 0 skipped, 1 good, 2 off its row, 3 negative column, 4 no match, 5 near (matched only far right: left out of the fractions)
  inline void stereo(const uint8_t* L, const uint8_t* R, int dMin, int dMax, int vRange, StereoOut& o, uint8_t* flags = nullptr) {
    o = StereoOut();
    o.dMin = dMin; o.dMax = dMax;
    float res[Tiles * Tiles], rel[Tiles * Tiles], vs[Tiles * Tiles], ds[Tiles * Tiles], offs[Tiles * Tiles];
    double vSum = 0.0, allSum = 0.0;
    int offN = 0, allN = 0;
    uint8_t tile[64];

    for (int ty = 0; ty < Tiles; ty++) {
      for (int tx = 0; tx < Tiles; tx++) {
        const int x0 = tx * Tile, y0 = ty * Tile, ti = ty * Tiles + tx;
        if (flags) flags[ti] = 0;
        o.tiles++;
        uint32_t sum = 0;
        for (int r = 0; r < 8; r++) {
          std::memcpy(tile + r * 8, R + size_t(y0 + r) * Grid + x0, 8);
          for (int c = 0; c < 8; c++) sum += tile[r * 8 + c];
        }
        const float mean = float(sum) / 64.0f;
        float mad = 0.0f;
        for (int i = 0; i < 64; i++) mad += std::fabs(float(tile[i]) - mean);
        mad /= 64.0f;
        // the left eye's same place (its brightness against this tile's; near tiles taken out below)
        uint32_t sameSum = 0;
        for (int r = 0; r < 8; r++)
          for (int c = 0; c < 8; c++) sameSum += L[size_t(y0 + r) * Grid + x0 + c];
        const float sameDiff = float(sameSum) / 64.0f - mean;
        if (mad < TextureMin) {
          allSum += sameDiff; allN++;
          continue;
        }

        uint32_t best = UINT32_MAX, best0 = UINT32_MAX, bestPos = UINT32_MAX;
        int bv = 0, bd = 0, cand = 0;
        for (int v = -vRange; v <= vRange; v++) {
          const int yy = y0 + v;
          if (yy < 0 || yy + 8 > Grid) continue;
          for (int d = dMin; d <= dMax; d++) {
            const int xx = x0 + d;
            if (xx < 0 || xx + 8 > Grid) continue;
            const uint32_t c = sad8x8(tile, L + size_t(yy) * Grid + xx, Grid);
            cand++;
            if (c < best || (c == best && (std::abs(v) < std::abs(bv) || (v == bv && std::abs(d) < std::abs(bd))))) { best = c; bv = v; bd = d; }
            if (v == 0 && c < best0) best0 = c;
            if (d >= 0 && c < bestPos) bestPos = c;
          }
        }
        if (cand < 8 || best == UINT32_MAX)
          continue;

        const float b = float(best) / 64.0f;
        const float clear = b * ClearFactor + 1.0f;
        const float badAt = std::max(BadAbs, BadRel * mad);
        uint8_t f = 1;
        if (b > badAt) {
          // an object a few cm from the eyes (the hands, the gun, a scope) is much further right in the left eye: searched there
          uint32_t nearBest = UINT32_MAX;
          for (int v = -1; v <= 1; v++) {
            const int yy = y0 + v;
            if (yy < 0 || yy + 8 > Grid) continue;
            for (int d = dMax + 1; d <= dMax + NearExtra; d++) {
              const int xx = x0 + d;
              if (xx + 8 > Grid) break;
              nearBest = std::min(nearBest, sad8x8(tile, L + size_t(yy) * Grid + xx, Grid));
            }
          }
          if (nearBest != UINT32_MAX && float(nearBest) / 64.0f <= badAt) {
            if (flags) flags[ti] = 5;
            o.nearT++;
            continue;
          }
          f = 4; o.bad++;
        } else if (bv != 0 && best0 != UINT32_MAX && float(best0) / 64.0f > clear) {
          f = 2; o.vert++; vSum += bv;
        } else if (bd <= -2 && bestPos != UINT32_MAX && float(bestPos) / 64.0f > clear) {
          f = 3; o.neg++;
        }
        if (flags) flags[ti] = f;
        allSum += sameDiff; allN++;
        if (f != 4) {
          uint32_t at = 0;
          const int yy = y0 + bv, xx = x0 + bd;
          for (int r = 0; r < 8; r++)
            for (int c = 0; c < 8; c++) at += L[size_t(yy + r) * Grid + xx + c];
          offs[offN++] = float(at) / 64.0f - mean;
        }
        res[o.textured] = b;
        rel[o.textured] = b / std::max(mad, 1.0f);
        vs[o.textured] = float(bv);
        ds[o.textured] = float(bd);
        o.textured++;
      }
    }

    if (o.textured) {
      o.vfrac = float(o.vert) / float(o.textured);
      o.negfrac = float(o.neg) / float(o.textured);
      o.badfrac = float(o.bad) / float(o.textured);
      o.resMed = medianOf(res, o.textured);
      o.relMed = medianOf(rel, o.textured);
      o.vMed = medianOf(vs, o.textured);
      o.dMed = medianOf(ds, o.textured);
      o.vMean = o.vert ? float(vSum / o.vert) : 0.0f;
    }
    o.lumOff = offN ? medianOf(offs, offN) : 0.0f;
    o.lumAll = allN ? float(allSum / allN) : 0.0f;
  }

}
}
