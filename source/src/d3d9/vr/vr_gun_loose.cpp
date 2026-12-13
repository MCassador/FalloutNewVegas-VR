// Lógica adaptada de cyberpunk-vr-port, Copyright (c) 2026 dariulone, licença MIT
// (https://github.com/dariulone/cyberpunk-vr-port, commit 50d005d9b: rust/crates/cvr-physhands/src/loose_body.rs -- o corpo rígido solto,
// seus passos, contatos, sondas e o deitar; rust/crates/cvr-ffi/src/mechanics/gun_flight.rs -- a velocidade de soltura, pegar de volta e a
// volta ao coldre). Traduzido de Rust para C++ para o FNVVR (GPL-3; a MIT é compatível). Aviso MIT original, mantido como pede a licença:
//
//   MIT License
//
//   Copyright (c) 2026 dariulone
//
//   Permission is hereby granted, free of charge, to any person obtaining a copy
//   of this software and associated documentation files (the "Software"), to deal
//   in the Software without restriction, including without limitation the rights
//   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
//   copies of the Software, and to permit persons to whom the Software is
//   furnished to do so, subject to the following conditions:
//
//   The above copyright notice and this permission notice shall be included in all
//   copies or substantial portions of the Software.
//
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
//   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
//   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
//   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
//   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
//   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
//   SOFTWARE.
//
// 07/12 (armasolta0712): a arma de fogo solta da mão com física própria, pegar no ar, volta ao coldre. Ver vr_gun_loose.h.
// O que NÃO veio do CPVR (fica para depois, a pedido): o giro no guarda-mato (anel do indicador) e o apoio nas mãos (esferas da mão, sono).
// Diferenças: o mundo responde só a raios do TES pick (vr_climb.cpp); a forma é UMA caixa medida na malha da arma (o CPVR tem as formas das
// armas do Cyberpunk, que não servem aqui); o passo máximo é 1/120 s (o CPVR usa 1/240, 1/480 perto das mãos, que aqui não tocam a arma);
// a pega é digital (sem a histerese analógica); o que voa é uma cópia do modelo, a arma do jogo fica escondida na mão.
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_climb.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_sound.h"
#include "vr_gun_loose.h"
#include "vr_math.h"
#include "vr_vis_holsters.h"

namespace dxvk {

  bool vrPlayerDeadNow();   // vr_weapon_hand.cpp: o estado de vida do jogador (morrendo ou morto)

  namespace {

    // ---- os números (CPVR loose_body.rs Params::default e gun_flight.rs) --------------------------------------------------------
    constexpr double Gravity      = 9.81;
    constexpr double Drag         = 0.03;    // 1/s no ar
    constexpr double SpinAir      = 0.05;    // 1/s no ar (giro)
    constexpr double Friction     = 0.45;    // atrito com o mundo
    constexpr double Bounce       = 0.25;    // quique, só para aproximação acima de RestE
    constexpr double RestE        = 0.6;
    constexpr double SpinDamp     = 0.10;    // momento angular perdido por contato
    constexpr double MaxV         = 30.0;
    constexpr double MaxW         = 40.0;
    constexpr double RestV        = 0.35;    // fim de contato ("repouso")
    constexpr double RestW        = 2.5;
    constexpr double TouchRest    = 1.0;     // deita depois deste contato acumulado (s)
    constexpr double SettleTime   = 0.2;     // deitar (s, smoothstep)
    constexpr double MaxStep      = 1.0 / 120.0;
    constexpr double ProbeRadius  = 0.012;   // PROBE_RADIUS
    constexpr double Density      = 600.0;   // DENSITY (caixas), MASS_MIN / MASS_MAX
    constexpr double MassMin      = 0.6;
    constexpr double MassMax      = 12.0;
    constexpr double ThrowWindow  = 0.09;    // THROW_WINDOW
    constexpr double ThrowForce   = 180.0;   // THROW_MAX_FORCE
    constexpr double ThrowTorque  = 10.0;    // THROW_MAX_TORQUE
    constexpr double ThrowArm     = 0.55;    // THROW_ARM
    constexpr double ThrowSpin    = 12.0;    // THROW_MAX_SPIN
    constexpr double NoCatchAfter = 0.18;    // POST_THROW_NO_CATCH_S
    constexpr double NearFly      = 0.45;    // uma pega perto disso é da arma, não de um coldre
    constexpr double SampleSpan   = 0.25;
    constexpr size_t SampleMost   = 48;
    constexpr uint32_t RaysMost   = 160;     // por quadro: acima disso o resto do quadro não pergunta (log uma vez)
    constexpr double ImpactSound  = 1.0;     // m/s: uma batida mais forte que isso toca
    constexpr float  HomePulse    = 0.35f;   // vibração do encaixe (a do saque do coldre MODWVR)
    constexpr float  HomePulseFor = 0.04f;

    constexpr double U = double(VrGameUnitsPerMetre);

    // ---- vetores e quaternions em double ([x y z w], Z para cima, como o mundo do jogo e o CPVR) ------------------------------------
    struct D3 { double x = 0.0, y = 0.0, z = 0.0; };
    struct Q  { double x = 0.0, y = 0.0, z = 0.0, w = 1.0; };
    struct M3 { double m[3][3] = { { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } }; };

