/*
 * Lógica adaptada de cyberpunk-vr-port, Copyright (c) 2026 dariulone, licença MIT
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 *
 * (O FNVVR inteiro é GPL-3; ver vr_trigger_hands.h para o que veio de onde.)
 */
#include "vr_trigger_hands.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_math.h"
#include "vr_weapon_drawn.h"

namespace dxvk {

  uint64_t vrPlayerShotStamp();   // vr_weapon_hand.cpp: o último tiro do jogador (createProjectileHook), um carimbo do steady_clock

  namespace {

    using Clock = std::chrono::steady_clock;

    constexpr float TwoPi = 6.2831853f;
    constexpr float Deg   = 57.29578f;

    template<typename T>
    T field(const uint8_t* object, uintptr_t offset) {
      return *reinterpret_cast<const T*>(object + offset);
    }

    // One-Euro: alpha = 1 / (1 + tau / dt), tau = 1 / (2 pi fc) (hand_filter.rs one_euro_alpha)
    float oneEuroAlpha(float cutoffHz, float dt) {
      float tau = 1.0f / (TwoPi * std::max(cutoffHz, 1e-4f));
      return std::clamp(1.0f / (1.0f + tau / std::max(dt, 1e-5f)), 0.0f, 1.0f);
    }

    float quatAngleDeg(const VrQuaternion& a, const VrQuaternion& b) {
      float d = std::abs(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w);
      return 2.0f * std::acos(std::clamp(d, 0.0f, 1.0f)) * Deg;
    }

    float vecAngle(const VrVector3& a, const VrVector3& b) {
      return std::acos(std::clamp(vrDot(a, b), -1.0f, 1.0f));
    }

    VrVector3 unitOr(const VrVector3& v, const VrVector3& fallback) {
      float l = vrLength(v);
      return l > 1e-6f ? v * (1.0f / l) : fallback;
    }

    // ---------------------------------------------------------------------------------------------------------------------
    // 1. O gatilho (cvr-input lib.rs TriggerProfile / WeaponTrigger::update_with / FingerAction::sample_buffered)

    struct TriggerProfile {
      float       lo, hi, brk, rst;
      const char* name;

      float remap(float raw) const {
        return std::clamp((raw - lo) / std::max(hi - lo, 0.01f), 0.0f, 1.0f);
      }
    };

    // Os perfis do relatório (§2.1); o da pistola vem das chaves (o padrão de quem não tem perfil)
    TriggerProfile g_pistol   { 0.08f, 0.94f, 0.72f, 0.48f, "pistol (semi)" };
    constexpr TriggerProfile ProfRifle    { 0.08f, 0.94f, 0.72f, 0.45f, "rifle/shotgun/launcher (semi)" };
    constexpr TriggerProfile ProfAuto     { 0.08f, 0.94f, 0.68f, 0.45f, "automatic" };
    constexpr TriggerProfile ProfRevolver { 0.10f, 0.92f, 0.82f, 0.35f, "revolver (double action)" };

    // Tipos de animação das armas do FNV (TESObjectWEAP +0xF4; findings/weapon.md): 3 pistola, 4 pistola de energia, 5 rifle,
    // 6 rifle automático, 7 rifle de energia, 8 de alça, 9 lançador. 0-2 corpo a corpo, 10-13 granada / mina / arremesso (fora)
    constexpr int8_t TypePistol       = 3;
    constexpr int8_t TypePistolEnergy = 4;
    constexpr int8_t TypeAutomatic    = 6;
    constexpr int8_t TypeLauncher     = 9;

    bool  g_trigOn       = true;    // d3d9.vrTriggerHysteresis (o menu vence)
    bool  g_trigProfiles = true;    // d3d9.vrTriggerProfiles
    float g_tapMs        = 90.0f;   // d3d9.vrTriggerTapMs (0 = sem buffer)

    struct TriggerState {
      bool        active = false, down = false, ready = false;
      bool        pending = false;
      Clock::time_point pendingAt;
      uint64_t    shotAtBreak = 0;
      const void* form = nullptr;
      const TriggerProfile* profile = nullptr;
      bool        revolverSeen = false;   // a arma desta forma já foi vista como revólver (actionRoll só vale com o modelo medido)
      bool        fallbackSaid = false;
      bool        workingSaid = false;
      // registro com taxa limitada
      Clock::time_point fireSaidAt, rearmSaidAt, sumAt = Clock::now();
      uint32_t    fires = 0, rearms = 0, firesQuiet = 0, rearmsQuiet = 0;
      uint32_t    tapsHeld = 0, tapsExpired = 0, differ = 0, frames = 0;
      uint32_t    lines = 0;
      float       tapHeldMsMax = 0.0f;
    };
    TriggerState g_trig;

