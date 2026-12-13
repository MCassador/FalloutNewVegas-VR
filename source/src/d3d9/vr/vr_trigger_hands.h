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
 * (O FNVVR inteiro é GPL-3; este arquivo traduz para C++ a lógica do Rust de cyberpunk-vr-port 0.2.8.5:
 *  cvr-input/src/lib.rs WeaponTrigger / TriggerProfile / FingerAction, cvr-body/src/hand_filter.rs OneEuroPoseFilter /
 *  OneEuroQuatFilter. Referência: C:\src\fnv-re\ref-cyberpunkvr\FISICA-ARMAS-CYBERPUNKVR.md §2.)
 */
#pragma once

#include <cstdint>

#include "vr_types.h"

namespace dxvk {

  /**
   * \brief 07/12 (gatilho0712): três recursos do cyberpunk-vr-port
   *
   * 1. Gatilho com histerese (d3d9.vrTriggerHysteresis): com uma arma de fogo sacada na mão direita, o bit Attack (o RT do jogo) vem do valor
   *    ANALÓGICO do gatilho direito, remapeado 0,08-0,94: dispara ao passar o "break" (0,72) e só rearma ao voltar abaixo do "reset" (0,48).
   *    Perfis por tipo de arma do FNV (d3d9.vrTriggerProfiles): pistola (padrão), rifle / escopeta / lançador, automática, revólver.
   *    Uma puxada já segurada ao sacar não dispara até soltar. Buffer de 90 ms (d3d9.vrTriggerTapMs): um break segura o Attack até o jogo
   *    fazer o tiro (o carimbo do tiro do jogador, vrPlayerShotStamp) ou 90 ms passarem, mesmo com o dedo já solto: toques rápidos de
   *    semiautomática não se perdem entre os quadros do jogo. Sem valor analógico (runtime só booleano), o botão do runtime como antes.
   * 2. Suavização das mãos (d3d9.vrHandSmoothing): One-Euro na posição (20 Hz + 0,08 x m/s) e na rotação (3,5 Hz + 0,025 x graus/s) da pose
   *    de cada controle, no espaço da sala (o do rastreamento, fixo no mundo real: virar ou andar pelo analógico não arrasta a mão).
   * 3. Two-Hand Focus (d3d9.vrTwoHandFocus): com as duas mãos na arma, a rotação da arma num One-Euro forte (0,2 Hz, beta 0,02 por grau/s,
   *    d_cutoff 1 Hz); liga na hora (semeado com a pose atual) e volta ao normal em 0,25 s. Ligado sozinho: arma de duas mãos (ou pistola
   *    apoiada) na altura do olho e parada (o gatilho esquerdo é do pente no FNVVR, não é usado).
   */

  /// vr_system.cpp: as chaves do dxvk.conf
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
          bool    focusAtEye);

  /// Linhas do menu VR (aba Armas) e vr_options.ini
  void vrSetTriggerHysteresis(bool on, const char* source);
  bool vrTriggerHysteresisOn();
  void vrSetHandSmoothing(bool on, const char* source);
  bool vrHandSmoothingOn();
  void vrSetTwoHandFocus(bool on, const char* source);
  bool vrTwoHandFocusOn();

  /**
   * \brief vr_openxr_backend.cpp, a cada leitura dos controles: o valor analógico do gatilho de uma mão
   *
   * \param [in] hand 0 esquerda, 1 direita
   * \param [in] active O runtime liga a ação float do gatilho (isActive); sem isso só o botão é conhecido
   * \param [in] value O valor cru (0..1)
   */
  void vrTriggerNoteAnalog(uint32_t hand, bool active, float value);

  /**
   * \brief Renderer, logo depois de ler os controles: filtra as poses das mãos (grip e aim juntos)
   */
  void vrHandSmoothingApply(VrInputState& input);

  /**
   * rief 09/12 (armas0912; MODWVR 1.2 FUN_108a1490): d3d9.vrHandSmoothingModwvr. Com o filtro das mãos ligado (o menu 'Mãos: suavizar
   *    tremor' ainda desliga tudo), o One-Euro dele: corte mínimo 1 Hz, beta 20 por m/s na posição e 5 por rad/s na rotação, a derivada
   *    filtrada a 1 Hz, dt 0,1 ms a 100 ms, recomeço num salto de mais de 0,5 m. Desligado: o nosso de 07/12 (20 Hz / 3,5 Hz)
   */
  void vrHandSmoothingModwvrConfigure(bool on);
  bool vrHandSmoothingModwvrOn();

  /// 09/12 (armas0912): o valor analógico cru do gatilho (0 esquerdo, 1 direito) e se o runtime o dá (senão 0)
  bool vrTriggerAnalogValue(uint32_t hand, float& value);

  /**
   * \brief Renderer, logo depois de ler os controles: o bit Attack pela histerese do gatilho direito
   *
   * \param [in] inGame Jogo rodando (sem menu do jogo)
   * \param [in] revolver A arma da mão é um revólver (VrWeaponHand::actionRoll, do quadro anterior)
   * \param [in] skip Não mexer no gatilho agora (pilotando o Titan)
   */
  void vrTriggerApply(VrInputState& input, bool inGame, bool revolver, bool skip);

  /**
   * \brief VrWeaponHand::placeModel, uma vez por quadro: o Two-Hand Focus na rotação da arma (vetores frente / cima no mundo do jogo)
   *
   * \param [in] bothHands As duas mãos na arma de fogo (duas mãos ou pistola apoiada)
   * \param [in] atEye A arma na altura do olho, apontando para onde se olha (mira de ferro / ponto vermelho)
   * \param [in] sighting Olhando pela luneta (ela tem o filtro dela: o Focus não entra)
   * \returns O peso do Focus agora (0 = desligado; a pose foi mexida só com peso > 0)
   */
  float vrTwoHandFocusStep(VrVector3& forward, VrVector3& up, bool bothHands, bool atEye, bool sighting, float dt);

  /// VrWeaponHand::placeModel sem mão (modelo escondido, Titan...): o Focus recomeça do zero
  void vrTwoHandFocusReset();

}