    D3 operator + (const D3& a, const D3& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
    D3 operator - (const D3& a, const D3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
    D3 operator * (const D3& a, double k)    { return { a.x * k, a.y * k, a.z * k }; }
    double dot(const D3& a, const D3& b)     { return a.x * b.x + a.y * b.y + a.z * b.z; }
    D3 cross(const D3& a, const D3& b)       { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
    double len(const D3& a)                  { return std::sqrt(dot(a, a)); }
    bool finite(const D3& a)                 { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }

    D3 clampLen(const D3& a, double most) {
      double l = len(a);
      return l > most && l > 1e-12 ? a * (most / l) : a;
    }

    Q qmul(const Q& a, const Q& b) {
      return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
               a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
               a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
               a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
    }

    Q qconj(const Q& a) { return { -a.x, -a.y, -a.z, a.w }; }

    Q qnorm(const Q& q) {
      double l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
      return l > 1e-12 ? Q { q.x / l, q.y / l, q.z / l, q.w / l } : Q { };
    }

    D3 qrot(const Q& q, const D3& v) {
      Q r = qmul(qmul(q, Q { v.x, v.y, v.z, 0.0 }), qconj(q));
      return { r.x, r.y, r.z };
    }

    Q qslerp(const Q& a, Q b, double t) {
      double d = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;

      if (d < 0.0) {
        b = { -b.x, -b.y, -b.z, -b.w };
        d = -d;
      }

      if (d > 0.9995)
        return qnorm({ a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t });

      double th = std::acos(std::min(d, 1.0));
      double s = std::sin(th), sa = std::sin((1.0 - t) * th), sb = std::sin(t * th);
      return { (a.x * sa + b.x * sb) / s, (a.y * sa + b.y * sb) / s, (a.z * sa + b.z * sb) / s, (a.w * sa + b.w * sb) / s };
    }

    // q avançado pela velocidade angular w (mundo) por h segundos
    Q qadvance(const Q& q, const D3& w, double h) {
      Q a = qmul(Q { w.x * 0.5 * h, w.y * 0.5 * h, w.z * 0.5 * h, 0.0 }, q);
      return qnorm({ q.x + a.x, q.y + a.y, q.z + a.z, q.w + a.w });
    }

    // A rotação cujas colunas são x, y, z (base ortonormal)
    Q fromAxes(const D3& x, const D3& y, const D3& z) {
      double m00 = x.x, m01 = y.x, m02 = z.x, m10 = x.y, m11 = y.y, m12 = z.y, m20 = x.z, m21 = y.z, m22 = z.z;
      double tr = m00 + m11 + m22;
      Q q;

      if (tr > 0.0) {
        double s = std::sqrt(tr + 1.0) * 2.0;
        q = { (m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25 * s };
      } else if (m00 > m11 && m00 > m22) {
        double s = std::sqrt(1.0 + m00 - m11 - m22) * 2.0;
        q = { 0.25 * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s };
      } else if (m11 > m22) {
        double s = std::sqrt(1.0 + m11 - m00 - m22) * 2.0;
        q = { (m01 + m10) / s, 0.25 * s, (m12 + m21) / s, (m02 - m20) / s };
      } else {
        double s = std::sqrt(1.0 + m22 - m00 - m11) * 2.0;
        q = { (m02 + m20) / s, (m12 + m21) / s, 0.25 * s, (m10 - m01) / s };
      }

      return qnorm(q);
    }

    D3 mul(const M3& m, const D3& v) {
      return { m.m[0][0] * v.x + m.m[0][1] * v.y + m.m[0][2] * v.z, m.m[1][0] * v.x + m.m[1][1] * v.y + m.m[1][2] * v.z,
               m.m[2][0] * v.x + m.m[2][1] * v.y + m.m[2][2] * v.z };
    }

    // R M R^T: um tensor do corpo no mundo
    M3 toWorld(const Q& q, const M3& m) {
      D3 c[3] = { qrot(q, { 1, 0, 0 }), qrot(q, { 0, 1, 0 }), qrot(q, { 0, 0, 1 }) };
      auto r = [&] (int i, int j) { const double v[3] = { c[j].x, c[j].y, c[j].z }; return v[i]; };
      M3 out;

      for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
          double s = 0.0;

          for (int a = 0; a < 3; a++)
            for (int b = 0; b < 3; b++)
              s += r(i, a) * m.m[a][b] * r(j, b);

          out.m[i][j] = s;
        }
      }

      return out;
    }

    // O jogo: rotação NiMatrix (mundo = M * local; coluna j = o eixo j no mundo) <-> quaternion
    Q quatOf(const VrGameRotation& r) {
      return fromAxes({ r.m[0][0], r.m[1][0], r.m[2][0] }, { r.m[0][1], r.m[1][1], r.m[2][1] }, { r.m[0][2], r.m[1][2], r.m[2][2] });
    }

    VrGameRotation rotationOf(const Q& q) {
      D3 c[3] = { qrot(q, { 1, 0, 0 }), qrot(q, { 0, 1, 0 }), qrot(q, { 0, 0, 1 }) };
      VrGameRotation r;

      for (int j = 0; j < 3; j++) {
        r.m[0][j] = float(c[j].x);
        r.m[1][j] = float(c[j].y);
        r.m[2][j] = float(c[j].z);
      }

      return r;
    }

    double det(const VrGameRotation& r) {
      return double(r.m[0][0]) * (double(r.m[1][1]) * r.m[2][2] - double(r.m[1][2]) * r.m[2][1])
           - double(r.m[0][1]) * (double(r.m[1][0]) * r.m[2][2] - double(r.m[1][2]) * r.m[2][0])
           + double(r.m[0][2]) * (double(r.m[1][0]) * r.m[2][1] - double(r.m[1][1]) * r.m[2][0]);
    }

    D3 metres(const VrVector3& u) { return { u.x / U, u.y / U, u.z / U }; }
    VrVector3 units(const D3& m)  { return { float(m.x * U), float(m.y * U), float(m.z * U) }; }

    // ---- o mundo: só raios do jogo --------------------------------------------------------------------------------------------------
    uint32_t g_raysFrame = 0, g_raysFlight = 0;
    bool     g_raysCapSaid = false;

    struct Hit { D3 point; D3 normal; };

    bool worldRay(const D3& a, const D3& b, Hit& hit) {
      if (g_raysFrame >= RaysMost) {
        if (!g_raysCapSaid) {
          g_raysCapSaid = true;
          Logger::warn(str::format("VR: LooseGun: more than ", RaysMost, " world rays in one frame: the rest of that frame asked none (once)"));
        }

        return false;
      }

      g_raysFrame++;
      g_raysFlight++;
      float fraction = 1.0f;
      VrVector3 n;

      if (!vrClimbWorldHit(units(a), units(b), fraction, n) || !(fraction >= 0.0f && fraction < 1.0f))
        return false;

      D3 nd = { n.x, n.y, n.z };
      double nl = len(nd);

      if (!(nl > 0.1 && nl < 10.0))
        return false;

      hit.point  = a + (b - a) * double(fraction);
      hit.normal = nd * (1.0 / nl);
      return finite(hit.point);
    }

    // ---- a forma: uma caixa no quadro do corpo (o nó "Weapon": origem no cabo), metros ---------------------------------------------
    struct Shape {
      bool            valid     = false;
      std::vector<D3> probes;              // em volta do centro de massa (quadro do corpo)
      double          radius    = ProbeRadius;
      double          bound     = 0.0;
      M3              inertia, invInertia; // por unidade de massa, no centro de massa
      D3              com;                 // o centro de massa a partir da origem (o cabo)
      D3              longAxis  = { 0, 1, 0 };
      D3              side      = { 1, 0, 0 };
      double          ahead     = 0.0;     // até onde a arma vai ao longo do cano, a partir do cabo
      double          mass      = 1.0;
      D3              size;
    };

    // CPVR Shape::from_boxes com uma caixa [lo, hi]
    Shape shapeOfBox(D3 lo, D3 hi) {
      Shape s;
      D3 sz = hi - lo;
      const double minSide = 0.02;
      const double* ls[3] = { &lo.x, &lo.y, &lo.z };
      double* lw[3] = { &lo.x, &lo.y, &lo.z };
      double* hw[3] = { &hi.x, &hi.y, &hi.z };
      double ext[3] = { sz.x, sz.y, sz.z };

      for (int i = 0; i < 3; i++) {
        if (ext[i] < minSide) {
          double mid = (*lw[i] + *hw[i]) * 0.5;
          *lw[i] = mid - minSide * 0.5;
          *hw[i] = mid + minSide * 0.5;
          ext[i] = minSide;
        }
      }

      (void) ls;
      s.size = { ext[0], ext[1], ext[2] };
      s.com  = (lo + hi) * 0.5;
      double vol = ext[0] * ext[1] * ext[2];
      s.mass = std::clamp(vol * Density, MassMin, MassMax);
      s.inertia.m[0][0] = (ext[1] * ext[1] + ext[2] * ext[2]) / 12.0;
      s.inertia.m[1][1] = (ext[0] * ext[0] + ext[2] * ext[2]) / 12.0;
      s.inertia.m[2][2] = (ext[0] * ext[0] + ext[1] * ext[1]) / 12.0;

      for (int i = 0; i < 3; i++)
        s.invInertia.m[i][i] = 1.0 / s.inertia.m[i][i];

      for (double sx : { -1.0, 1.0 }) {
        for (double sy : { -1.0, 1.0 }) {
          for (double sz2 : { -1.0, 1.0 }) {
            // puxadas para dentro pelo raio, a esfera da sonda fica dentro do canto da caixa
            s.probes.push_back({ sx * std::max(ext[0] * 0.5 - s.radius, 0.0), sy * std::max(ext[1] * 0.5 - s.radius, 0.0),
                                 sz2 * std::max(ext[2] * 0.5 - s.radius, 0.0) });
          }
        }
      }

      for (const D3& p : s.probes)
        s.bound = std::max(s.bound, len(p));

      s.bound += s.radius;
      // O cano: o lado mais comprido, para onde a caixa vai mais longe do cabo; o lado em que ela deita: o mais fino
      int l = ext[0] >= ext[1] && ext[0] >= ext[2] ? 0 : (ext[1] >= ext[2] ? 1 : 2);
      int t = ext[0] <= ext[1] && ext[0] <= ext[2] ? 0 : (ext[1] <= ext[2] ? 1 : 2);

      if (t == l)
        t = (l + 1) % 3;

      const double cm[3] = { s.com.x, s.com.y, s.com.z };
      double sign = cm[l] < 0.0 ? -1.0 : 1.0;
      D3 axes[3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
      s.longAxis = axes[l] * sign;
      s.side = axes[t];
      s.ahead = 0.0;

      for (const D3& p : s.probes)
        s.ahead = std::max(s.ahead, dot(p + s.com, s.longAxis));

      s.valid = true;
      return s;
    }

    // ---- o corpo (CPVR loose_body.rs Body) ------------------------------------------------------------------------------------------
    struct Body {
      D3       p, v, l;   // centro de massa, velocidade, momento angular por unidade de massa (mundo)
      Q        q;
      double   touch = 0.0;
      uint32_t sinceContact = 1000000;
      bool     settling = false;
      D3       p0, p1;
      Q        q0, q1;
      double   settleT = 0.0;
      bool     resting = false;
    };

    struct Impact { D3 point; double speed = 0.0; };

    D3 omegaOf(const Body& b, const Shape& s) {
      return mul(toWorld(b.q, s.invInertia), b.l);
    }

    D3 originOf(const Body& b, const Shape& s) {
      return b.p - qrot(b.q, s.com);
    }

    // Body::from_grip: o centro de massa sai com a velocidade do cabo + w x r
    Body fromGrip(const D3& origin, const Q& q0, const D3& v, const D3& w, const Shape& s) {
      Body b;
      b.q = qnorm(q0);
      D3 r = qrot(b.q, s.com);
      b.p = origin + r;
      b.v = clampLen(v + cross(w, r), MaxV);
      b.l = mul(toWorld(b.q, s.inertia), clampLen(w, MaxW));
      return b;
    }

    bool nearAnything(const Body& b, const Shape& s, double dt) {
      double travel = len(b.v) * dt + len(omegaOf(b, s)) * dt * s.bound;
      double reach = s.bound + travel + 0.05;
      static const double k = 1.0 / std::sqrt(3.0);
      D3 dirs[15] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 },
        { -k, -k, -k }, { -k, -k, k }, { -k, k, -k }, { -k, k, k }, { k, -k, -k }, { k, -k, k }, { k, k, -k }, { k, k, k } };
      uint32_t n = 14;
      double vl = len(b.v);

      if (vl > 1e-3)
        dirs[n++] = b.v * (1.0 / vl);

      Hit h;

      for (uint32_t i = 0; i < n; i++) {
        if (worldRay(b.p, b.p + dirs[i] * reach, h))
          return true;
      }

      return false;
    }

    // Deitada de lado na superfície em que parou, o cano no plano dela, a sonda mais baixa nela
    void lieDown(Body& b, const Shape& s, const D3& at, const D3& n) {
      D3 up = n;
      D3 face = dot(qrot(b.q, s.side), n) < 0.0 ? s.side * -1.0 : s.side;
      auto flat = [&] (const D3& a) { return a - up * dot(a, up); };
      D3 fwd = flat(qrot(b.q, s.longAxis));

      if (len(fwd) < 1e-3)
        fwd = flat(qrot(b.q, cross(face, s.longAxis)));

      if (len(fwd) < 1e-3) {
        b.resting = true;
        return;
      }

      fwd = fwd * (1.0 / len(fwd));
      Q body = fromAxes(face, s.longAxis, cross(face, s.longAxis));
      Q target = fromAxes(up, fwd, cross(up, fwd));
      Q q1 = qnorm(qmul(target, qconj(body)));
      double low = 1e30;

      for (const D3& o : s.probes)
        low = std::min(low, dot(qrot(q1, o), up));

      D3 p1 = b.p + up * (dot(at, up) + s.radius - low - dot(b.p, up));

      // deitar não pode pôr a arma dentro de uma parede ao lado: as sondas da pose final empurradas para fora (algumas voltas: um canto tem duas)
      for (int round = 0; round < 3; round++) {
        bool moved = false;

        for (const D3& o : s.probes) {
          D3 bp = p1 + qrot(q1, o);
          D3 out = bp - p1;
          double ol = len(out);

          if (ol < 1e-6)
            continue;

          Hit h;

          if (worldRay(p1, p1 + out * ((ol + s.radius) / ol), h) && dot(out, h.normal) < 0.0 && dot(h.normal, up) < 0.9) {
            double pen = s.radius + 0.001 - dot(bp - h.point, h.normal);

            if (pen > 0.0) {
              p1 = p1 + h.normal * pen;
              moved = true;
            }
          }
        }

        if (!moved)
          break;
      }

      b.settling = true;
      b.p0 = b.p;
      b.q0 = b.q;
      b.p1 = p1;
      b.q1 = q1;
      b.settleT = 0.0;
      b.v = { };
      b.l = { };
    }

    struct Touching { double pen; Hit hit; D3 arm; };

    void step(Body& b, const Shape& s, double h, bool nearWorld, std::vector<Impact>& impacts) {
      if (b.resting)
        return;

      if (b.settling) {
        b.settleT += h;
        double u = std::min(b.settleT / SettleTime, 1.0);
        u = u * u * (3.0 - 2.0 * u);
        b.p = b.p0 + (b.p1 - b.p0) * u;
        b.q = qslerp(b.q0, b.q1, u);

        if (b.settleT >= SettleTime) {
          b.settling = false;
          b.resting = true;
          b.v = { };
          b.l = { };
        }

        return;
      }

      Q qOld = b.q;
      D3 pOld = b.p;
      D3 v = b.v;
      v.z -= Gravity * h;
      v = v * std::max(1.0 - Drag * h, 0.0);
      D3 l = b.l * std::max(1.0 - SpinAir * h, 0.0);
      // sem torque: o momento fica, a velocidade angular segue a orientação (ponto médio)
      D3 w0 = mul(toWorld(qOld, s.invInertia), l);
      Q qMid = qadvance(qOld, w0, h * 0.5);
      D3 wMid = mul(toWorld(qMid, s.invInertia), l);
      Q q = qadvance(qOld, wMid, h);
      D3 p = pOld + v * h;
      double r = s.radius;
      static std::vector<Touching> touching;
      touching.clear();

      if (nearWorld) {
        // o caminho do próprio centro de massa primeiro: uma parede fina entre o centro velho e o novo o para ali
        Hit hh;

        if (len(p - pOld) > 1e-5 && worldRay(pOld, p, hh) && dot(p - pOld, hh.normal) < 0.0)
          p = hh.point + hh.normal * r;

        for (const D3& o : s.probes) {
          D3 a = pOld + qrot(qOld, o), bp = p + qrot(q, o);
          D3 st = bp - a;
          double sl = len(st);
          bool found = false;
          Hit hit;

          if (sl > 1e-6) {
            D3 farEnd = a + st * ((sl + r) / sl);
            found = worldRay(a, farEnd, hit) && dot(st, hit.normal) < 0.0;
          }

          // e do centro de massa para fora pela sonda: uma sonda que acabou dentro (contato já apertado, um giro que a passou) ainda acha a superfície
          D3 out = bp - p;
          double ol = len(out);

          if (ol > 1e-6) {
            D3 farEnd = p + out * ((ol + r) / ol);
            Hit h2;

            if (worldRay(p, farEnd, h2) && dot(out, h2.normal) < 0.0) {
              auto deeper = [&] (const Hit& x) { return r - dot(bp - x.point, x.normal); };

              if (!found || deeper(h2) > deeper(hit)) {
                hit = h2;
                found = true;
              }
            }
          }

          if (found) {
            double pen = r + 0.001 - dot(bp - hit.point, hit.normal);

            if (pen > 0.0)
              touching.push_back({ pen, hit, qrot(q, o) });
          }
        }
      }

      M3 iw = toWorld(q, s.invInertia);
      D3 w = mul(iw, l);
      // para fora das superfícies: a profundidade de cada contato pela normal, sem contar duas vezes o que um anterior já moveu
      D3 moved;

      for (const Touching& t : touching) {
        double need = t.pen - 0.001 - dot(moved, t.hit.normal);

        if (need > 0.0)
          moved = moved + t.hit.normal * need;
      }

      p = p + moved;

      for (const Touching& t : touching) {
        const D3& n = t.hit.normal;
        D3 cv = v + cross(w, t.arm);
        double vn = dot(cv, n);

        if (vn >= 0.0)
          continue;

        if (-vn > 0.25)
          impacts.push_back({ t.hit.point, -vn });

        double e = -vn > RestE ? Bounce : 0.0;
        D3 cr = cross(t.arm, n);
        double kn = 1.0 + dot(cr, mul(iw, cr));
        double jn = -(1.0 + e) * vn / kn;
        v = v + n * jn;
        l = l + cr * jn;
        w = mul(iw, l);
        cv = v + cross(w, t.arm);
        D3 tv = cv - n * dot(cv, n);
        double tl = len(tv);

        if (tl > 1e-6) {
          D3 u = tv * (1.0 / tl);
          D3 du = cross(t.arm, u);
          double kt = 1.0 + dot(du, mul(iw, du));
          double jt = std::min(tl / kt, Friction * jn);
          v = v - u * jt;
          l = l - du * jt;
        }

        l = l * std::max(1.0 - SpinDamp, 0.0);
        w = mul(iw, l);
      }

      double wl = len(w);

      if (wl > MaxW) {
        l = l * (MaxW / wl);
        w = w * (MaxW / wl);
      }

      b.p = p;
      b.q = q;
      b.v = v;
      b.l = l;
      b.sinceContact = touching.empty() ? std::min(b.sinceContact + 1, 1000000u) : 0;

      if (!touching.empty()) {
        const Touching* deepest = &touching[0];

        for (const Touching& t : touching) {
          if (t.pen > deepest->pen)
            deepest = &t;
        }

        b.touch += h;

        if ((len(v) < RestV && len(w) < RestW) || b.touch > TouchRest)
          lieDown(b, s, deepest->hit.point, deepest->hit.normal);
      }
    }

    void advance(Body& b, const Shape& s, double dt, std::vector<Impact>& impacts) {
      dt = std::min(dt, 0.1);

      if (dt <= 0.0)
        return;

      bool nearWorld = b.resting || b.settling || b.sinceContact < 2 || nearAnything(b, s, dt);
      int n = std::clamp(int(std::ceil(dt / MaxStep)), 1, 48);
      double h = dt / double(n);

      for (int k = 0; k < n; k++)
        step(b, s, h, nearWorld, impacts);
    }

    // ---- a velocidade de soltura (CPVR compute_vr_throw_window) ---------------------------------------------------------------------
    struct Sample { double t; D3 p; Q q; };

    bool throwOf(const std::deque<Sample>& samples, double now, double mass, D3& vOut, D3& wOut, double& peakOut) {
      if (samples.size() < 2)
        return false;

      struct Vel { double t; D3 v, w; };
      std::vector<Vel> raw;

      for (size_t i = 1; i < samples.size(); i++) {
        const Sample& a = samples[i - 1];
        const Sample& b = samples[i];
        double dt = b.t - a.t;

        if (!(dt > 1e-4))
          continue;

        D3 v = (b.p - a.p) * (1.0 / dt);
        Q dq = qnorm(qmul(b.q, qconj(a.q)));

        if (dq.w < 0.0)
          dq = { -dq.x, -dq.y, -dq.z, -dq.w };

        double sh = std::sqrt(dq.x * dq.x + dq.y * dq.y + dq.z * dq.z);
        double angle = 2.0 * std::atan2(sh, dq.w);
        D3 w = sh > 1e-9 ? D3 { dq.x, dq.y, dq.z } * (angle / sh / dt) : D3 { };

        if (finite(v) && finite(w))
          raw.push_back({ b.t, v, w });
      }

      if (raw.empty())
        return false;

      double m = std::max(mass, 0.25);
      double iEff = std::clamp(0.012 * m * m, 0.010, 0.25);
      std::vector<Vel> filtered;
      D3 vf = raw[0].v, wf = raw[0].w;
      filtered.push_back({ raw[0].t, vf, wf });

      for (size_t i = 1; i < raw.size(); i++) {
        double dt = std::clamp(raw[i].t - raw[i - 1].t, 0.001, 0.05);
        D3 dv = raw[i].v - vf;
        double dvl = len(dv), capV = (ThrowForce / m) * dt;
        vf = vf + (dvl > capV && dvl > 1e-9 ? dv * (capV / dvl) : dv);
        D3 dw = raw[i].w - wf;
        double dwl = len(dw), capW = (ThrowTorque / iEff) * dt;
        wf = wf + (dwl > capW && dwl > 1e-9 ? dw * (capW / dwl) : dw);
        filtered.push_back({ raw[i].t, vf, wf });
      }

      int peak = -1;

      for (int i = 0; i < int(filtered.size()); i++) {
        if (now - filtered[i].t <= ThrowWindow + 0.04 && (peak < 0 || len(filtered[i].v) > len(filtered[peak].v)))
          peak = i;
      }

      if (peak < 0)
        peak = int(filtered.size()) - 1;

      int lo = std::max(peak - 1, 0), hi = std::min(peak + 1, int(filtered.size()) - 1);
      D3 v, w;

      for (int i = lo; i <= hi; i++) {
        v = v + filtered[i].v;
        w = w + filtered[i].w;
      }

      double n = double(hi - lo + 1);
      v = v * (1.0 / n);
      w = w * (1.0 / n);
      double speed = len(v);
      double most = std::sqrt(2.0 * ThrowForce / m * ThrowArm);

      if (speed > most && speed > 1e-6)
        v = v * (most / speed);

      // lançamentos leves (< 2,5 m/s): o giro do pulso ao abrir a mão amortecido, para a arma não sair de lado pela alavanca do centro de massa
      w = w * (0.55 + 0.35 * std::clamp((speed - 1.0) / 3.0, 0.0, 1.0));
      w = clampLen(w, ThrowSpin);
      vOut = v;
      wOut = w;
      peakOut = len(raw.back().v);
      return finite(v) && finite(w);
    }

    // ---- o modelo: uma cópia do NIF da arma (como a selfie: no grafo do mundo, iluminada por ele) --------------------------------------
    using LoadFn    = void* (__thiscall*)(void* loader, const char* path, uint32_t lodFade, uint32_t assignShaders, uint32_t unknown, uint32_t keepUv, uint32_t noUseCount);
    using CloneFn   = void* (__thiscall*)(void* object, void* process);
    using InitFn    = void  (__thiscall*)(void* process, float scale);
    using FreeFn    = void  (__thiscall*)(void* process);
    using AttachFn  = void  (__thiscall*)(void* node, void* child, uint32_t firstFree);
    using DetachFn  = void  (__thiscall*)(void* node, void* child);
    using UpdateFn  = void  (__fastcall*)(void* object, void* unused, void* updateData);
    using SceneFn   = void  (__thiscall*)(void* shadowSceneNode, void* object);
    using CellFn    = uint8_t* (__fastcall*)(uint8_t* object, void* unused);
    using PickUpSoundFn = void (__fastcall*)(uint8_t* actor, void* unused, const uint8_t* item, uint32_t pickUp, uint32_t use);
    using FormByIdFn = void* (__cdecl*)(uint32_t);

    struct Xform { float r[3][3]; VrVector3 p; float scale; };

    template<class T> T& field(void* p, size_t offset) { return *reinterpret_cast<T*>(static_cast<char*>(p) + offset); }
    bool readable(const void* p, size_t n) { return p && VrGameMemory::readable(reinterpret_cast<uintptr_t>(p), n); }
    Xform worldOf(void* node) { return field<Xform>(node, VrGame::ObjectWorldRotation); }

    VrGameRotation rotationOfX(const Xform& x) {
      VrGameRotation r;
      std::memcpy(r.m, x.r, sizeof(r.m));
      return r;
    }

    struct Model {
      const uint8_t*         form    = nullptr;
      uint32_t               formId  = 0;
      std::string            name;
      void*                  node    = nullptr;   // uma referência nossa
      bool                   failed  = false;
      bool                   hung    = false;
      bool                   lit     = false;
      VrGameRotation         ownR;
      VrVector3              ownP    = { };
      float                  ownS    = 1.0f;
      std::vector<VrVector3> points;              // a malha no quadro da raiz do modelo (unidades, sem escala)
    };

    Model g_model;

    void setCulled(void* node, bool culled) {
      uint32_t& flags = field<uint32_t>(node, VrGame::ObjectFlags);
      flags = culled ? (flags | VrGame::ObjectFlagAppCulled) : (flags & ~VrGame::ObjectFlagAppCulled);
    }

    void updateNode(void* node) {
      uint8_t data[VrGame::UpdateDataSize + 12] = { };
      reinterpret_cast<UpdateFn>(VrGame::ObjectUpdate)(node, nullptr, data);
    }

    void detach(void* node) {
      if (void* p = field<void*>(node, VrGame::ObjectParent)) {
        void** vt = field<void**>(p, 0);

        if (readable(vt, sizeof(void*) * 64))
          reinterpret_cast<DetachFn>(vt[VrGame::NodeDetachChildSlot / sizeof(void*)])(p, node);
      }
    }

    // O local de um nó para uma pose no mundo, sob o pai que ele tem agora
    void setWorldUnder(void* node, const VrGameRotation& rot, const VrVector3& at, float scale) {
      void* parent = field<void*>(node, VrGame::ObjectParent);
      Xform t;

      if (!parent) {
        std::memcpy(t.r, rot.m, sizeof(t.r));
        t.p = at;
        t.scale = scale;
      } else {
        Xform pw = worldOf(parent);
        float ps = std::fabs(pw.scale) > 1e-4f ? pw.scale : 1.0f;
        VrGameRotation back = vrTranspose(rotationOfX(pw));
        VrGameRotation local = back * rot;
        std::memcpy(t.r, local.m, sizeof(t.r));
        t.p = (back * (at - pw.p)) * (1.0f / ps);
        t.scale = scale / ps;
      }

      field<Xform>(node, VrGame::ObjectLocalRotation) = t;
    }

    bool canClone() {
      static const bool ok = VrGameMemory::matches(VrGame::ObjectClone, VrGame::ObjectClonePrologue, sizeof(VrGame::ObjectClonePrologue))
        && VrGameMemory::matches(VrGame::CloningProcessConstruct, VrGame::CloningProcessConstructPrologue, sizeof(VrGame::CloningProcessConstructPrologue))
        && VrGameMemory::matches(VrGame::CloningProcessDestruct, VrGame::CloningProcessDestructPrologue, sizeof(VrGame::CloningProcessDestructPrologue))
        && VrGameMemory::matches(VrGame::ModelLoaderLoadFile, VrGame::ModelLoaderLoadFilePrologue, sizeof(VrGame::ModelLoaderLoadFilePrologue))
        && VrGameMemory::readable(VrGame::ModelLoaderSingleton, sizeof(uintptr_t));
      return ok;
    }

    void* shadowScene() {
      static const bool ok = VrGameMemory::matches(VrGame::ShadowSceneNodeAddObject, VrGame::ShadowSceneNodeAddObjectPrologue, sizeof(VrGame::ShadowSceneNodeAddObjectPrologue))
        && VrGameMemory::matches(VrGame::ShadowSceneNodeRemoveObject, VrGame::ShadowSceneNodeRemoveObjectPrologue, sizeof(VrGame::ShadowSceneNodeRemoveObjectPrologue))
        && VrGameMemory::readable(VrGame::ShadowSceneNodes, sizeof(uintptr_t));
      return ok ? reinterpret_cast<void* const*>(VrGame::ShadowSceneNodes)[0] : nullptr;
    }

    void* worldGraph() {
      return VrGameMemory::readable(VrGame::WorldSceneGraph, sizeof(uintptr_t)) ? *reinterpret_cast<void* const*>(VrGame::WorldSceneGraph) : nullptr;
    }

    uint8_t* playerRef() {
      return VrGameMemory::readable(VrGame::Player, sizeof(uintptr_t)) ? *reinterpret_cast<uint8_t* const*>(VrGame::Player) : nullptr;
    }

    uint8_t* playerCell() {
      uint8_t* player = playerRef();
      return player ? reinterpret_cast<CellFn>(VrGame::RefGetParentCell)(player, nullptr) : nullptr;
    }

    // Pendurada no grafo do mundo e iluminada por ele (como a selfie: ShadowSceneNode AddObject, que pula um objeto escondido)
    bool hang(Model& m) {
      void* graph = worldGraph();

      if (!m.node || !graph || !readable(field<void**>(graph, 0), VrGame::NodeAttachChildSlot + sizeof(void*)))
        return false;

      if (field<void*>(m.node, VrGame::ObjectParent) != graph) {
        detach(m.node);
        reinterpret_cast<AttachFn>(field<void**>(graph, 0)[VrGame::NodeAttachChildSlot / sizeof(void*)])(graph, m.node, 1);
      }

      m.hung = field<void*>(m.node, VrGame::ObjectParent) == graph;

      if (m.hung && !m.lit) {
        if (void* scene = shadowScene()) {
          bool culled = (field<uint32_t>(m.node, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled) != 0;
          setCulled(m.node, false);
          reinterpret_cast<SceneFn>(VrGame::ShadowSceneNodeAddObject)(scene, m.node);
          setCulled(m.node, culled);
          m.lit = true;
        }
      }

      return m.hung;
    }

    // Escondida e tirada do mundo (a cópia fica nossa para a próxima vez)
    void unhang(Model& m) {
      if (!m.node)
        return;

      if (m.lit) {
        if (void* scene = shadowScene())
          reinterpret_cast<SceneFn>(VrGame::ShadowSceneNodeRemoveObject)(scene, m.node);

        m.lit = false;
      }

      setCulled(m.node, true);
      detach(m.node);
      m.hung = false;
    }

    void freeModel(Model& m) {
      unhang(m);

      if (m.node)
        vrNodeAssign(&m.node, nullptr);

      m = Model();
    }

    // A malha no quadro da raiz do modelo (a transformação de mundo da raiz tirada); nós escondidos (o clarão do cano) de fora
    void collectPoints(void* node, void* rootNode, std::vector<VrVector3>& out, int depth) {
      if (!readable(node, 0xBC) || depth > 48 || out.size() > 4000)
        return;

      if (field<uint32_t>(node, VrGame::ObjectFlags) & VrGame::ObjectFlagAppCulled)
        return;

      // GetAsGeometry pela vtable (__fastcall, como vr_car_model), só se apontar para o código do jogo
      auto isGeometry = [] (void* object) {
        void** vt = field<void**>(object, 0);
        constexpr uint32_t slot = VrGame::ObjectGetAsGeometrySlot / sizeof(void*);

        if (!readable(vt, (slot + 1) * sizeof(void*)))
          return false;

        uintptr_t fn = reinterpret_cast<uintptr_t>(vt[slot]);

        if (fn < 0x00401000 || fn >= 0x00FE0000)
          return false;

        return reinterpret_cast<uintptr_t (__fastcall*)(void*, void*)>(fn)(object, nullptr) != 0;
      };

      if (isGeometry(node)) {
        void* data = field<void*>(node, VrGame::GeometryModelData);

        if (readable(data, 0x24)) {
          unsigned count = field<unsigned short>(data, 8);
          VrVector3* vertices = field<VrVector3*>(data, 0x20);

          if (count && readable(vertices, count * sizeof(VrVector3))) {
            Xform g = worldOf(node), r = worldOf(rootNode);
            float rs = std::fabs(r.scale) > 1e-4f ? r.scale : 1.0f;
            unsigned every = count > 1500 ? count / 500 : 1;

            for (unsigned i = 0; i < count && out.size() < 4000; i += every) {
              VrVector3 v = vertices[i] * g.scale;
              VrVector3 w = { g.r[0][0] * v.x + g.r[0][1] * v.y + g.r[0][2] * v.z + g.p.x - r.p.x, g.r[1][0] * v.x + g.r[1][1] * v.y + g.r[1][2] * v.z + g.p.y - r.p.y,
                              g.r[2][0] * v.x + g.r[2][1] * v.y + g.r[2][2] * v.z + g.p.z - r.p.z };
              VrVector3 m = { (r.r[0][0] * w.x + r.r[1][0] * w.y + r.r[2][0] * w.z) / rs, (r.r[0][1] * w.x + r.r[1][1] * w.y + r.r[2][1] * w.z) / rs,
                              (r.r[0][2] * w.x + r.r[1][2] * w.y + r.r[2][2] * w.z) / rs };

              if (std::isfinite(m.x) && std::isfinite(m.y) && std::isfinite(m.z))
                out.push_back(m);
            }
          }
        }
      }

      if (!vrGameAsNode(reinterpret_cast<uintptr_t>(node)))
        return;

      unsigned n = field<unsigned short>(node, VrGame::NodeChildCount);
      void** children = field<void**>(node, VrGame::NodeChildren);

      if (!children || n > 4096 || !readable(children, n * sizeof(void*)))
        return;

      for (unsigned i = 0; i < n; i++) {
        if (children[i])
          collectPoints(children[i], rootNode, out, depth + 1);
      }
    }

    std::string formName(const uint8_t* form) {
      if (!readable(form, VrGame::WeaponFullName + sizeof(void*)))
        return "?";

      const char* name = *reinterpret_cast<const char* const*>(form + VrGame::WeaponFullName);
      return name && readable(name, 1) ? std::string(name, strnlen(name, 96)) : std::string("?");
    }

    // ---- o estado ---------------------------------------------------------------------------------------------------------------------
    VrLooseGunSettings g_set;
    bool g_on = true;

    enum class Phase : uint32_t { None, Flying, Caught, Home, Done };

    struct Flight {
      Phase          phase      = Phase::None;
      const uint8_t* weapon     = nullptr;
      uint32_t       formId     = 0;
      std::string    name;
      Shape          shape;
      Body           body;
      float          scale      = 1.0f;
      double         startedAt  = 0.0;
      double         restAt     = -1.0;
      D3             originPrev;
      int32_t        releasedBy = -1;
      double         noCatchUntil[2] = { };
      double         catchUntil[2]   = { };
      double         nearestG[2]     = { 1e9, 1e9 };
      double         nearestB[2]     = { 1e9, 1e9 };
      // Pega: a mão, quando, de onde
      int32_t        catchHand  = -1;
      double         caughtAt   = 0.0;
      D3             fromP;
      Q              fromQ;
      // Indo para o coldre: por quê, quando, quanto espera
      const char*    homeWhy    = "";
      double         homeAt     = 0.0;
      double         homeSpan   = 0.0;
      double         homeDist   = 0.0;
      double         doneAt     = 0.0;
      uint32_t       doneFrames = 0;
      uint8_t*       cell       = nullptr;
      bool           touched    = false;
      bool           restSaid   = false;
      double         lastSoundAt = -1.0;
      uint32_t       sounds     = 0;
      uint32_t       frames     = 0;
      double         ms = 0.0, msMost = 0.0;
      double         releaseSpeed = 0.0;
    };

    Flight g_f;
    std::deque<Sample> g_samples;
    const uint8_t* g_sampleForm = nullptr;
    // Como cada mão segurava esta arma (o nó "Weapon" no quadro da mão: direita, frente, cima)
    bool           g_relKnown[2] = { };
    VrGameRotation g_relR[2];
    VrVector3      g_relP[2];
    bool           g_claim[2] = { };
    bool           g_gripWas[2] = { };
    bool           g_ran = true;
    bool           g_dropLater = false;
    VrLooseGunInput g_last;
    uint32_t       g_logs = 0;
    uint32_t       g_logSecond = 0;
    uint64_t       g_logSecondAt = 0;
    uint32_t       g_flights = 0;

    double nowSeconds() {
      using namespace std::chrono;
      static const steady_clock::time_point start = steady_clock::now();
      return duration<double>(steady_clock::now() - start).count();
    }

    // Log curto, com taxa limitada (400 linhas por sessão, 8 por segundo)
    void say(const std::string& line) {
      uint64_t now = GetTickCount64();

      if (now - g_logSecondAt >= 1000) {
        g_logSecondAt = now;
        g_logSecond = 0;
      }

      if (g_logs >= 400 || g_logSecond >= 8)
        return;

      g_logs++;
      g_logSecond++;
      Logger::info(line);

      if (g_logs == 400)
        Logger::info("VR: LooseGun: 400 lines logged: no more this session");
    }

    std::string cm(double m) {
      return str::format(int32_t(std::lround(m * 100.0)), " cm");
    }

    std::string num(double v, int decimals = 2) {
      char b[32];
      std::snprintf(b, sizeof(b), "%.*f", decimals, v);
      return b;
    }

    const char* handName(int32_t h) {
      return h == 0 ? "left" : h == 1 ? "right" : "no";
    }

    VrGameRotation handFrame(const VrGameCameraPose& p) {
      VrGameRotation r;
      const VrVector3 c[3] = { p.right, p.forward, p.up };

      for (int j = 0; j < 3; j++) {
        r.m[0][j] = c[j].x;
        r.m[1][j] = c[j].y;
        r.m[2][j] = c[j].z;
      }

      return r;
    }

    // Uma cópia do modelo da arma, feita uma vez por arma sacada (fora do mundo, escondida até soltar), e a malha medida
    void prepareModel(const uint8_t* form) {
      if (g_model.form == form && (g_model.node || g_model.failed))
        return;

      if (g_model.node)
        freeModel(g_model);

      g_model = Model();
      g_model.form = form;
      g_model.formId = readable(form, VrGame::FormId + 4) ? field<uint32_t>(const_cast<uint8_t*>(form), VrGame::FormId) : 0;
      g_model.name = formName(form);

      const char* path = readable(form, VrGame::WeaponModelPath + sizeof(void*)) ? field<const char*>(const_cast<uint8_t*>(form), VrGame::WeaponModelPath) : nullptr;
      std::string file = path && readable(path, 1) ? std::string(path, strnlen(path, 260)) : std::string();

      if (file.empty() || !canClone()) {
        g_model.failed = true;
        say(str::format("VR: LooseGun: '", g_model.name, "': ", file.empty() ? "no model path" : "the game's clone / model loader is not where expected",
          ": it will be put away as before when let go"));
        return;
      }

      {
        std::string lower = file;
        std::transform(lower.begin(), lower.end(), lower.begin(), [] (unsigned char c) { return char(std::tolower(c)); });

        if (lower.rfind("meshes\\", 0) != 0)
          file = "Meshes\\" + file;
      }

      auto t0 = std::chrono::steady_clock::now();
      void* loader = *reinterpret_cast<void* const*>(VrGame::ModelLoaderSingleton);
      void* cached = loader ? reinterpret_cast<LoadFn>(VrGame::ModelLoaderLoadFile)(loader, file.c_str(), 0, 1, 0, 0, 0) : nullptr;
      void* copy = nullptr;

      if (cached) {
        alignas(4) uint8_t process[VrGame::CloningProcessSize];
        reinterpret_cast<InitFn>(VrGame::CloningProcessConstruct)(process, 1.0f);
        copy = reinterpret_cast<CloneFn>(VrGame::ObjectClone)(cached, process);
        reinterpret_cast<FreeFn>(VrGame::CloningProcessDestruct)(process);
      }

      if (!copy) {
        g_model.failed = true;
        say(str::format("VR: LooseGun: '", g_model.name, "': its model '", file, "' could not be copied: it will be put away as before when let go"));
        return;
      }

      // Só desenhada: sem colisão própria
      vrVisitGameObjects(reinterpret_cast<uintptr_t>(copy), 24, [] (uintptr_t object, uint32_t) {
        *reinterpret_cast<uintptr_t*>(object + VrGame::ObjectCollision) = 0;
      });

      vrNodeAssign(&g_model.node, copy);
      setCulled(copy, true);
      Xform own = field<Xform>(copy, VrGame::ObjectLocalRotation);
      g_model.ownR = rotationOfX(own);
      g_model.ownP = own.p;
      g_model.ownS = std::isfinite(own.scale) && own.scale > 0.05f ? own.scale : 1.0f;
      // A malha medida com as transformações de mundo da própria cópia (sem pai: o local é o mundo); os nós escondidos não contam
      setCulled(copy, false);
      updateNode(copy);
      collectPoints(copy, copy, g_model.points, 0);
      setCulled(copy, true);
      double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      say(str::format("VR: LooseGun: '", g_model.name, "': its model '", file, "' copied for a loose flight in ", num(ms), " ms (", g_model.points.size(),
        " mesh points)", g_model.points.size() < 8 ? ": too few, it will be put away as before when let go" : ""));
    }

    // A caixa da arma no quadro do nó "Weapon", em metros (escala de mundo sc)
    bool boxOf(float sc, D3& lo, D3& hi) {
      if (g_model.points.size() < 8)
        return false;

      lo = { 1e30, 1e30, 1e30 };
      hi = { -1e30, -1e30, -1e30 };
      const VrGameRotation& R = g_model.ownR;

      for (const VrVector3& x : g_model.points) {
        VrVector3 b = (R * (x * g_model.ownS) + g_model.ownP) * sc;
        D3 m = metres(b);
        lo = { std::min(lo.x, m.x), std::min(lo.y, m.y), std::min(lo.z, m.z) };
        hi = { std::max(hi.x, m.x), std::max(hi.y, m.y), std::max(hi.z, m.z) };
      }

      D3 size = hi - lo;
      return finite(size) && size.x < 3.0 && size.y < 3.0 && size.z < 3.0 && (size.x + size.y + size.z) > 0.05;
    }

    // A cópia na pose do corpo (o nó "Weapon" em q / origem; a raiz do modelo sob ele com o seu próprio local)
    void placeCopy(const Q& q, const D3& origin) {
      if (!g_model.node || !g_model.hung)
        return;

      VrGameRotation W = rotationOf(q);
      VrVector3 T = units(origin);
      float sc = g_f.scale;
      setWorldUnder(g_model.node, W * g_model.ownR, T + W * (g_model.ownP * sc), sc * g_model.ownS);
      setCulled(g_model.node, false);
      updateNode(g_model.node);
    }

    void endFlight(const char* how) {
      unhang(g_model);
      g_f.phase = Phase::None;
      g_samples.clear();
      (void) how;
    }

    void abortFlight(const char* why) {
      say(str::format("VR: LooseGun: return now (", why, "): the copy hidden, the weapon put away as before; ", num(nowSeconds() - g_f.startedAt),
        " s loose, ", g_raysFlight, " world rays, ", num(g_f.ms, 1), " ms in all (", num(g_f.msMost, 2), " ms the most in a frame)"));
      endFlight("aborted");
    }

    // Nada a tocar? Um som da arma pelo jogo (Actor::PlayPickUpSound: o de pegar do registro da arma, como vr_physics_grab)
    void playPickUp(const uint8_t* form) {
      static const bool known = VrGameMemory::matches(VrGame::PlayPickUpSound, VrGame::PlayPickUpSoundPrologue, sizeof(VrGame::PlayPickUpSoundPrologue));
      uint8_t* player = playerRef();

      if (known && player && form)
        reinterpret_cast<PickUpSoundFn>(VrGame::PlayPickUpSound)(player, nullptr, form, 1u, 0u);
    }

    // A batida no chão: PHYGenericMetalSheetSmall do FalloutNV.esm (o mesmo do carro próprio; pelo editor id, senão pelo id 0x07BEFD)
    const uint8_t* impactSound() {
      static bool tried = false;
      static const uint8_t* form = nullptr;

      if (tried)
        return form;

      tried = true;
      form = vrFindGameSound("PHYGenericMetalSheetSmall");

      if (!form) {
        static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
        auto f = usable ? reinterpret_cast<const uint8_t*>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(0x07BEFD)) : nullptr;

        if (f && readable(f, 5) && f[VrGame::FormType] == 0x0D)
          form = f;
      }

      say(form ? str::format("VR: LooseGun: impact sound PHYGenericMetalSheetSmall found ('", vrGameSoundFile(form), "')")
               : std::string("VR: LooseGun: impact sound PHYGenericMetalSheetSmall NOT found: the gun lands without a sound"));
      return form;
    }

    // CPVR reach_to: a palma até o cabo (ao longo do caminho que o cabo fez no quadro) e até o corpo (a linha do cano e as sondas)
    void reachTo(const D3& palm, double& grip, double& bodyDist) {
      const Shape& s = g_f.shape;
      const Body& b = g_f.body;
      D3 origin = originOf(b, s);
      D3 seg = origin - g_f.originPrev;
      double sl2 = dot(seg, seg);
      double u = sl2 > 1e-9 ? std::clamp(dot(palm - g_f.originPrev, seg) / sl2, 0.0, 1.0) : 1.0;
      grip = len(palm - (g_f.originPrev + seg * u));
      D3 axis = qrot(b.q, s.longAxis);
      double t = std::clamp(dot(palm - origin, axis), 0.0, s.ahead);
      double line = len(palm - (origin + axis * t));
      double part = 1e9;

      for (const D3& o : s.probes)
        part = std::min(part, len(palm - (b.p + qrot(b.q, o))) - s.radius);

      bodyDist = std::min(line, part);
    }

    void startHome(const char* why, const D3& player, bool playerKnown) {
      // CPVR start_home: a pausa parada onde caiu pelo tempo que o voo levaria (distância / 3,5 m/s), depois o encaixe
      D3 origin = originOf(g_f.body, g_f.shape);
      D3 chest = playerKnown ? player + D3 { 0.0, 0.0, 1.3 } : origin;
      g_f.homeDist = len(origin - chest);
      g_f.homeSpan = std::clamp(g_f.homeDist / std::max(double(g_set.homeSpeed), 0.1), double(g_set.homeMin), double(std::max(g_set.homeMax, g_set.homeMin)));
      g_f.homeWhy  = why;
      g_f.homeAt   = nowSeconds();
      g_f.phase    = Phase::Home;
      say(str::format("VR: LooseGun: return why=", why, " d=", num(g_f.homeDist), " m (to the chest) span=", num(g_f.homeSpan), " s ('", g_f.name, "', ",
        num(g_f.homeAt - g_f.startedAt), " s after the release)"));
    }

    void finishHome(VrLooseGunOutput& out) {
      g_f.phase = Phase::Done;
      g_f.doneAt = nowSeconds();
      g_f.doneFrames = 0;

      if (g_set.sounds)
        playPickUp(g_f.weapon);

      out.pulseHand = g_f.releasedBy >= 0 ? g_f.releasedBy : 1;
      out.pulseAmp  = HomePulse;
      out.pulseSec  = HomePulseFor;
      say(str::format("VR: LooseGun: return done ('", g_f.name, "', ", g_f.homeWhy, "): put away by the holster now", g_set.sounds ? ", its pick-up sound" : "",
        ", a pulse on the ", handName(out.pulseHand), " hand; ", num(g_f.doneAt - g_f.startedAt), " s loose, ", g_raysFlight, " world rays, ",
        num(g_f.ms, 1), " ms in all (", num(g_f.msMost, 2), " ms the most in a frame, ", g_f.frames, " frames)"));
    }

    void flightFrame(const VrLooseGunInput& in, VrLooseGunOutput& out, double now, const bool held[2], const bool rise[2]) {
      Flight& f = g_f;
      float dt = std::clamp(in.dt, 0.0f, 0.1f);

      // Já encaixada: só esperando "Armas no corpo" mostrar a arma (vrLooseGunAfterHolsters)
      if (f.phase == Phase::Done)
        return;

      // Menus, Pip-Boy, troca de arma, veículo, morte, V.A.T.S., carregar: guardar na hora (o coldre guarda no primeiro quadro em jogo)
      // (uma célula nova do lado de fora não encerra: a cópia está no grafo do mundo inteiro; uma porta é um carregamento, um teleporte cai em
      // "longe demais")
      const char* why = nullptr;

      if (!in.inGame)
        why = "a menu or the Pip-Boy";
      else if (in.stopWhy)
        why = in.stopWhy;
      else if (!in.active)
        why = "not in first person on foot (V.A.T.S., third person, Titan, aircraft)";
      else if (vrPlayerDeadNow())
        why = "the player is dead";
      else if (!in.out)
        why = "the game put the weapon away";
      else if (in.weapon != f.weapon)
        why = "another weapon";

      if (why) {
        abortFlight(why);
        return;
      }

      VrVector3 playerUnits;
      bool playerKnown = vrClimbPlayerAt(playerUnits);
      D3 player = playerKnown ? metres(playerUnits) : D3 { };

      if (f.phase == Phase::Flying) {
        // Pegar (CPVR update, Phase::Flying): a pega que fecha perto pega na hora; fechada antes de entrar no alcance vale CatchBuffer s
        int32_t first = f.releasedBy >= 0 ? f.releasedBy : 1;

        for (int32_t k = 0; k < 2 && f.phase == Phase::Flying; k++) {
          int32_t side = k == 0 ? first : 1 - first;

          if (!in.tracked[side] || in.busy[side] || now < f.noCatchUntil[side])
            continue;

          double g = 1e9, bd = 1e9;
          reachTo(metres(in.hand[side].position), g, bd);
          bool nearFly = g < NearFly || bd < NearFly;

          if (rise[side]) {
            // a pega num coldre, longe da arma, é do coldre (outra arma: a troca guarda esta)
            if (!nearFly && in.atHolster[side])
              continue;

            f.catchUntil[side] = now + g_set.catchBuffer;
            f.nearestG[side] = f.nearestB[side] = 1e9;
            g_claim[side] = true;
          }

          bool open = held[side] && now <= f.catchUntil[side];

          if (!open) {
            if (f.catchUntil[side] > 0.0 && now > f.catchUntil[side]) {
              say(str::format("VR: LooseGun: catch missed: the ", handName(side), " hand closed ", cm(f.nearestG[side]), " from the grip, ",
                cm(f.nearestB[side]), " from the body (reach ", cm(g_set.catchGrip), " / ", cm(g_set.catchBody), ")"));
              f.catchUntil[side] = 0.0;
            }

            continue;
          }

          f.nearestG[side] = std::min(f.nearestG[side], g);
          f.nearestB[side] = std::min(f.nearestB[side], bd);

          if (g < g_set.catchGrip || bd < g_set.catchBody) {
            f.phase     = Phase::Caught;
            f.catchHand = side;
            f.caughtAt  = now;
            f.fromP     = originOf(f.body, f.shape);
            f.fromQ     = f.body.q;
            g_claim[side] = true;
            f.catchUntil[0] = f.catchUntil[1] = 0.0;
            say(str::format("VR: LooseGun: catch by the ", handName(side), " hand ", num(now - f.startedAt), " s after the release, ", cm(g), " from the grip, ",
              cm(bd), " from the body (", f.body.resting ? "on the ground" : f.touched ? "after touching the world" : "in the air", "); ",
              g_relKnown[side] ? str::format("to its hold in ", num(g_set.catchEase), " s") : std::string("that hand never held it: in its hand at once")));
          }
        }
      }

      if (f.phase == Phase::Flying) {
        // O voo
        static std::vector<Impact> impacts;
        impacts.clear();
        D3 originBefore = originOf(f.body, f.shape);
        advance(f.body, f.shape, dt, impacts);

        if (!finite(f.body.p) || !std::isfinite(f.body.q.w)) {
          abortFlight("the motion became invalid");
          return;
        }

        f.originPrev = originBefore;

        for (const Impact& im : impacts) {
          if (!f.touched) {
            f.touched = true;
            say(str::format("VR: LooseGun: land at ", num(im.speed), " m/s, ", num(now - f.startedAt), " s after the release, ",
              playerKnown ? num(len(im.point - player)) : std::string("?"), " m from the player"));
          }

          if (g_set.sounds && im.speed > ImpactSound && now - f.lastSoundAt > 0.15 && f.sounds < 8) {
            if (const uint8_t* sound = impactSound()) {
              float volume = float(std::clamp(0.25 + 0.15 * im.speed, 0.25, 1.0));
              vrPlayGameSound(sound, VrGame::SoundFlag3D | VrGame::SoundFlagOneShot, units(im.point), volume, 0.95f + 0.1f * float(f.sounds % 3) * 0.5f);
              f.lastSoundAt = now;
              f.sounds++;
            }
          }
        }

        if (f.body.resting) {
          if (f.restAt < 0.0)
            f.restAt = now;

          if (!f.restSaid) {
            f.restSaid = true;
            say(str::format("VR: LooseGun: rest on the ground ", num(now - f.startedAt), " s after the release, ",
              playerKnown ? num(len(f.body.p - player)) : std::string("?"), " m from the player"));
          }
        } else {
          f.restAt = -1.0;
        }

        // CPVR fly: para casa parada no chão, longe, muito abaixo ou solta há muito tempo
        bool tooFar = playerKnown && (len(f.body.p - player) > g_set.farHome || f.body.p.z < player.z - g_set.belowHome);
        const char* home = nullptr;

        if (f.restAt >= 0.0 && now - f.restAt > g_set.restHome)
          home = "at_rest";
        else if (tooFar)
          home = f.body.p.z < player.z - g_set.belowHome ? "below" : "too_far";
        else if (now - f.startedAt > g_set.flightHome)
          home = "too_long";

        placeCopy(f.body.q, originOf(f.body, f.shape));

        if (home)
          startHome(home, player, playerKnown);

        return;
      }

      if (f.phase == Phase::Caught) {
        // Da pose em que a mão a encontrou para a de empunhar daquela mão (smoothstep + slerp), depois devolvida ao coldre / à mão
        int32_t h = f.catchHand;
        double u = g_set.catchEase > 0.0f && g_relKnown[h] && in.tracked[h] ? std::min((now - f.caughtAt) / g_set.catchEase, 1.0) : 1.0;

        if (u < 1.0) {
          VrGameRotation H = handFrame(in.hand[h]);
          VrGameRotation W = H * g_relR[h];
          VrVector3 T = in.hand[h].position + H * g_relP[h];
          double e = u * u * (3.0 - 2.0 * u);
          Q q = qslerp(f.fromQ, quatOf(W), e);
          D3 p = f.fromP + (metres(T) - f.fromP) * e;
          placeCopy(q, p);
          return;
        }

        out.catchHand = h;
        say(str::format("VR: LooseGun: back in the ", handName(h), " hand ('", f.name, "', ", num(now - f.startedAt), " s loose, ", g_raysFlight, " world rays, ",
          num(f.ms, 1), " ms in all)"));
        endFlight("caught");
        return;
      }

      if (f.phase == Phase::Home) {
        // Parada onde caiu pelo tempo do voo, depois encaixada
        placeCopy(f.body.q, originOf(f.body, f.shape));

        if (now - f.homeAt >= f.homeSpan)
          finishHome(out);
      }
    }

  }