    // O valor analógico de cada gatilho, como a última leitura do backend o deu (vrTriggerNoteAnalog)
    struct AnalogTrigger {
      bool  known = false;
      bool  active = false;
      float value = 0.0f;
    };
    AnalogTrigger g_analog[2];

    constexpr uint32_t TriggerLinesMost = 3000;

    void trigLine(const std::string& text) {
      if (g_trig.lines < TriggerLinesMost) {
        g_trig.lines++;
        Logger::info(text);
      }
    }

    // A arma da mão do jogador: forma, tipo, automática
    struct HeldWeapon {
      const uint8_t* form = nullptr;
      int8_t         type = -1;
      bool           automatic = false;
    };

    HeldWeapon heldWeapon() {
      HeldWeapon w;
      int32_t type = -1;
      w.form = VrWeaponDrawn::equippedWeapon(type);

      if (!w.form)
        return w;

      w.type      = int8_t(type);
      // TESObjectWEAP::IsAutomaticWeapon (0x00524B40) testa este bit
      w.automatic = (field<uint8_t>(w.form, VrGame::WeaponFlags) & VrGame::WeaponFlagAutomatic) != 0;
      return w;
    }

    std::string weaponName(const uint8_t* form) {
      auto name = form ? field<const char*>(form, VrGame::WeaponFullName) : nullptr;
      return name && *name ? std::string(name) : std::string("(no name)");
    }

    const TriggerProfile& profileFor(const HeldWeapon& w, bool revolver) {
      if (!g_trigProfiles)
        return g_pistol;

      if (revolver)
        return ProfRevolver;

      if (w.automatic || w.type == TypeAutomatic)
        return ProfAuto;

      if (w.type == TypePistol || w.type == TypePistolEnergy)
        return g_pistol;

      return ProfRifle;
    }

    // A máquina recomeça (a arma e o perfil ficam lembrados: voltar do Pip-Boy com a mesma arma não repete a linha do perfil)
    void trigReset() {
      g_trig.active  = false;
      g_trig.down    = false;
      g_trig.ready   = false;
      g_trig.pending = false;
    }

    // ---------------------------------------------------------------------------------------------------------------------
    // 2. As mãos (hand_filter.rs OneEuroPoseFilter)

    bool  g_handOn   = true;     // d3d9.vrHandSmoothing (o menu vence)
    float g_posHz    = 20.0f;    // d3d9.vrHandSmoothingPosHz
    float g_posBeta  = 0.08f;    // d3d9.vrHandSmoothingPosBeta (por m/s)
    float g_rotHz    = 3.5f;     // d3d9.vrHandSmoothingRotHz
    float g_rotBeta  = 0.025f;   // d3d9.vrHandSmoothingRotBeta (por grau/s)

    struct HandFilter {
      bool         on = false;
      VrVector3    rawP;
      VrQuaternion rawQ;
      VrVector3    p;
      VrQuaternion q;
    };
    HandFilter g_hands[VrHandCount];

    // 09/12 (armas0912; MODWVR 1.2 FUN_108a1490, cfg +0x5C..+0x68 lidos no construtor FUN_100aa6c0): d3d9.vrHandSmoothingModwvr. O One-Euro dele
    // nas poses dos controles: corte = (fHandSmoothHz 1,0 + beta x velocidade) x 2 pi, beta 20 (m/s) na posição e 5 (rad/s) na rotação; a
    // velocidade é a derivada filtrada a 1 Hz (0x10dd61a0 = 1/2pi); alpha = 1 / (1 + (1/(2 pi fc)) / dt); dt fora de 1e-4..0,1 s ou um salto de
    // mais de 0,5 m (0x10aa2a30) recomeçam da pose crua; rotação por nlerp no mesmo hemisfério
    bool  g_handModwvr = true;
    constexpr float MwMinHz = 1.0f, MwMoveBeta = 20.0f, MwTurnBeta = 5.0f, MwDerivHz = 1.0f, MwJump = 0.5f, MwDtMin = 1e-4f, MwDtMax = 0.1f;

