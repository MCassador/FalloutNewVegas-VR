// Lógica adaptada de cyberpunk-vr-port, Copyright (c) 2026 dariulone, licença MIT
// (https://github.com/dariulone/cyberpunk-vr-port: rust/crates/cvr-physhands/src/loose_body.rs, rust/crates/cvr-ffi/src/mechanics/gun_flight.rs).
// O FNVVR é GPL-3; a MIT é compatível. Aviso MIT original, mantido como pede a licença:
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
#pragma once

#include <cstdint>

#include "vr_game_space.h"
#include "vr_types.h"
#include "vr_weapon_aim.h"

namespace dxvk {

  /**
   * \brief 07/12 (armasolta0712; usuário: "a arma solta com física, pegar no ar e volta ao coldre", do mod de VR do Cyberpunk):
   *    a arma de fogo largada pela pega voa, cai e para como um corpo rígido nosso
   *
   * - Soltar: a pega da mão que segura a arma de fogo (tipos 3 a 9) abre fora de um coldre (o let go do VrModwvrHolster): em vez de guardar na
   *   hora, a arma continua equipada e sacada no jogo, escondida na mão (o coldre a mantém assim: VrModwvrHolsterInput::looseKeep), sem tiro e
   *   sem recarga; o que voa é uma CÓPIA do modelo da arma (como a da selfie: o NIF da arma clonado, pendurado no grafo do mundo e iluminado por
   *   ele), que sai com a velocidade e o giro da arma nos últimos quadros (pico em 0,09 s, força e torque da mão limitados, como o CPVR).
   * - Voo: gravidade, arrasto, rotação livre com o tensor de inércia de uma caixa medida na malha, contatos por impulso com atrito e quique
   *   contra o mundo, que só responde a raios do jogo (TES pick, os mesmos da escalada); oito sondas nos cantos varridas a cada passo; deita de
   *   lado quando para.
   * - Pegar: a pega fechada (ou fechada até 0,20 s antes) com a mão a 14 cm do cabo ou 12 cm do corpo da arma: em 0,06 s ela vai para a pose
   *   normal daquela mão e o coldre a devolve à mão (VrModwvrHolster::catchLoose).
   * - Volta ao coldre: parada no chão 0,8 s, a mais de 8 m, 6 m abaixo ou 6 s solta: espera distância / 3,5 m/s (0,35 a 0,9 s) parada e é
   *   guardada (o guardar de sempre); a cópia some no quadro em que "Armas no corpo" a mostra no coldre (ou no quadro seguinte sem isso),
   *   com o som de pegar da própria arma e uma vibração.
   * - Menus, Pip-Boy, troca de arma, veículo / montaria, morte, V.A.T.S., terceira pessoa, carregar save: a cópia some e a arma é guardada
   *   como hoje (o coldre a guarda no primeiro quadro em jogo).
   *
   * Tudo no quadro do renderizador (a linha principal do jogo), de updateModwvrHolster. Chaves d3d9.vrLooseGun*; linha "Arma solta com
   * física" do menu VR (aba Armas, LooseGun=). Log "VR: LooseGun: ...".
   */
  struct VrLooseGunSettings {
    bool  enabled      = true;    // d3d9.vrLooseGun
    float minSpeed     = 0.0f;    // d3d9.vrLooseGunMinSpeed (m/s): soltar mais devagar que isso guarda como antes (0 = sempre solta)
    float catchGrip    = 0.14f;   // d3d9.vrLooseGunCatchGrip (m)
    float catchBody    = 0.12f;   // d3d9.vrLooseGunCatchBody (m)
    float catchBuffer  = 0.20f;   // d3d9.vrLooseGunCatchBuffer (s)
    float catchEase    = 0.06f;   // d3d9.vrLooseGunCatchEase (s)
    float restHome     = 0.8f;    // d3d9.vrLooseGunRestHome (s)
    float farHome      = 8.0f;    // d3d9.vrLooseGunFarHome (m)
    float belowHome    = 6.0f;    // d3d9.vrLooseGunBelowHome (m)
    float flightHome   = 6.0f;    // d3d9.vrLooseGunFlightHome (s)
    float homeSpeed    = 3.5f;    // d3d9.vrLooseGunHomeSpeed (m/s)
    float homeMin      = 0.35f;   // d3d9.vrLooseGunHomeMin (s)
    float homeMax      = 0.9f;    // d3d9.vrLooseGunHomeMax (s)
    bool  sounds       = true;    // d3d9.vrLooseGunSounds: batida no chão e encaixe no coldre
  };