  void vrLooseGunConfigure(const VrLooseGunSettings& settings) {
    g_set = settings;
    g_set.catchGrip   = std::clamp(g_set.catchGrip, 0.02f, 0.6f);
    g_set.catchBody   = std::clamp(g_set.catchBody, 0.02f, 0.6f);
    g_set.catchBuffer = std::clamp(g_set.catchBuffer, 0.0f, 1.0f);
    g_set.catchEase   = std::clamp(g_set.catchEase, 0.0f, 0.5f);
    g_set.restHome    = std::clamp(g_set.restHome, 0.0f, 30.0f);
    g_set.farHome     = std::clamp(g_set.farHome, 1.0f, 100.0f);
    g_set.belowHome   = std::clamp(g_set.belowHome, 1.0f, 100.0f);
    g_set.flightHome  = std::clamp(g_set.flightHome, 0.5f, 120.0f);
    g_set.homeSpeed   = std::clamp(g_set.homeSpeed, 0.1f, 50.0f);
    g_set.homeMin     = std::clamp(g_set.homeMin, 0.0f, 5.0f);
    g_set.homeMax     = std::clamp(g_set.homeMax, g_set.homeMin, 10.0f);
    g_set.minSpeed    = std::clamp(g_set.minSpeed, 0.0f, 20.0f);
    g_on = g_set.enabled;
    Logger::info(str::format("VR: LooseGun: d3d9.vrLooseGun ", g_on ? "on" : "off", "; let go slower than ", num(g_set.minSpeed), " m/s put away as before; catch ",
      cm(g_set.catchGrip), " from the grip / ", cm(g_set.catchBody), " from the body, grip kept ", num(g_set.catchBuffer), " s, to the hold in ", num(g_set.catchEase),
      " s; home after ", num(g_set.restHome), " s at rest, ", num(g_set.farHome), " m away, ", num(g_set.belowHome), " m below or ", num(g_set.flightHome),
      " s loose, waiting d / ", num(g_set.homeSpeed), " m/s (", num(g_set.homeMin), "-", num(g_set.homeMax), " s); sounds ", g_set.sounds ? "on" : "off"));
  }


