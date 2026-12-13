#pragma once

// 07/12 (spidy0712): o peso do soco: filtro "para dentro", pausa de impacto (hitstop) e vibração pela força.
// Lógica adaptada de SpidyVR, Copyright (c) Ilya Mezerowsky, GPL-3.0 (punch.hpp/punch.cpp, web_strike.cpp HitStop,
// game_xr.cpp a vibração do golpe). Reescrita em C++ para o FNVVR; números do original, nada de assets.
// 07/12 (combo0712): combo com finalizador (web_strike.hpp Flow / DeliveryConfig, web_strike.cpp Flow e HitStop::hit) e os
// efeitos do acerto (sons e efeitos do próprio Fallout New Vegas).

#include <cstdint>

#include "vr_math.h"

namespace dxvk {

  struct VrPunchFeelConfig {
    bool  inward        = true;    ///< d3d9.vrPunchInward
    float inwardMinCos  = 0.3f;    ///< d3d9.vrPunchInwardMinCos (o minInward do original, ~72 graus)
    bool  hitStop       = true;    ///< d3d9.vrHitStop
    float hitStopScale  = 0.1f;    ///< d3d9.vrHitStopScale: o tempo do mundo parado
    float hitStopMs     = 30.0f;   ///< d3d9.vrHitStopMs: o mais leve
    float hitStopGainMs = 70.0f;   ///< d3d9.vrHitStopGainMs: mais isto x força
    float hitStopEaseMs = 140.0f;  ///< d3d9.vrHitStopEaseMs: a volta pela curva suave
    bool  hitStopSoundRealTime = true;   ///< d3d9.vrHitStopSoundRealTime: os sons do jogo em tempo real durante a pausa
    bool  hapticByForce = true;    ///< d3d9.vrMeleeHapticByForce
    // 07/12 (combo0712)
    float hitStopStrength = 1.5f;  ///< d3d9.vrHitStopStrength: a pausa comum x isto (1,0 = 30 + 70·f ms; menu 0,5 a 2,0)
    float hitStopFinisherScale = 0.2f;   ///< d3d9.vrHitStopFinisherScale: o tempo do mundo no finalizador (o finisherScale do original)
    float hitStopFinisherMs = 400.0f;    ///< d3d9.vrHitStopFinisherMs: a pausa do finalizador (o finisherHold do original)
    bool  combo         = true;    ///< d3d9.vrPunchCombo: golpes seguidos no mesmo alvo somam dano; o 5º é o finalizador
    float comboWindow   = 3.5f;    ///< d3d9.vrPunchComboWindow: s reais entre um golpe e o próximo
    float comboGain     = 0.1f;    ///< d3d9.vrPunchComboGain: +10 % por golpe do combo
    float comboMost     = 1.5f;    ///< d3d9.vrPunchComboMost: até x1,5
    int   comboFinisher = 5;       ///< d3d9.vrPunchComboFinisher: a cada N golpes, o N-ésimo é o finalizador
    float finisherDamage = 2.5f;   ///< d3d9.vrPunchFinisherDamage: o dano do finalizador (no lugar do multiplicador do combo)
    bool  finisherKnockdown = true;  ///< d3d9.vrPunchFinisherKnockdown: o finalizador derruba (ignora o vrMeleeNoKnockback só nele)
    bool  impactSound   = true;    ///< d3d9.vrPunchImpactSound: o som de impacto forte por cima do som do golpe
    bool  impactFx      = true;    ///< d3d9.vrPunchImpactFx: o efeito do jogo (sangue / faíscas / poeira) no ponto do golpe
  };

  /// 07/12 (combo0712): o golpe de impacto pelo combo (pedido antes do acerto do jogo)
  struct VrPunchComboHit {
    uint32_t n        = 0;       ///< o número do golpe no combo (1 = o primeiro; 0 = combo desligado / fora)
    float    mult     = 1.0f;    ///< o multiplicador do dano do jogo
    bool     finisher = false;   ///< o finalizador
  };

  void vrPunchFeelConfigure(const VrPunchFeelConfig& config);

  /// A força do golpe (0 a 1) pela velocidade do punho / da ponta relativa ao corpo: (v - 2,2) / (7,5 - 2,2), como o original
  float vrPunchStrength(float speed);

  /// As linhas do menu VR (Armas); \p source para o log
  void vrPunchInwardSet(bool on, const char* source);
  bool vrPunchInwardOn();
  void vrHitStopSet(bool on, const char* source);
  bool vrHitStopOn();
  void vrMeleeHapticByForceSet(bool on, const char* source);
  bool vrMeleeHapticByForceOn();