  void vrLooseGunConfigure(const VrLooseGunSettings& settings);
  /// A linha do menu VR (e LooseGun= do vr_options.ini)
  void vrSetLooseGunOn(bool on, const char* by);
  bool vrLooseGunOn();

  /// A arma está solta (voando, no chão, indo para o coldre ou sendo pega): sem tiro, sem recarga, a pega é nossa
  bool vrLooseGunActive();
  /// A pega desta mão é da arma solta neste quadro (fechou para pegá-la, até abrir)
  bool vrLooseGunClaims(uint32_t hand);

  struct VrLooseGunInput {
    /// Em jogo (estado InGame), e o coldre ativo (primeira pessoa, sem V.A.T.S., sem Titã / avião); um motivo para guardar já (ou nullptr)
    bool              inGame      = false;
    bool              active      = false;
    const char*       stopWhy     = nullptr;
    /// A arma equipada (forma, tipo de animação) e se está sacada
    const uint8_t*    weapon      = nullptr;
    int32_t           type        = -1;
    bool              out         = false;
    /// O coldre MODWVR: a arma mostrada numa mão (visible), quem segura (-1 ninguém) e se é segurada pela mão (não "onde está" / solta)
    bool              shown       = false;
    int32_t           holder      = -1;
    bool              inHand      = false;
    /// A arma como foi desenhada (VrWeaponHand::selfieWeapon: o nó "Weapon" no mundo, a escala, a mão)
    bool              poseKnown   = false;
    VrGameTransform   pose;
    float             poseScale   = 1.0f;
    uint32_t          poseHand    = 1;
    /// As mãos no mundo do jogo (unidades), rastreadas, as pegas como apertadas, ocupadas com outra coisa, num coldre numerado / nas costas
    bool              tracked[2]  = { };
    VrGameCameraPose  hand[2];
    bool              grip[2]     = { };
    bool              busy[2]     = { };
    bool              atHolster[2] = { };
    /// O tempo do quadro (s)
    float             dt          = 0.0f;
  };

  struct VrLooseGunOutput {
    /// O coldre mantém a arma sacada e escondida (VrModwvrHolsterInput::looseKeep)
    bool     keep       = false;
    /// Pega por esta mão agora: o coldre a devolve a ela (VrModwvrHolster::catchLoose), -1 nenhuma
    int32_t  catchHand  = -1;
    /// A pega desta mão é nossa neste quadro (nenhum coldre saca com ela)
    bool     claim[2]   = { };
    int32_t  pulseHand  = -1;
    float    pulseAmp   = 0.0f;
    float    pulseSec   = 0.0f;
  };

  /// Topo de VrStereoRenderer::updateHolster: um quadro sem vrLooseGunFrame com a arma solta a encerra (cópia escondida, guardada como hoje)
  void vrLooseGunFrameStart();

  /// O quadro, em updateModwvrHolster antes dos coldres (amostra a arma na mão, voo, pegar, volta ao coldre)
  VrLooseGunOutput vrLooseGunFrame(const VrLooseGunInput& in);

  /**
   * \brief Depois do update do coldre MODWVR: ele soltou a arma pela mão \p hand (-1 nenhuma: a solta parada 0,25 s); \p zoneWhy não nulo:
   *    soltou num coldre / numa zona (guardar como hoje). \returns true se a arma ficou solta (o coldre a mantém sacada do próximo quadro em
   *    diante); false: guardada como hoje
   */
  bool vrLooseGunLetGo(int32_t hand, const char* zoneWhy);

  /// Fim de updateModwvrHolster: a cópia que voltou ao coldre some no quadro em que "Armas no corpo" a mostra lá
  void vrLooseGunAfterHolsters();

  /// O estado do jogo foi para carregamento / menu principal: a cópia escondida já e largada de volta em jogo
  void vrLooseGunLoading(const char* why);

}