  void vrSetLooseGunOn(bool on, const char* by) {
    if (on != g_on)
      Logger::info(str::format("VR: LooseGun: ", on ? "on" : "off", " (", by ? by : "?", ")"));

    g_on = on;
  }


  bool vrLooseGunOn() {
    return g_on;
  }


  bool vrLooseGunActive() {
    return g_f.phase == Phase::Flying || g_f.phase == Phase::Caught || g_f.phase == Phase::Home;
  }


  bool vrLooseGunClaims(uint32_t hand) {
    return hand < 2 && g_claim[hand];
  }


  void vrLooseGunFrameStart() {
    if (!g_ran && g_f.phase != Phase::None)
      abortFlight("the holsters' update did not run last frame");

    g_ran = false;
  }


  VrLooseGunOutput vrLooseGunFrame(const VrLooseGunInput& in) {
    VrLooseGunOutput out;
    auto t0 = std::chrono::steady_clock::now();
    double now = nowSeconds();
    g_ran = true;
    g_last = in;
    g_raysFrame = 0;

    // Depois de um carregamento: a cópia escondida lá é tirada do mundo de volta em jogo
    if (g_dropLater && in.inGame) {
      g_dropLater = false;
      unhang(g_model);
    }

    bool held[2], rise[2];

    for (uint32_t h = 0; h < 2; h++) {
      held[h] = in.tracked[h] && in.grip[h];
      rise[h] = held[h] && !g_gripWas[h];
      g_gripWas[h] = held[h];

      // Uma pega tomada para pegar a arma é nossa até abrir
      if (!held[h])
        g_claim[h] = false;
    }

    if (g_f.phase == Phase::None) {
      // A arma de fogo na mão: a pose amostrada (para a velocidade ao soltar) e como cada mão a segura
      bool sample = g_on && in.inGame && in.active && !in.stopWhy && in.out && in.shown && in.inHand && in.holder >= 0 && in.poseKnown
        && in.weapon && in.type >= 3 && in.type <= 9;

      if (!sample) {
        g_samples.clear();
      } else {
        if (in.weapon != g_sampleForm) {
          g_samples.clear();
          g_relKnown[0] = g_relKnown[1] = false;
          g_sampleForm = in.weapon;
        }

        D3 p = metres(in.pose.translate);

        if (finite(p) && (g_samples.empty() || now - g_samples.back().t > 0.0005)) {
          g_samples.push_back({ now, p, quatOf(in.pose.rotate) });

          while (!g_samples.empty() && (now - g_samples.front().t > SampleSpan || g_samples.size() > SampleMost))
            g_samples.pop_front();
        }

        uint32_t h = in.poseHand;

        if (h < 2 && in.tracked[h]) {
          VrGameRotation Ht = vrTranspose(handFrame(in.hand[h]));
          g_relR[h] = Ht * in.pose.rotate;
          g_relP[h] = Ht * (in.pose.translate - in.hand[h].position);
          g_relKnown[h] = true;
        }

        prepareModel(in.weapon);
      }
    } else if (!g_on && g_f.phase != Phase::Done) {
      abortFlight("switched off");
    } else {
      flightFrame(in, out, now, held, rise);
    }

    for (uint32_t h = 0; h < 2; h++)
      out.claim[h] = g_claim[h];

    out.keep = vrLooseGunActive() && out.catchHand < 0;

    if (g_f.phase != Phase::None || out.catchHand >= 0) {
      double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      g_f.ms += ms;
      g_f.msMost = std::max(g_f.msMost, ms);
      g_f.frames++;
    }

    return out;
  }