  /**
   * \brief Filtro "para dentro": o golpe do punho só vale se a direção dele tiver cosseno >= o mínimo com a linha do ponto
   *    de contato até o meio do tronco ou até a cabeça do alvo (o maior dos dois)
   *
   * Só para contato no tronco ou na cabeça (\p bone, ou \p skull); outros ossos passam sem teste.
   * \param [in] actor O alvo
   * \param [in] node A raiz 3D dele (NiNode)
   * \param [in] bone O osso do contato
   * \param [in] at O ponto do contato (mundo do jogo)
   * \param [in] way A direção do golpe (unitária, movimento relativo ao corpo)
   * \param [in] speed A velocidade do golpe (m/s), para o log
   * \returns \c false quando o golpe é recusado
   */
  bool vrPunchInwardAccepts(uintptr_t actor, uintptr_t node, uintptr_t bone, const char* boneName, bool skull,
    const VrVector3& at, const VrVector3& way, float speed);

  /// Um golpe de impacto (soco, arma rombuda, coronhada) acertou alguém vivo: pede a pausa de impacto com a força \p strength
  /// (07/12 combo0712: \p finisher = a pausa do finalizador, 0,2 por 0,4 s)
  void vrHitStopRequest(float strength, const char* kind, bool finisher = false);

  // ---- 07/12 (combo0712): combo com finalizador e efeitos do acerto --------------------------------------------------
  void  vrPunchComboSet(bool on, const char* source);
  bool  vrPunchComboOn();
  void  vrPunchFinisherKnockdownSet(bool on, const char* source);
  bool  vrPunchFinisherKnockdownOn();
  void  vrPunchImpactSoundSet(bool on, const char* source);
  bool  vrPunchImpactSoundOn();
  void  vrPunchImpactFxSet(bool on, const char* source);
  bool  vrPunchImpactFxOn();
  /// A pausa comum x isto (0,5 a 2,0)
  /// 07/12 (combo0712b, d3d9.vrGameTimeWatchdog): o tempo do jogo fora de 1 por mais de 2 s sem nenhum dono (nossa pausa, câmera lenta,
  /// Pulso, câmera de morte, V.A.T.S., menu, script / console) volta a 1 (vrPunchFeelOnMainLoop)
  void  vrGameTimeWatchdogConfigure(bool on);
  void  vrHitStopStrengthSet(float strength, const char* source);
  float vrHitStopStrength();

  /**
   * \brief Um golpe de impacto vai acertar \p actor (vivo): o combo conta e diz o multiplicador do dano
   *
   * Chamado ANTES do acerto do jogo (o multiplicador entra no dano dele). Mesmo alvo dentro da janela (3,5 s reais desde o
   * golpe anterior): +10 % por golpe até x1,5; a cada 5 golpes o 5º é o finalizador (x2,5). Outro alvo começa outro combo.
   * \returns n = 0 com o combo desligado
   */
  VrPunchComboHit vrPunchComboHit(uintptr_t actor, float strength, const char* kind);

  /// Depois do acerto do jogo: o log do combo com o dano que o jogo tirou (\p damage < 0 = não visto)
  void vrPunchComboNote(uintptr_t actor, const VrPunchComboHit& combo, float damage, bool killed);

  /**
   * \brief Os efeitos de um golpe de impacto que acertou: o som forte (sons do próprio jogo, FalloutNV.esm) e o efeito do
   *    jogo no ponto (sangue / faíscas / poeira pelo material do alvo), maiores com a força
   *
   * \param [in] actor O alvo
   * \param [in] bone O osso do contato (0 = solto no mundo)
   * \param [in] at O ponto do contato (mundo do jogo)
   * \param [in] strength A força (0 a 1)
   * \param [in] finisher O finalizador do combo
   * \param [in] fist Soco (punho / luva); senão arma rombuda ou coronhada
   * \param [in] baseSound O som do golpe que o FNVVR já toca (FalloutNV.esm), para não repetir o mesmo
   */
  void vrPunchImpactEffects(uintptr_t actor, uintptr_t bone, const VrVector3& at, float strength, bool finisher, bool fist,
    uint32_t baseSound);

  /// O renderer, a cada quadro: o jogo está no estado "em jogo" (nenhum menu, Pip-Boy, carregamento)
  void vrPunchFeelFrame(bool inGame);

  /// O laço principal do jogo (vr_climb.cpp): a pausa de impacto aplicada e devolvida
  void vrPunchFeelOnMainLoop();

  /**
   * \brief Vibração de um acerto corpo a corpo pela força
   *
   * Mão que bateu: 0,6 + 0,4·f por 0,06 + 0,08·f s; golpe forte (f >= 0,85, ou ataque carregado) também 0,5 por 0,1 s na outra mão.
   * \returns \c false quando a opção está desligada (o chamador usa a vibração fixa de antes)
   */
  bool vrMeleeHapticByForce(float strength, bool power, bool right, float& amplitude, int64_t& durationNs,
    float& otherAmplitude, int64_t& otherDurationNs);

}