    struct MwHandFilter {
      bool         on = false;
      VrVector3    p;
      VrQuaternion q;
      VrVector3    dp;    // a derivada da posição, filtrada (m/s)
      VrVector3    dw;    // a velocidade angular, filtrada (rad/s)
    };
    MwHandFilter g_mwHands[VrHandCount];

    float mwAlpha(float cutoffHz, float dt) {
      return 1.0f / (1.0f + (1.0f / (TwoPi * std::max(cutoffHz, 1e-6f))) / dt);
    }
    Clock::time_point g_handAt;
    bool g_handHasAt = false;

    struct HandSum {
      uint32_t frames = 0, resets = 0;
      double   fcPos = 0.0, fcRot = 0.0, gapMm = 0.0, gapDeg = 0.0;
      float    gapMmMax = 0.0f, gapDegMax = 0.0f;
    };
    HandSum g_handSum;
    Clock::time_point g_handSumAt = Clock::now();
    uint32_t g_handLines = 0;

    // ---------------------------------------------------------------------------------------------------------------------
    // 3. Two-Hand Focus (hand_filter.rs OneEuroQuatFilter + two_hand.rs: o liga-desliga é nosso, ver o .h)

    bool  g_focusOn       = true;    // d3d9.vrTwoHandFocus (o menu vence)
    float g_focusHz       = 0.2f;    // d3d9.vrTwoHandFocusHz (min_cutoff)
    float g_focusBeta     = 0.02f;   // d3d9.vrTwoHandFocusBeta (por grau/s)
    float g_focusDCut     = 1.0f;    // d3d9.vrTwoHandFocusDCutoff (passa-baixa da velocidade angular)
    float g_focusStillDeg = 1.0f;    // d3d9.vrTwoHandFocusStillDeg: a arma "parada" = a 1 grau da sua média de 1 Hz
    float g_focusMoveDeg  = 2.5f;    // d3d9.vrTwoHandFocusMoveDeg: mexeu (solta o Focus)
    float g_focusHoldS    = 0.3f;    // d3d9.vrTwoHandFocusHoldS: parada por tanto tempo para ligar
    bool  g_focusAtEye    = true;    // d3d9.vrTwoHandFocusAtEye: só com a arma na altura do olho

    constexpr float FocusClearRate = 4.0f;   // two_hand.rs FOCUS_CLEAR_RATE: o peso cai 4 por segundo (0,25 s)

    struct FocusState {
      bool      filterOn = false;
      VrVector3 rawF, rawU, outF, outU;
      float     velDeg = 0.0f;
      float     strength = 0.0f;
      bool      engaged = false;
      float     stillFor = 0.0f;
      bool      slowOn = false;
      VrVector3 slowF;
      Clock::time_point onAt;
      uint32_t  lines = 0;
    };
    FocusState g_focus;

    void focusLine(const std::string& text) {
      if (g_focus.lines < 2000) {
        g_focus.lines++;
        Logger::info(text);
      }
    }

  }