  bool vrLooseGunLetGo(int32_t hand, const char* zoneWhy) {
    const VrLooseGunInput& in = g_last;

    if (!g_on || g_f.phase != Phase::None)
      return false;

    auto refuse = [&] (const std::string& why) {
      say(str::format("VR: LooseGun: release refused (", why, "): put away as before"));
      return false;
    };

    if (in.type < 3 || in.type > 9 || !in.weapon)
      return false;   // não é arma de fogo: o de sempre, sem log

    if (zoneWhy)
      return refuse(str::format("let go at ", zoneWhy));

    if (hand < 0 || hand > 1)
      return refuse("not let go from its own hand (held where it is by the other hand, or left in the air 0.25 s)");

    if (!in.inGame || !in.active || in.stopWhy)
      return refuse(in.stopWhy ? in.stopWhy : "not in game on foot");

    if (vrPlayerDeadNow())
      return refuse("the player is dead");

    if (g_sampleForm != in.weapon || g_samples.size() < 2)
      return refuse("its motion in the hand is not known yet");

    if (g_model.form != in.weapon || !g_model.node || g_model.failed)
      return refuse("no copy of its model");

    if (det(in.pose.rotate) < 0.5)
      return refuse(str::format("its frame is mirrored or scaled (det ", num(det(in.pose.rotate), 3), ")"));

    D3 lo, hi;
    float sc = std::isfinite(in.poseScale) && in.poseScale > 0.05f ? in.poseScale : 1.0f;

    if (!boxOf(sc, lo, hi))
      return refuse("its shape could not be measured");

    Shape shape = shapeOfBox(lo, hi);
    double now = nowSeconds();
    D3 v, w;
    double handSpeed = 0.0;

    if (!throwOf(g_samples, now, shape.mass, v, w, handSpeed))
      return refuse("its release velocity could not be measured");

    if (len(v) < g_set.minSpeed)
      return refuse(str::format("let go at ", num(len(v)), " m/s, slower than d3d9.vrLooseGunMinSpeed ", num(g_set.minSpeed)));

    const Sample& last = g_samples.back();
    uint8_t* cell = playerCell();

    if (!cell)
      return refuse("the player's cell is not known");

    if (!hang(g_model))
      return refuse("the world's scene graph is not there");

    Flight f;
    f.phase      = Phase::Flying;
    f.weapon     = in.weapon;
    f.formId     = g_model.formId;
    f.name       = g_model.name;
    f.shape      = shape;
    f.scale      = sc;
    f.body       = fromGrip(last.p, last.q, v, w, shape);
    f.startedAt  = now;
    f.originPrev = last.p;
    f.releasedBy = hand;
    f.noCatchUntil[hand] = now + NoCatchAfter;
    f.cell       = cell;
    f.releaseSpeed = len(v);
    g_f = f;
    g_raysFlight = 0;
    g_raysCapSaid = false;
    g_flights++;
    placeCopy(g_f.body.q, originOf(g_f.body, g_f.shape));
    say(str::format("VR: LooseGun: release #", g_flights, " '", f.name, "' by the ", handName(hand), " hand v=", num(len(v)), " m/s w=", num(len(w), 1),
      " rad/s (the gun ", num(handSpeed), " m/s in its last frame); box ", cm(shape.size.x), " x ", cm(shape.size.y), " x ", cm(shape.size.z), ", ",
      num(shape.mass), " kg, ", shape.probes.size(), " probes; the game keeps it drawn and hidden, no shots"));
    return true;
  }


  void vrLooseGunAfterHolsters() {
    if (g_f.phase != Phase::Done)
      return;

    // A cópia some no quadro em que "Armas no corpo" mostra a arma no coldre (até 0,25 s depois do guardar); com ele desligado, já
    bool visOn = vrVisHolsterGet(VisEnabled) > 0.5f;
    bool shown = visOn && g_f.formId && vrVisHolsterShowsForm(g_f.formId);

    if (shown || !visOn || nowSeconds() - g_f.doneAt > 0.25) {
      say(str::format("VR: LooseGun: the copy hidden ", shown ? "as 'Armas no corpo' shows it on the body" : !visOn ? "('Armas no corpo' off)"
        : "('Armas no corpo' does not show it there)", ", ", g_f.doneFrames, " frame(s) after the put away"));
      endFlight("home");
      return;
    }

    g_f.doneFrames++;
  }


  void vrLooseGunLoading(const char* why) {
    if (g_f.phase != Phase::None)
      say(str::format("VR: LooseGun: ", why ? why : "loading", ": the copy hidden at once (taken out of the world back in game)"));

    // Nada do mundo mexido no carregamento: só escondida; tirada do grafo de volta em jogo
    if (g_model.node && g_model.hung) {
      setCulled(g_model.node, true);
      g_dropLater = true;
    }

    g_f.phase = Phase::None;
    g_samples.clear();
    g_sampleForm = nullptr;
    g_claim[0] = g_claim[1] = false;
  }

}