  void vrTriggerHandsConfigure(
          bool    triggerOn,
          bool    triggerProfiles,
          float   remapLo,
          float   remapHi,
          float   breakPos,
          float   resetPos,
          float   tapMs,
          bool    handOn,
          float   posHz,
          float   posBeta,
          float   rotHz,
          float   rotBeta,
          bool    focusOn,
          float   focusHz,
          float   focusBeta,
          float   focusDCutoff,
          float   focusStillDeg,
          float   focusMoveDeg,
          float   focusHoldS,
          bool    focusAtEye) {
    g_trigOn       = triggerOn;
    g_trigProfiles = triggerProfiles;
    g_pistol.lo    = std::clamp(remapLo, 0.0f, 0.5f);
    g_pistol.hi    = std::clamp(remapHi, g_pistol.lo + 0.05f, 1.0f);
    g_pistol.brk   = std::clamp(breakPos, 0.05f, 1.0f);
    g_pistol.rst   = std::clamp(resetPos, 0.0f, g_pistol.brk - 0.02f);
    g_tapMs        = std::clamp(tapMs, 0.0f, 300.0f);

    g_handOn  = handOn;
    g_posHz   = std::clamp(posHz, 0.1f, 200.0f);
    g_posBeta = std::clamp(posBeta, 0.0f, 10.0f);
    g_rotHz   = std::clamp(rotHz, 0.1f, 200.0f);
    g_rotBeta = std::clamp(rotBeta, 0.0f, 10.0f);

    g_focusOn       = focusOn;
    g_focusHz       = std::clamp(focusHz, 0.01f, 30.0f);
    g_focusBeta     = std::clamp(focusBeta, 0.0f, 10.0f);
    g_focusDCut     = std::clamp(focusDCutoff, 0.05f, 30.0f);
    g_focusStillDeg = std::clamp(focusStillDeg, 0.05f, 30.0f);
    g_focusMoveDeg  = std::clamp(focusMoveDeg, g_focusStillDeg, 60.0f);
    g_focusHoldS    = std::clamp(focusHoldS, 0.0f, 5.0f);
    g_focusAtEye    = focusAtEye;

    Logger::info(str::format("VR: Trigger: hysteresis ", triggerOn ? "ON" : "off", " (d3d9.vrTriggerHysteresis): with a firearm drawn the right trigger's analog value, remapped ",
      g_pistol.lo, "-", g_pistol.hi, ", fires at ", g_pistol.brk, " and rearms under ", g_pistol.rst, " (pistol; d3d9.vrTriggerRemapLo/Hi, vrTriggerBreak/Reset); profiles by weapon type ",
      triggerProfiles ? "on (rifle/shotgun 0.72/0.45, automatic 0.68/0.45, revolver 0.10-0.92 0.82/0.35)" : "off (the pistol's for all)",
      "; tap buffer ", g_tapMs, " ms (d3d9.vrTriggerTapMs; 0 = none)"));
    Logger::info(str::format("VR: Hand filter: ", handOn ? "ON" : "off", " (d3d9.vrHandSmoothing): One-Euro on each controller's pose in the room's space, position ",
      g_posHz, " Hz + ", g_posBeta, " x m/s, rotation ", g_rotHz, " Hz + ", g_rotBeta, " x deg/s"));
    Logger::info(str::format("VR: Focus: two-hand focus ", focusOn ? "ON" : "off", " (d3d9.vrTwoHandFocus): both hands on a firearm",
      g_focusAtEye ? ", raised to the eye" : "", " and held still (within ", g_focusStillDeg, " deg of its 1 Hz mean for ", g_focusHoldS, " s; released past ",
      g_focusMoveDeg, " deg): its turn through a One-Euro of ", g_focusHz, " Hz + ", g_focusBeta, " x deg/s (d_cutoff ", g_focusDCut,
      " Hz), back to normal in 0.25 s; not while sighting through a scope (its own filter)"));
  }


  void vrSetTriggerHysteresis(bool on, const char* source) {
    if (on != g_trigOn)
      Logger::info(str::format("VR: Trigger: hysteresis ", on ? "ON" : "off", " (", source ? source : "?", ")"));

    g_trigOn = on;

    if (!on)
      trigReset();
  }


  bool vrTriggerHysteresisOn() {
    return g_trigOn;
  }


  void vrSetHandSmoothing(bool on, const char* source) {
    if (on != g_handOn)
      Logger::info(str::format("VR: Hand filter: ", on ? "ON" : "off", " (", source ? source : "?", ")"));

    g_handOn = on;
  }


  bool vrHandSmoothingOn() {
    return g_handOn;
  }


  void vrHandSmoothingModwvrConfigure(bool on) {
    g_handModwvr = on;

    for (MwHandFilter& m : g_mwHands)
      m.on = false;

    Logger::info(str::format("VR: Hand filter MODWVR (armas0912): ", on ? "ON" : "off", " (d3d9.vrHandSmoothingModwvr): ",
      on ? "with the hand filter on (the VR menu's 'MÃ£os: suavizar tremor' still turns it off) the controllers' poses go through MODWVR 1.2's One-Euro "
           "(FUN_108a1490): min cutoff 1 Hz, beta 20 per m/s (position) / 5 per rad/s (rotation), derivative cutoff 1 Hz, restart past 0.5 m; "
           "'Estabilizar armas na mÃ£o' (two hands, off by default) unchanged on top"
         : "the 07/12 filter (d3d9.vrHandSmoothingPos/RotHz)"));
  }


  bool vrHandSmoothingModwvrOn() {
    return g_handModwvr;
  }


  bool vrTriggerAnalogValue(uint32_t hand, float& value) {
    if (hand >= 2 || !g_analog[hand].known || !g_analog[hand].active) {
      value = 0.0f;
      return false;
    }

    value = g_analog[hand].value;
    return true;
  }


  void vrSetTwoHandFocus(bool on, const char* source) {
    if (on != g_focusOn)
      Logger::info(str::format("VR: Focus: two-hand focus ", on ? "ON" : "off", " (", source ? source : "?", ")"));

    g_focusOn = on;
  }


  bool vrTwoHandFocusOn() {
    return g_focusOn;
  }


  void vrTriggerNoteAnalog(uint32_t hand, bool active, float value) {
    if (hand >= 2)
      return;

    g_analog[hand].known  = true;
    g_analog[hand].active = active;
    g_analog[hand].value  = std::isfinite(value) ? value : 0.0f;
  }


  void vrHandSmoothingApply(VrInputState& input) {
    Clock::time_point now = Clock::now();
    float dt = g_handHasAt ? std::chrono::duration<float>(now - g_handAt).count() : 0.0f;
    g_handAt = now;
    g_handHasAt = true;

    // Desligado, uma pausa longa (tela de carregar) ou o runtime mudou o espaço do rastreamento: recomeça da pose crua
    bool restart = !g_handOn || dt > 0.25f || input.recentred;

    for (uint32_t h = 0; h < VrHandCount; h++) {
      HandFilter& f = g_hands[h];
      VrControllerState& c = input.controllers[h];

      if (restart || !c.isActive) {
        if (f.on && g_handOn)
          g_handSum.resets++;

        f.on = false;
        g_mwHands[h].on = false;
      }

      if (!g_handOn || !c.isActive)
        continue;

      const VrPose raw = c.gripPose;

      // 09/12 (armas0912, d3d9.vrHandSmoothingModwvr): o filtro do MODWVR (ver g_handModwvr)
      if (g_handModwvr) {
        MwHandFilter& m = g_mwHands[h];
        float fcPos = MwMinHz, fcRot = MwMinHz;

        if (!m.on || dt <= MwDtMin || dt > MwDtMax || vrLength(raw.position - m.p) > MwJump) {
          if (m.on)
            g_handSum.resets++;

          m.on = true;
          m.p  = raw.position;
          m.q  = raw.orientation;
          m.dp = VrVector3 { };
          m.dw = VrVector3 { };
        } else {
          float ad = mwAlpha(MwDerivHz, dt);
          m.dp = m.dp + ((raw.position - m.p) * (1.0f / dt) - m.dp) * ad;

          VrQuaternion r = raw.orientation;

          if (m.q.x * r.x + m.q.y * r.y + m.q.z * r.z + m.q.w * r.w < 0.0f)
            r = VrQuaternion { -r.x, -r.y, -r.z, -r.w };

          VrQuaternion rel = r * vrConjugate(m.q);

          if (rel.w < 0.0f)
            rel = VrQuaternion { -rel.x, -rel.y, -rel.z, -rel.w };

          VrVector3 v = { rel.x, rel.y, rel.z };
          float s = vrLength(v);
          VrVector3 turn = s >= 1e-9f ? v * (2.0f * std::asin(std::min(s, 1.0f)) / s) : VrVector3 { };
          m.dw = m.dw + (turn * (1.0f / dt) - m.dw) * ad;

          fcPos = MwMinHz + MwMoveBeta * vrLength(m.dp);
          fcRot = MwMinHz + MwTurnBeta * vrLength(m.dw);
          float aPos = mwAlpha(fcPos, dt);
          float aRot = mwAlpha(fcRot, dt);
          m.p = m.p + (raw.position - m.p) * aPos;
          VrQuaternion q = { m.q.x + (r.x - m.q.x) * aRot, m.q.y + (r.y - m.q.y) * aRot, m.q.z + (r.z - m.q.z) * aRot, m.q.w + (r.w - m.q.w) * aRot };
          m.q = vrNormalize(q);
        }

        VrPose filtered;
        filtered.position    = m.p;
        filtered.orientation = m.q;
        c.aimPose  = vrCompose(filtered, vrCompose(vrInverse(raw), c.aimPose));
        c.gripPose = filtered;

        float gapMm  = vrLength(m.p - raw.position) * 1000.0f;
        float gapDeg = quatAngleDeg(m.q, raw.orientation);
        g_handSum.frames++;
        g_handSum.fcPos  += fcPos;
        g_handSum.fcRot  += fcRot;
        g_handSum.gapMm  += gapMm;
        g_handSum.gapDeg += gapDeg;
        g_handSum.gapMmMax  = std::max(g_handSum.gapMmMax, gapMm);
        g_handSum.gapDegMax = std::max(g_handSum.gapDegMax, gapDeg);
        continue;
      }

      if (!f.on) {
        f.on   = true;
        f.rawP = raw.position;
        f.rawQ = raw.orientation;
        f.p    = raw.position;
        f.q    = raw.orientation;
        continue;
      }

      float step = std::min(dt, 0.1f);   // hand_filter.rs MAX_DT
      float moved = vrLength(raw.position - f.rawP);
      float turned = quatAngleDeg(raw.orientation, f.rawQ);

      // Um salto de mais de 0,5 m ou 90 graus num quadro (o rastreamento perdeu e voltou): da pose crua
      if (moved > 0.5f || turned > 90.0f) {
        f.rawP = f.p = raw.position;
        f.rawQ = f.q = raw.orientation;
        g_handSum.resets++;
        continue;
      }

      // dt zero (duas leituras no mesmo instante): mantém a filtrada (hand_filter.rs devolve a filtrada)
      float fcPos = g_posHz, fcRot = g_rotHz;

      if (step > 1e-5f) {
        fcPos = g_posHz + g_posBeta * (moved / step);
        fcRot = g_rotHz + g_rotBeta * (turned / step);
        float aPos = oneEuroAlpha(fcPos, step);
        float aRot = oneEuroAlpha(fcRot, step);

        f.rawP = raw.position;
        f.rawQ = raw.orientation;
        f.p    = f.p + (raw.position - f.p) * aPos;
        f.q    = vrNormalize(vrSlerp(f.q, raw.orientation, aRot));
      }

      VrPose filtered;
      filtered.position    = f.p;
      filtered.orientation = f.q;

      // A pose de mira (aim) presa ao grip como no controle: o mesmo deslocamento
      c.aimPose  = vrCompose(filtered, vrCompose(vrInverse(raw), c.aimPose));
      c.gripPose = filtered;

      float gapMm  = vrLength(f.p - raw.position) * 1000.0f;
      float gapDeg = quatAngleDeg(f.q, raw.orientation);
      g_handSum.frames++;
      g_handSum.fcPos  += fcPos;
      g_handSum.fcRot  += fcRot;
      g_handSum.gapMm  += gapMm;
      g_handSum.gapDeg += gapDeg;
      g_handSum.gapMmMax  = std::max(g_handSum.gapMmMax, gapMm);
      g_handSum.gapDegMax = std::max(g_handSum.gapDegMax, gapDeg);
    }

    // 'VR: Hand filter' a cada 10 s (com o filtro ligado)
    if (now - g_handSumAt >= std::chrono::seconds(10)) {
      if (g_handOn && g_handSum.frames && g_handLines < 400) {
        g_handLines++;
        double n = g_handSum.frames;
        Logger::info(str::format("VR: Hand filter fc pos ", g_handSum.fcPos / n, " Hz, rot ", g_handSum.fcRot / n, " Hz (mean over 10 s, both hands); the shown hand ",
          g_handSum.gapMm / n, " mm / ", g_handSum.gapDeg / n, " deg from the raw one on average (most ", g_handSum.gapMmMax, " mm / ", g_handSum.gapDegMax,
          " deg); ", g_handSum.resets, " restart(s)"));
      }

      g_handSum = HandSum();
      g_handSumAt = now;
    }
  }


  void vrTriggerApply(VrInputState& input, bool inGame, bool revolver, bool skip) {
    TriggerState& t = g_trig;
    Clock::time_point now = Clock::now();

    if (!g_trigOn || !input.hasActions || !inGame || skip) {
      trigReset();
      return;
    }

    HeldWeapon w = heldWeapon();
    bool firearm = w.form && w.type >= TypePistol && w.type <= TypeLauncher && VrWeaponDrawn::weaponOut();

    if (!firearm) {
      trigReset();
      return;
    }

    const VrControllerState& c = input.controllers[uint32_t(VrHand::Right)];
    const AnalogTrigger& analog = g_analog[uint32_t(VrHand::Right)];

    // O runtime não dá o valor analógico do gatilho direito (só o botão; outro backend, ou a ação float sem vínculo): o botão dele, como antes
    if (!analog.known || !analog.active || !c.isActive) {
      if (!t.fallbackSaid) {
        t.fallbackSaid = true;
        Logger::warn(str::format("VR: Trigger: the runtime gives no analog value for the right trigger (only its button",
          !analog.known ? "; this backend does not read it" : !c.isActive ? "; the controller not tracked" : "; the float action not active",
          "): the hysteresis is not used, the runtime's own button fires as before"));
      }

      trigReset();
      return;
    }

    if (t.form != w.form)
      t.revolverSeen = false;

    t.revolverSeen = t.revolverSeen || revolver;
    const TriggerProfile& p = profileFor(w, t.revolverSeen);

    // Arma nova (ou o revólver reconhecido depois do 1º quadro desenhado): a máquina recomeça
    if (t.form != w.form || t.profile != &p) {
      trigReset();
      t.form = w.form;
      t.profile = &p;
      trigLine(str::format("VR: Trigger profile ", p.name, " for '", weaponName(w.form), "' (type ", int32_t(w.type), w.automatic ? ", automatic" : "",
          "): remap ", p.lo, "-", p.hi, ", fire at ", p.brk, ", rearm under ", p.rst));

      if (!t.workingSaid) {
        t.workingSaid = true;
        Logger::info("VR: Trigger: the right trigger's analog value is read: the hysteresis drives the right trigger's fire");
      }
    }

    bool runtimeDown = input.actions.isPressed(VrAction::Attack);
    float raw = std::clamp(analog.value, 0.0f, 1.0f);
    float pos = p.remap(raw);

    if (!t.active) {
      t.active = true;
      t.down   = false;
      // Puxada já segurada ao sacar / ao voltar do menu: só depois de soltar
      t.ready  = pos <= p.rst;

      if (!t.ready)
        trigLine(str::format("VR: Trigger held (v=", raw, ") when the gun came up: no shot until it is let go under ", p.rst));
    }

    bool broke = false;

    if (pos <= p.rst) {
      if (t.down) {
        t.rearms++;

        if (now - t.rearmSaidAt >= std::chrono::milliseconds(250)) {
          trigLine(str::format("VR: Trigger rearm v=", raw, " (pos ", pos, " <= ", p.rst, ", ", p.name, ")",
            t.rearmsQuiet ? str::format(" +", t.rearmsQuiet, " not logged") : std::string()));
          t.rearmSaidAt = now;
          t.rearmsQuiet = 0;
        } else {
          t.rearmsQuiet++;
        }
      }

      t.down  = false;
      t.ready = true;
    } else if (t.ready && pos >= p.brk) {
      t.down  = true;
      t.ready = false;
      broke   = true;
      t.fires++;

      if (now - t.fireSaidAt >= std::chrono::milliseconds(250)) {
        trigLine(str::format("VR: Trigger fire v=", raw, " (pos ", pos, " >= ", p.brk, ", ", p.name, ")",
          t.firesQuiet ? str::format(" +", t.firesQuiet, " not logged") : std::string()));
        t.fireSaidAt = now;
        t.firesQuiet = 0;
      } else {
        t.firesQuiet++;
      }
    }

    // O buffer: um break novo segura o Attack até o tiro do jogo ou g_tapMs (FingerAction::sample_buffered, BUFFER_TTL_MS 90)
    if (broke && g_tapMs > 0.0f) {
      t.pending     = true;
      t.pendingAt   = now;
      t.shotAtBreak = vrPlayerShotStamp();
    }

    if (t.pending) {
      float age = std::chrono::duration<float, std::milli>(now - t.pendingAt).count();

      if (vrPlayerShotStamp() != t.shotAtBreak) {
        t.pending = false;

        // O dedo já tinha soltado: o buffer foi o que segurou até o tiro
        if (!t.down) {
          t.tapsHeld++;
          t.tapHeldMsMax = std::max(t.tapHeldMsMax, age);
        }
      } else if (age > g_tapMs) {
        t.pending = false;

        if (!t.down)
          t.tapsExpired++;
      }
    }

    bool out = t.down || t.pending;
    input.actions.setPressed(VrAction::Attack, out);

    t.frames++;
    t.differ += out != runtimeDown ? 1u : 0u;

    if (now - t.sumAt >= std::chrono::seconds(10)) {
      if (t.fires || t.tapsHeld || t.tapsExpired)
        trigLine(str::format("VR: Trigger over 10 s: ", t.fires, " fire(s), ", t.rearms, " rearm(s); tap buffer: ", t.tapsHeld,
          " quick tap(s) held until the shot (longest ", t.tapHeldMsMax, " ms), ", t.tapsExpired, " expired without a shot; ", t.differ, " of ", t.frames,
          " frames differ from the runtime's own button"));

      t.fires = t.rearms = t.tapsHeld = t.tapsExpired = t.differ = t.frames = 0;
      t.tapHeldMsMax = 0.0f;
      t.sumAt = now;
    }
  }


  void vrTwoHandFocusReset() {
    FocusState& s = g_focus;

    if (s.engaged)
      focusLine(str::format("VR: Focus off (no hand on the gun's placement) after ", std::chrono::duration<float>(Clock::now() - s.onAt).count(), " s"));

    uint32_t lines = s.lines;
    s = FocusState();
    s.lines = lines;
  }


  float vrTwoHandFocusStep(VrVector3& forward, VrVector3& up, bool bothHands, bool atEye, bool sighting, float dt) {
    FocusState& s = g_focus;
    float step = std::clamp(dt, 0.0f, 0.1f);
    VrVector3 rawF = forward, rawU = up;

    if (!g_focusOn) {
      if (s.engaged || s.strength > 0.0f)
        focusLine("VR: Focus off (switched off)");

      uint32_t lines = s.lines;
      s = FocusState();
      s.lines = lines;
      return 0.0f;
    }

    // A arma parada: o ângulo entre a frente crua e a sua média de 1 Hz (o tremor se cancela na média, o movimento não)
    if (!s.slowOn) {
      s.slowOn = true;
      s.slowF  = rawF;
    } else {
      s.slowF = unitOr(s.slowF + (rawF - s.slowF) * oneEuroAlpha(1.0f, std::max(step, 1e-4f)), rawF);
    }

    float offDeg = vecAngle(rawF, s.slowF) * Deg;
    bool want = bothHands && !sighting && (atEye || !g_focusAtEye);

    if (!want) {
      if (s.engaged)
        focusLine(str::format("VR: Focus off (", !bothHands ? "a hand left the gun" : sighting ? "sighting through the scope" : "the gun left the eye", ") after ",
          std::chrono::duration<float>(Clock::now() - s.onAt).count(), " s"));

      s.engaged  = false;
      s.stillFor = 0.0f;
    } else if (!s.engaged) {
      s.stillFor = offDeg < g_focusStillDeg ? s.stillFor + step : 0.0f;

      if (s.stillFor >= g_focusHoldS) {
        s.engaged = true;
        s.onAt = Clock::now();
        focusLine(str::format("VR: Focus on (both hands, ", atEye ? "at the eye" : "anywhere", ", still ", s.stillFor, " s within ", g_focusStillDeg, " deg)"));
      }
    } else if (offDeg > g_focusMoveDeg) {
      s.engaged  = false;
      s.stillFor = 0.0f;
      focusLine(str::format("VR: Focus off (the gun moved ", offDeg, " deg from its mean) after ", std::chrono::duration<float>(Clock::now() - s.onAt).count(), " s"));
    }

    // two_hand.rs: ligado = força 1 na hora; solto = cai 4 por segundo
    if (s.engaged)
      s.strength = 1.0f;
    else
      s.strength = std::max(s.strength - FocusClearRate * step, 0.0f);

    if (s.strength <= 0.0f) {
      s.filterOn = false;
      s.velDeg   = 0.0f;
      return 0.0f;
    }

    // Semeado com a pose atual: sem salto ao ligar
    if (!s.filterOn) {
      s.filterOn = true;
      s.rawF = s.outF = rawF;
      s.rawU = s.outU = rawU;
      s.velDeg = 0.0f;
      return s.strength;
    }

    float rawStep = std::max(vecAngle(s.rawF, rawF), vecAngle(s.rawU, rawU));

    // Um giro de mais de 17 graus num quadro (giro em degrau): da pose crua
    if (rawStep > 0.3f || step <= 1e-5f) {
      s.rawF = s.outF = rawF;
      s.rawU = s.outU = rawU;
      s.velDeg = 0.0f;
      return s.strength;
    }

    s.rawF = rawF;
    s.rawU = rawU;
    s.velDeg += oneEuroAlpha(g_focusDCut, step) * (rawStep * Deg / step - s.velDeg);
    float alpha = oneEuroAlpha(g_focusHz + g_focusBeta * s.velDeg, step);

    // out = slerp(cru, filtrado, força x (1 - alpha)); o filtrado passa a ser a saída (OneEuroQuatFilter::step)
    float k = s.strength * (1.0f - alpha);
    VrVector3 f = unitOr(rawF + (s.outF - rawF) * k, rawF);
    VrVector3 u = rawU + (s.outU - rawU) * k;
    u = unitOr(u - f * vrDot(u, f), rawU);
    s.outF = f;
    s.outU = u;
    forward = f;
    up      = u;
    return s.strength;
  }

}
