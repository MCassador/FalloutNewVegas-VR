// 07/12 (spidy0712; usuário: "faz os 3 primeiros e instala"): o peso do soco, três coisas do corpo a corpo de outro mod de VR.
//
// Lógica adaptada de SpidyVR, Copyright (c) Ilya Mezerowsky, GPL-3.0.
// Reescrita em C++ para o FNVVR (também GPL-3.0) a partir de: include/spidy/punch.hpp + src/punch.cpp (força do soco e
// filtro "para dentro"), include/spidy/web_strike.hpp + src/web_strike.cpp:466-502 (HitStop) e src/game_xr.cpp:3399-3412
// (vibração do golpe). Os números são os padrões do original. Mudanças nossas: ver cada bloco ("FNVVR:").
//
//  1. Filtro "para dentro" (d3d9.vrPunchInward, d3d9.vrPunchInwardMinCos 0,3): o soco só vale se o cosseno entre a direção do
//     punho e a linha do ponto de contato até o meio do tronco OU até a cabeça do alvo for >= 0,3 (o maior dos dois). Corta o
//     raspão pela frente e o punho voltando. FNVVR: o original tem uma cápsula só para o corpo inteiro (o contato é sempre na
//     casca dele, a mira no eixo); nossas cápsulas são por osso, então o teste vale só para contato no tronco e na cabeça,
//     onde a geometria é a mesma. Braço, ombro (clavícula) e perna passam sem teste. Meio = osso 'Bip01 Spine1' (o 60 % da
//     altura do original), cabeça = 'Bip01 Head' (o "20 cm abaixo do topo"). Só soco (punho ou arma de mão que não seja garra),
//     como no original, que só tem soco.
//  2. Pausa de impacto (d3d9.vrHitStop): o tempo do mundo a 0,1 por 30 ms + 70 ms x força, depois volta em 0,14 s por curva suave
//     em tempo logarítmico (exp(ln(escala) x (1 - s)), s = t²(3 - 2t)); durante uma pausa vale a mais longa. Pelo multiplicador
//     global do jogo (BSTimer::SetGlobalTimeMultiplier 0x00AA4DB0 com "agora", o mesmo caminho da câmera lenta "Igual ao add-on"
//     e "Pulso": vrBulletTimeSetGameTime). O multiplicador que valia é guardado e devolvido. A cabeça e as mãos são do óculos
//     (tempo real); o Frame Gen mede o passo do jogo pelo fDeltaUnmodified (BSTimer +0x10, sem o multiplicador), então a câmera
//     parada vira velocidade ~0, não um salto.
//  3. Vibração pela força (d3d9.vrMeleeHapticByForce): mão que bateu 0,6 + 0,4·f por 0,06 + 0,08·f s; golpe forte também na
//     outra mão (0,5 por 0,1 s, o "heavy" do original). FNVVR: forte = f >= 0,85 (o "heavy" de força do original) ou ataque
//     carregado.
//
// Força f (0 a 1): (v - 2,2) / (7,5 - 2,2), v = velocidade do punho (ou da ponta da arma) relativa ao corpo, a mesma que o
// FNVVR já mede (m_swing). Os limiares de DETECÇÃO do FNVVR (punho 3,8 m/s, lâmina 3,5, coronha 8) não mudam: f só dá a pausa e a
// vibração. Um soco que acerta começa então em f ~0,30.
//
// Só o laço principal do jogo mexe no tempo do jogo; o renderer só pede (vrHitStopRequest) e diz o estado (vrPunchFeelFrame).
//
// 07/12 (combo0712; usuário testou a 49769a30d1f8: "não senti tanta diferença"; depois: "Combo com finalizador, colocar mais
// efeitos etc"). Também lógica adaptada de SpidyVR, Copyright (c) Ilya Mezerowsky, GPL-3.0: include/spidy/web_strike.hpp:303-341
// (Flow) + src/web_strike.cpp:272-294 (Flow::hit/damage), :406-434 (deliver: finisherDamage 2,5) e :478-488 (HitStop::hit com o
// finalizador, 0,2 por 0,4 s); game_xr.cpp:3399-3412 (a vibração do finalizador: 1,0 nas duas mãos por 0,32 s).
//  4. Combo (d3d9.vrPunchCombo): golpes de impacto (soco, arma rombuda, coronhada) que acertam o MESMO alvo vivo com até 3,5 s
//     reais entre um e outro somam: o golpe n bate min(1,5; 1 + 0,1·(n - 1)) vezes o dano normal do jogo; a cada 5 golpes o 5º
//     é o finalizador: x2,5 (FNVVR: no lugar do multiplicador do combo; no original os dois se multiplicam, 3,5), pausa maior
//     (o mundo a 0,2 por 0,4 s), vibração 1,0 nas duas mãos por 0,32 s e reação forte (derruba, d3d9.vrPunchFinisherKnockdown).
//     FNVVR: o original conta golpes em qualquer inimigo; aqui só no mesmo alvo (outro alvo começa outro combo). Sem o "golpe
//     chamado" com seta (não vale a pena, LUTA-CORPO-A-CORPO-SPIDYVR.md). O multiplicador entra no dano que o jogo já calculou
//     (HitData +0x14, no setTargetedLimb de vr_melee_swing.cpp, o mesmo lugar do dano da arma da mão esquerda): o dano por
//     velocidade continua DESLIGADO (10/11, "tudo como na 1.0").
//  5. Efeitos do acerto (d3d9.vrPunchImpactSound, d3d9.vrPunchImpactFx): FNVVR, não do original (o dele é sintetizado). Som:
//     sons do próprio FalloutNV.esm por cima do som do golpe (FXMeleePowerFistFlesh / FXMeleeSledgeFlesh, e
//     FXMeleeLargeImpactFlesh no golpe forte e no finalizador; os "Metal" em robôs), volume e grave pela força. Efeito: os NIFs
//     de impacto do próprio jogo (Fallout - Meshes.bsa) no ponto do golpe pelo material de sangue do alvo (sangue, sangue de
//     inseto, sangue brilhante, faíscas de metal, poeira), maior com a força; criados por BSTempEffectParticle::Create como o
//     respingo dos tiros de vr_decals.cpp. Sem tremor de câmera (enjoa em VR).
//  6. Pausa pela força (d3d9.vrHitStopStrength, 1,5): a pausa comum (30 + 70·f ms) x isto; menu 0,5 a 2,0.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>

#include <windows.h>

#include "vr_punch_feel.h"
#include "vr_bullet_time.h"
#include "vr_game_addresses.h"
#include "vr_game_memory.h"
#include "vr_game_nodes.h"
#include "vr_game_sound.h"
#include "vr_game_space.h"
#include "vr_math.h"

#include "../../util/log/log.h"
#include "../../util/util_string.h"

namespace dxvk {

  bool vrNetHasPeers();   // vr_net.cpp

  namespace {

    template<typename T>
    T rd(uintptr_t base, uintptr_t offset) {
      T value;
      std::memcpy(&value, reinterpret_cast<const void*>(base + offset), sizeof(value));
      return value;
    }

    float r2(float v) {
      return std::round(v * 100.0f) / 100.0f;
    }

    VrPunchFeelConfig     g_cfg;
    std::atomic<bool>     g_inward  = { true };
    std::atomic<bool>     g_hitStop = { true };
    std::atomic<bool>     g_haptic  = { true };
    std::atomic<bool>     g_inGame  = { false };
    // O golpe mais forte pedido desde o último laço (-1 = nenhum) e o tipo dele, para o log
    std::atomic<float>    g_request = { -1.0f };
    const char*           g_requestKind = "?";
    // 07/12 (combo0712): o pedido é de um finalizador; as chaves novas
    std::atomic<bool>     g_requestFinisher = { false };
    std::atomic<bool>     g_combo     = { true };
    std::atomic<bool>     g_finKnock  = { true };
    std::atomic<bool>     g_fxSound   = { true };
    std::atomic<bool>     g_fxImpact  = { true };
    std::atomic<float>    g_stopStrength = { 1.5f };
    // A vibração do finalizador para a próxima vibração de acerto (vrMeleeHapticByForce)
    std::atomic<bool>     g_finisherBuzz = { false };

    // ---- o jogo (endereços provados em vr_bullet_time_addon.cpp / vr_bullet_time_wrist.cpp e no fnv-decomp bstimer.cpp) -----
    constexpr uintptr_t TimeCurrent      = 0x011AC3A0;   // o multiplicador agora
    constexpr uintptr_t TimeTarget       = 0x011AC3A4;   // o alvo dele
    constexpr uintptr_t TimeCache        = 0x011AC3A8;   // o alvo guardado pela câmera de morte (devolvido quando ela acaba)
    constexpr uintptr_t KillCameraTimer  = 0xE18;        // PlayerCharacter +0xE18: a câmera de morte do jogo correndo (s)
    // BSAudioManager +0x184 (singleton 0x011F6EF0): 0 = os sons do jogo seguem a velocidade do mundo (no mínimo 0,25), 1 = tempo
    // real; o comando sgtm do console escreve aqui (0x005D5610), ProcessSoundUpdates lê em 0x00ADDE71 (vr_bullet_time_wrist.cpp)
    constexpr uintptr_t AudioIgnoreTime  = 0x011F6EF0 + 0x184;

    using IsMenuActiveFn = bool (__cdecl*)(uint32_t menuId, uint32_t unused);

    uintptr_t player() {
      return VrGameMemory::readable(VrGame::Player, 4) ? rd<uintptr_t>(VrGame::Player, 0) : 0;
    }

    bool loading() {
      return VrGameMemory::readable(VrGame::LoadingMenu, 4) && rd<uintptr_t>(VrGame::LoadingMenu, 0);
    }

    bool menuMode() {
      return VrGameMemory::readable(VrGame::MenuMode, 1) && rd<uint8_t>(VrGame::MenuMode, 0) != 0;
    }

    bool vatsOpen() {
      return reinterpret_cast<IsMenuActiveFn>(VrGame::IsMenuActive)(VrGame::VatsMenuId, 0);
    }

    float timeNow() {
      return VrGameMemory::readable(TimeCurrent, 12) ? rd<float>(TimeCurrent, 0) : 1.0f;
    }

    float timeTarget() {
      return VrGameMemory::readable(TimeCurrent, 12) ? rd<float>(TimeTarget, 0) : 1.0f;
    }

    float killCamera(uintptr_t pc) {
      return pc && VrGameMemory::readable(pc + KillCameraTimer, 4) ? rd<float>(pc, KillCameraTimer) : 0.0f;
    }

    bool alive(uintptr_t pc) {
      return pc && VrGameMemory::readable(pc + VrGame::ActorLifeState, 4) && rd<uint32_t>(pc, VrGame::ActorLifeState) == 0;
    }

    VrVector3 nodeAt(uintptr_t node) {
      VrVector3 v;
      std::memcpy(&v, reinterpret_cast<const void*>(node + VrGame::ObjectWorldTranslation), sizeof(v));
      return v;
    }

    // ---- 1. filtro "para dentro": contagem do log ----------------------------------------------------------------------
    struct InwardStats {
      uint32_t  tested   = 0;
      uint32_t  refused  = 0;
      uint32_t  limbs    = 0;     // contato em braço / ombro / perna: sem teste
      uint32_t  noBones  = 0;     // esqueleto sem 'Bip01 Spine1' / 'Bip01 Head': sem teste
      float     lowest   = 2.0f;
      ULONGLONG at       = 0;
      uint32_t  lines    = 0;
    } g_in;

    void inwardSummary() {
      ULONGLONG now = GetTickCount64();

      if (!g_in.at)
        g_in.at = now;

      if (now - g_in.at < 10000)
        return;

      if (g_in.tested || g_in.limbs || g_in.noBones)
        Logger::info(str::format("VR: Punch inward: 10 s: ", g_in.tested, " punch contacts on the trunk / head tested (frames), ", g_in.refused, " refused",
          g_in.tested ? str::format(" (lowest cos ", r2(g_in.lowest), ")") : std::string(), ", ", g_in.limbs, " on arms / shoulders / legs not tested, ",
          g_in.noBones, " on skeletons without Spine1 / Head not tested (min cos ", r2(g_cfg.inwardMinCos), ", d3d9.vrPunchInward)"));

      uint32_t lines = g_in.lines;
      g_in = InwardStats();
      g_in.at = now;
      g_in.lines = lines;
    }

    bool trunkOrHead(const char* name) {
      if (!name)
        return false;

      static const char* const Names[] = { "Bip01 Pelvis", "Bip01 Spine", "Bip01 Neck", "Bip01 Head" };

      for (const char* n : Names)
        if (!std::strncmp(name, n, std::strlen(n)))
          return true;

      return false;
    }

    // ---- 2. pausa de impacto -----------------------------------------------------------------------------------------
    struct Stop {
      bool      engaged   = false;
      float     since     = 0.0f;    // s reais desde o golpe
      float     hold      = 0.0f;    // s reais parado
      float     scale     = 1.0f;
      float     kept      = 1.0f;    // o multiplicador que valia antes (devolvido no fim)
      float     set       = 1.0f;    // o último que pusemos
      float     strength  = 0.0f;
      bool      audioSet  = false;   // os sons em tempo real postos por nós
      ULONGLONG began     = 0;
      uint32_t  runs      = 0;
      uint32_t  lines     = 0;
      uint32_t  skipLines = 0;
      bool      setterOk  = true;
      bool      finisher  = false;   // 07/12 (combo0712): a pausa do finalizador
      float     lowest    = 1.0f;    // 07/12 (combo0712b): o menor valor que pusemos nesta pausa (as etapas nossas vão de lowest a kept)
      ULONGLONG restartAt = 0;       // 07/12 (combo0712b): o último (re)começo da pausa (um golpe novo no meio dela), para a guarda
    } g_stop;

    // 07/12 (combo0712b; log 2320-lento: o jogo preso a 0.258842 até o fim): cada valor que NÓS pusemos no tempo do jogo (as etapas
    // da pausa e da volta suave, não o original devolvido), com o original da pausa dele, por 2 min: para nunca guardar como "original"
    // um valor nosso e para achar um valor nosso devolvido por outro (a câmera de morte devolve o cache dela quando acaba). Comparação
    // EXATA (o jogo guarda o float que passamos): um script que ponha 0,5 não é confundido com a nossa volta suave
    struct OurValue {
      float     value = 0.0f;
      float     kept  = 1.0f;
      ULONGLONG at    = 0;
    };
    constexpr uint32_t OurValues = 1024;
    OurValue g_ours[OurValues];
    uint32_t g_oursNext = 0;
    // Depois de uma pausa largada com a câmera de morte correndo: o cache dela vigiado até ela acabar (ela devolve o cache no fim)
    ULONGLONG g_cacheWatchUntil = 0;
    float     g_cacheWatchKept  = 1.0f;

    std::chrono::steady_clock::time_point g_lastLoop;
    bool g_haveLoop = false;

    // Os pulos no log: por motivo, a cada 10 s
    struct StopStats {
      uint32_t  runs = 0, skipped = 0, foreign = 0, cut = 0;
      float     longestMs = 0.0f;
      ULONGLONG at = 0;
    } g_ss;

    void stopSummary() {
      ULONGLONG now = GetTickCount64();

      if (!g_ss.at)
        g_ss.at = now;

      if (now - g_ss.at < 10000)
        return;

      if (g_ss.runs || g_ss.skipped || g_ss.foreign || g_ss.cut)
        Logger::info(str::format("VR: HitStop: 10 s: ", g_ss.runs, " stops (longest ", int(g_ss.longestMs), " ms), ", g_ss.skipped, " skipped, ",
          g_ss.cut, " cut short (menu, load, death...), ", g_ss.foreign, " left to the game (its time changed by someone else)"));

      g_ss = StopStats();
      g_ss.at = now;
    }

    bool setTime(float value) {
      if (!g_stop.setterOk)
        return false;

      if (!vrBulletTimeSetGameTime(value)) {
        g_stop.setterOk = false;
        Logger::err("VR: HitStop: BSTimer::SetGlobalTimeMultiplier not where expected (0x00AA4DB0): no hit stop this session");
        return false;
      }

      g_stop.set = std::clamp(value, 0.001f, 1.0f);

      // 07/12 (combo0712b): a faixa dos valores nossos desta pausa, e cada um guardado
      if (g_stop.engaged) {
        g_stop.lowest = std::min(g_stop.lowest, g_stop.set);

        if (g_stop.set < g_stop.kept - 1e-5f) {
          g_ours[g_oursNext % OurValues] = { g_stop.set, g_stop.kept, GetTickCount64() };
          g_oursNext++;
        }
      }

      return true;
    }

    // 07/12 (combo0712b): \p v é um valor que NÓS pusemos (uma etapa da pausa ou da volta suave), desta pausa ou de uma das últimas
    // (até 10 min); devolve em \p kept o original daquela pausa
    bool isOurs(float v, float* kept = nullptr) {
      if (!(v > 0.0f) || !std::isfinite(v))
        return false;

      if (g_stop.engaged && v >= g_stop.lowest - 0.002f && v <= g_stop.kept - 0.002f) {
        if (kept)
          *kept = g_stop.kept;
        return true;
      }

      ULONGLONG now = GetTickCount64();

      for (uint32_t i = 1; i <= OurValues; i++) {
        // O mais novo primeiro
        const OurValue& o = g_ours[(g_oursNext + OurValues - i) % OurValues];

        if (!o.at || now - o.at > 120000)
          break;

        if (std::fabs(v - o.value) <= 1e-5f) {
          if (kept)
            *kept = o.kept;
          return true;
        }
      }

      return false;
    }


    // A escala do tempo agora (como HitStop::timeScale do original)
    float stopScale() {
      if (g_stop.since < g_stop.hold)
        return g_stop.scale;

      float ease = std::max(g_cfg.hitStopEaseMs, 1.0f) / 1000.0f;
      float t = (g_stop.since - g_stop.hold) / ease;

      if (!(t < 1.0f))
        return 1.0f;

      float s = t * t * (3.0f - 2.0f * t);
      return std::exp(std::log(g_stop.scale) * (1.0f - s));
    }

    // 07/12 (combo0712): x d3d9.vrHitStopStrength (menu 0,5 a 2,0); o finalizador tem a dele (0,4 s)
    float holdFor(float strength, bool finisher = false) {
      if (finisher)
        return g_cfg.hitStopFinisherMs / 1000.0f;

      return (g_cfg.hitStopMs + g_cfg.hitStopGainMs * std::clamp(strength, 0.0f, 1.0f)) * g_stopStrength.load() / 1000.0f;
    }

    void audioBack() {
      if (!g_stop.audioSet)
        return;

      g_stop.audioSet = false;

      // Só se ainda for o nosso 1 (o Pulso / o console pode ter escrito outro)
      if (VrGameMemory::readable(AudioIgnoreTime, 1) && rd<uint8_t>(AudioIgnoreTime, 0) == 1) {
        uint8_t zero = 0;
        std::memcpy(reinterpret_cast<void*>(AudioIgnoreTime), &zero, 1);
      }
    }

    // O cache da câmera de morte com um valor nosso: trocado pelo que valia antes (senão ela devolve o jogo lento quando acaba)
    // 07/12 (combo0712b) CAUSA PROVADA (log 2320-lento L21480): a pausa largada pela câmera de morte punha o tempo de volta ANTES
    // daqui (setTime(kept) troca g_stop.set para kept), então o "cache == g_stop.set" nunca batia e o cache (0.258842, uma etapa da
    // volta suave guardada quando ela começou) ficava; quando a câmera de morte acabou ela devolveu 0.258842 e o jogo ficou lento até o
    // fim. Agora: chamado antes de devolver, e o cache é nosso se for QUALQUER etapa nossa (isOurs), não só a última
    bool cacheBack(uintptr_t pc, const char* when) {
      if (!VrGameMemory::readable(TimeCache, 4))
        return false;

      float cache = rd<float>(TimeCache, 0), kept = 1.0f;

      if (!isOurs(cache, &kept))
        return false;

      std::memcpy(reinterpret_cast<void*>(TimeCache), &kept, sizeof(kept));
      Logger::info(str::format("VR: HitStop: the kill camera's cached speed ", cache, " was ours -> ", kept, " (", when, killCamera(pc) > 0.0f ? "; it is running" : "", ")"));
      return true;
    }

    // Fim: devolve o que valia, se o tempo do jogo ainda for o nosso
    // 07/12 (combo0712b): "nosso" = qualquer etapa nossa (a pausa ou a volta suave), não só o último valor posto
    void release(uintptr_t pc, const char* why, bool cutShort) {
      if (!g_stop.engaged)
        return;

      float target = timeTarget();
      bool ours = std::fabs(target - g_stop.set) <= 0.01f || isOurs(target);
      bool killCam = killCamera(pc) > 0.0f;

      // O cache primeiro (setTime muda g_stop.set)
      cacheBack(pc, "the stop let go");

      // A câmera de morte correndo: o cache dela vigiado até ela acabar
      if (killCam) {
        g_cacheWatchUntil = GetTickCount64() + 15000;
        g_cacheWatchKept  = g_stop.kept;
      }

      if (ours)
        setTime(g_stop.kept);
      else
        g_ss.foreign++;

      audioBack();

      if (cutShort)
        g_ss.cut++;

      // 07/12 (combo0712b): as anormais (cortada, guarda, largada a outro) sempre no log; as normais as 30 primeiras e uma a cada 20
      g_stop.lines++;

      if (cutShort || !ours || g_stop.lines <= 30 || g_stop.lines % 20 == 0)
        Logger::info(str::format("VR: HitStop: over (", why, ") after ", int(float(GetTickCount64() - g_stop.began)), " ms",
          g_stop.finisher ? " (a finisher's)" : "", "; ",
          ours ? str::format("the game's time back to ", g_stop.kept) : str::format("the game's time ", timeNow(), " (target ", target,
          ") is not ours (", g_stop.set, ", ours ", g_stop.lowest, " to ", g_stop.kept, "): left to whoever set it"),
          killCam ? "; the kill camera runs: its cache watched" : ""));

      g_stop.engaged = false;
      g_stop.since = 0.0f;
      g_stop.hold = 0.0f;
      g_stop.set = 1.0f;
      g_stop.lowest = 1.0f;
      g_stop.finisher = false;
    }

    const char* blockedWhy(uintptr_t pc) {
      if (!g_hitStop.load())                return "switched off";
      if (!pc)                              return "no player";
      if (loading())                        return "loading";
      if (!alive(pc))                       return "the player is dead";
      if (!g_inGame.load())                 return "not in game (a menu, the Pip-Boy, V.A.T.S.)";
      if (menuMode())                       return "a game menu (menu mode)";
      if (vatsOpen())                       return "V.A.T.S.";
      if (vrBulletTimeIsActive())           return "the bullet time is on";
      if (vrBulletTimeWristEngaged())       return "the Pulso / wrist slow motion is on";
      if (vrNetHasPeers())                  return "online (another player linked)";
      if (killCamera(pc) > 0.0f)            return "the game's kill camera";
      return nullptr;
    }

    // ---- 07/12 (combo0712b): o vigia do tempo do jogo (d3d9.vrGameTimeWatchdog) ------------------------------------------
    // Se o tempo do jogo ficar diferente de 1 por mais de 2 s sem NENHUM dono ativo, volta a 1. Donos: a nossa pausa, a nossa câmera
    // lenta (nossa / igual ao add-on), o Pulso, a câmera de morte, o V.A.T.S., um menu / carregando, e um script ou o console (um
    // valor que apareceu sem dono e que não é nosso, enquanto ficar nele). Mudança de valor quando havia dono no laço anterior (a câmera
    // de morte acabando e devolvendo o cache dela) não é de script: é o resto de um dono que acabou.
    std::atomic<bool> g_watchdog = { true };

    struct TimeWatch {
      ULONGLONG since      = 0;       // desde quando fora de 1 sem dono
      float     lastTarget = 1.0f;
      bool      ownerWas   = false;
      float     foreign    = -1.0f;   // o valor posto por um script / o console (-1 nenhum)
      uint32_t  restores   = 0;
      uint32_t  foreignLines = 0;
      uint32_t  oursLines  = 0;
    } g_tw;

    const char* timeOwner(uintptr_t pc) {
      if (g_stop.engaged)                   return "the hit stop";
      if (vrBulletTimeIsActive())           return "the bullet time";
      if (vrBulletTimeWristEngaged())       return "the Pulso / wrist slow motion";
      if (loading())                        return "loading";
      if (pc && killCamera(pc) > 0.0f)      return "the game's kill camera";
      if (vatsOpen())                       return "V.A.T.S.";
      if (menuMode())                       return "a game menu";
      return nullptr;
    }

    void timeKeeper(uintptr_t pc) {
      ULONGLONG now = GetTickCount64();

      // (1) a câmera de morte que começou durante uma pausa nossa: o cache dela até ela acabar
      if (g_cacheWatchUntil && now < g_cacheWatchUntil) {
        if (cacheBack(pc, "watched after the stop"))
          g_cacheWatchUntil = 0;
      } else
        g_cacheWatchUntil = 0;

      if (!g_stop.setterOk || loading())
        return;

      float target = timeTarget(), cur = timeNow();
      const char* owner = timeOwner(pc);
      float kept = 1.0f;

      // (2) sem dono e o tempo do jogo num valor NOSSO de uma pausa que acabou: devolvido na hora ao original daquela pausa
      if (!owner && !g_stop.engaged && std::fabs(target - 1.0f) > 0.002f && isOurs(target, &kept)) {
        g_tw.oursLines++;
        Logger::warn(str::format("VR: HitStop: the game's time ", cur, " (target ", target, ") is a value of OUR earlier stop left in the game",
          " (the kill camera's cache?): back to its original ", kept, " (", g_tw.oursLines, " so far)"));
        vrBulletTimeSetGameTime(kept);
        target = kept;
        cur = kept;
      }

      if (!g_watchdog.load()) {
        g_tw = TimeWatch { 0, target, owner != nullptr, -1.0f, g_tw.restores, g_tw.foreignLines, g_tw.oursLines };
        return;
      }

      // (3) um valor novo sem dono agora nem no laço anterior, e não nosso: de um script / do console, deixado com ele
      if (std::fabs(target - g_tw.lastTarget) > 0.0005f) {
        if (!owner && !g_tw.ownerWas && std::fabs(target - 1.0f) > 0.002f && !isOurs(target)) {
          g_tw.foreign = target;

          if (g_tw.foreignLines++ < 20)
            Logger::info(str::format("VR: Game time watchdog: the game's time set to ", target, " with no owner of ours (a script / the console): left to it"));
        } else
          g_tw.foreign = -1.0f;
      }

      g_tw.lastTarget = target;
      g_tw.ownerWas = owner != nullptr;

      if (!owner && g_tw.foreign > 0.0f && std::fabs(target - g_tw.foreign) <= 0.0005f)
        owner = "a script / the console";

      bool off = std::fabs(target - 1.0f) > 0.002f || std::fabs(cur - 1.0f) > 0.002f;

      if (!off || owner) {
        g_tw.since = 0;
        return;
      }

      if (!g_tw.since) {
        g_tw.since = now;
        return;
      }

      if (now - g_tw.since < 2000)
        return;

      g_tw.restores++;
      Logger::warn(str::format("VR: Game time watchdog: the game's time ", cur, " (target ", target, ") for ", r2(float(now - g_tw.since) / 1000.0f),
        " s with no owner (not the hit stop, the bullet time, the Pulso, the kill camera, V.A.T.S., a menu nor a script): restored to 1 (owner none; ",
        g_tw.restores, " so far; d3d9.vrGameTimeWatchdog)"));
      vrBulletTimeSetGameTime(1.0f);
      g_tw.since = 0;
      g_tw.lastTarget = 1.0f;
    }

  }


  void vrPunchFeelConfigure(const VrPunchFeelConfig& config) {
    g_cfg = config;
    g_cfg.inwardMinCos  = std::clamp(g_cfg.inwardMinCos, -1.0f, 1.0f);
    g_cfg.hitStopScale  = std::clamp(g_cfg.hitStopScale, 0.01f, 1.0f);
    g_cfg.hitStopMs     = std::clamp(g_cfg.hitStopMs, 0.0f, 300.0f);
    g_cfg.hitStopGainMs = std::clamp(g_cfg.hitStopGainMs, 0.0f, 300.0f);
    g_cfg.hitStopEaseMs = std::clamp(g_cfg.hitStopEaseMs, 1.0f, 500.0f);
    g_inward  = g_cfg.inward;
    g_hitStop = g_cfg.hitStop;
    g_haptic  = g_cfg.hapticByForce;
    // 07/12 (combo0712)
    g_cfg.hitStopStrength      = std::isfinite(g_cfg.hitStopStrength) ? std::clamp(g_cfg.hitStopStrength, 0.5f, 2.0f) : 1.5f;
    g_cfg.hitStopFinisherScale = std::clamp(g_cfg.hitStopFinisherScale, 0.01f, 1.0f);
    g_cfg.hitStopFinisherMs    = std::clamp(g_cfg.hitStopFinisherMs, 0.0f, 700.0f);
    g_cfg.comboWindow          = std::clamp(g_cfg.comboWindow, 0.5f, 10.0f);
    g_cfg.comboGain            = std::clamp(g_cfg.comboGain, 0.0f, 1.0f);
    g_cfg.comboMost            = std::clamp(g_cfg.comboMost, 1.0f, 3.0f);
    g_cfg.comboFinisher        = std::clamp(g_cfg.comboFinisher, 2, 20);
    g_cfg.finisherDamage       = std::clamp(g_cfg.finisherDamage, 1.0f, 5.0f);
    g_combo        = g_cfg.combo;
    g_finKnock     = g_cfg.finisherKnockdown;
    g_fxSound      = g_cfg.impactSound;
    g_fxImpact     = g_cfg.impactFx;
    g_stopStrength = g_cfg.hitStopStrength;
    Logger::info(str::format("VR: Punch combo (logic adapted from SpidyVR, GPL-3.0): ", g_cfg.combo ? "ON" : "off", " (the same target within ",
      g_cfg.comboWindow, " s: +", g_cfg.comboGain, " a blow up to x", g_cfg.comboMost, " of the game's damage; every ", g_cfg.comboFinisher,
      "th a FINISHER x", g_cfg.finisherDamage, ", world x", g_cfg.hitStopFinisherScale, " for ", g_cfg.hitStopFinisherMs, " ms, both hands 1.0 for 0.32 s; d3d9.vrPunchCombo); finisher knock-down ",
      g_cfg.finisherKnockdown ? "ON (the finisher alone ignores d3d9.vrMeleeNoKnockback)" : "off", " (d3d9.vrPunchFinisherKnockdown); impact sound ",
      g_cfg.impactSound ? "ON" : "off", " (d3d9.vrPunchImpactSound); impact effect ", g_cfg.impactFx ? "ON" : "off", " (d3d9.vrPunchImpactFx); hit stop strength x",
      g_cfg.hitStopStrength, " (d3d9.vrHitStopStrength)"));
    Logger::info(str::format("VR: Punch feel (logic adapted from SpidyVR, GPL-3.0): inward filter ", g_cfg.inward ? "ON" : "off", " (min cos ",
      g_cfg.inwardMinCos, ", trunk and head only, fists only; d3d9.vrPunchInward); hit stop ", g_cfg.hitStop ? "ON" : "off", " (world x",
      g_cfg.hitStopScale, " for ", g_cfg.hitStopMs, " + ", g_cfg.hitStopGainMs, " x force ms, back in ", g_cfg.hitStopEaseMs, " ms, sounds in real time ",
      g_cfg.hitStopSoundRealTime ? "on" : "off", "; d3d9.vrHitStop); haptic by force ", g_cfg.hapticByForce ? "ON" : "off",
      " (d3d9.vrMeleeHapticByForce); force = (speed - 2.2) / (7.5 - 2.2) m/s"));
  }


  float vrPunchStrength(float speed) {
    if (!std::isfinite(speed))
      return 0.0f;

    return std::clamp((speed - 2.2f) / (7.5f - 2.2f), 0.0f, 1.0f);
  }


  void vrPunchInwardSet(bool on, const char* source) {
    if (g_inward.exchange(on) != on)
      Logger::info(str::format("VR: Punch inward filter ", on ? "ON" : "off", " (", source ? source : "?", ")"));
  }

  bool vrPunchInwardOn() {
    return g_inward.load();
  }

  void vrHitStopSet(bool on, const char* source) {
    if (g_hitStop.exchange(on) != on)
      Logger::info(str::format("VR: HitStop ", on ? "ON" : "off", " (", source ? source : "?", ")"));
  }

  bool vrHitStopOn() {
    return g_hitStop.load();
  }

  void vrMeleeHapticByForceSet(bool on, const char* source) {
    if (g_haptic.exchange(on) != on)
      Logger::info(str::format("VR: Melee haptic by force ", on ? "ON" : "off", " (", source ? source : "?", ")"));
  }

  bool vrMeleeHapticByForceOn() {
    return g_haptic.load();
  }


  bool vrPunchInwardAccepts(uintptr_t actor, uintptr_t node, uintptr_t bone, const char* boneName, bool skull,
      const VrVector3& at, const VrVector3& way, float speed) {
    inwardSummary();

    if (!g_inward.load() || !actor || !node)
      return true;

    // FNVVR: só tronco e cabeça (ver o topo do arquivo)
    if (!skull && !trunkOrHead(boneName)) {
      g_in.limbs++;
      return true;
    }

    // O meio (60 % da altura no original) e a cabeça ("20 cm abaixo do topo"): os ossos dele
    uintptr_t middle = vrFindGameObject(node, "Bip01 Spine1", 32);

    if (!middle)
      middle = vrFindGameObject(node, "Bip01 Spine2", 32);

    uintptr_t head = vrFindGameObject(node, "Bip01 Head", 32);

    if (!middle && !head) {
      g_in.noBones++;
      return true;
    }

    float wayLength = vrLength(way);

    if (wayLength < 1e-4f)
      return true;

    VrVector3 dir = way * (1.0f / wayLength);
    float into = -1.0f;
    // Distância mínima: o contato já em cima do ponto mirado conta como para dentro (o "length(inward) > .5" do original)
    const float closeBy = 0.01f * VrGameUnitsPerMetre;
    const uintptr_t aims[2] = { middle, head };

    for (uintptr_t aim : aims) {
      if (!aim)
        continue;

      VrVector3 inward = nodeAt(aim) - at;
      float length = vrLength(inward);
      into = std::max(into, length > closeBy ? vrDot(dir, inward * (1.0f / length)) : 1.0f);
    }

    g_in.tested++;
    g_in.lowest = std::min(g_in.lowest, into);

    if (into >= g_cfg.inwardMinCos)
      return true;

    g_in.refused++;

    if (g_in.lines < 60) {
      g_in.lines++;
      Logger::info(str::format("VR: Punch refused (inward cos=", r2(into), " target=", std::hex, rd<uint32_t>(actor, VrGame::FormId), std::dec, " '",
        skull ? "Bip01 Head (skull)" : boneName ? boneName : "?", "') at ", r2(speed), " m/s: a graze or the fist pulled back (min ", r2(g_cfg.inwardMinCos),
        ", d3d9.vrPunchInward)"));
    }

    (void) bone;
    return false;
  }


  void vrHitStopRequest(float strength, const char* kind, bool finisher) {
    if (!g_hitStop.load())
      return;

    float f = std::isfinite(strength) ? std::clamp(strength, 0.0f, 1.0f) : 0.0f;
    float was = g_request.load();

    while (f > was && !g_request.compare_exchange_weak(was, f)) { }

    if (f >= was)
      g_requestKind = kind ? kind : "?";

    // 07/12 (combo0712): o finalizador vale até o próximo laço (a força dele não importa: a pausa dele é fixa)
    if (finisher) {
      g_requestFinisher = true;
      g_requestKind = "finisher";
    }
  }


  void vrPunchFeelFrame(bool inGame) {
    g_inGame = inGame;
  }


  void vrPunchFeelOnMainLoop() {
    auto clockNow = std::chrono::steady_clock::now();
    // Em tempo real, um quadro longo também (como o original: um engasgo não segura a pausa)
    float dt = g_haveLoop ? std::clamp(std::chrono::duration<float>(clockNow - g_lastLoop).count(), 0.0f, 1.0f) : 0.0f;
    g_lastLoop = clockNow;
    g_haveLoop = true;

    float request = g_request.exchange(-1.0f);
    bool finisher = g_requestFinisher.exchange(false) && request >= 0.0f;   // 07/12 (combo0712)
    stopSummary();

    uintptr_t pc = player();
    // 07/12 (combo0712b): o cache da câmera de morte vigiado, um valor nosso esquecido devolvido, o vigia do tempo do jogo
    timeKeeper(pc);

    if (!g_stop.engaged && request < 0.0f)
      return;

    const char* blocked = blockedWhy(pc);

    if (g_stop.engaged) {
      float target = timeTarget();

      // Outro mexeu no tempo (câmera lenta, V.A.T.S., câmera de morte, um script): deixado com ele
      if (std::fabs(target - g_stop.set) > 0.01f) {
        release(pc, "the game's time changed by someone else", false);
        return;
      }

      if (blocked) {
        release(pc, blocked, true);
        return;
      }

      // Outro golpe durante a pausa: vale a mais longa (HitStop::hit do original)
      // 07/12 (combo0712): o finalizador sempre toma a pausa (a escala dele, 0,2, é a do HitStop::hit do original)
      if (request >= 0.0f) {
        float hold = holdFor(request, finisher);

        if (finisher || !(g_stop.since < g_stop.hold && g_stop.hold - g_stop.since >= hold)) {
          g_stop.since = 0.0f;
          g_stop.hold = hold;
          g_stop.scale = finisher ? g_cfg.hitStopFinisherScale : g_cfg.hitStopScale;
          g_stop.strength = request;
          g_stop.finisher = finisher;
          g_stop.restartAt = GetTickCount64();   // 07/12 (combo0712b)

          if (finisher)
            Logger::info(str::format("VR: HitStop FINISHER during a stop: world x", g_cfg.hitStopFinisherScale, " for ", int(hold * 1000.0f + 0.5f), " ms"));
        }
      }

      g_stop.since += dt;

      // Guarda: nunca mais de 1 s desde o último (re)começo (a pausa mais longa é 0,4 + 0,14 s, a do finalizador); 07/12 (combo0712b):
      // era desde o primeiro golpe, e uma sequência de golpes chegava nela (log 2320 L20263); e 3 s no total
      {
        ULONGLONG now = GetTickCount64();

        if (now - g_stop.restartAt > 1000 || now - g_stop.began > 3000) {
          Logger::warn(str::format("VR: HitStop: still on ", now - g_stop.restartAt, " ms after its last blow (", now - g_stop.began,
            " ms in all): ended by the guard"));
          release(pc, "the guard", true);
          return;
        }
      }

      float scale = stopScale();

      if (scale >= 0.999f) {
        float ms = float(GetTickCount64() - g_stop.began);
        g_ss.longestMs = std::max(g_ss.longestMs, ms);
        release(pc, "done", false);
        return;
      }

      setTime(g_stop.kept * scale);
      return;
    }

    // Um golpe novo
    if (blocked) {
      g_ss.skipped++;

      if (g_stop.skipLines < 40) {
        g_stop.skipLines++;
        Logger::info(str::format("VR: HitStop skipped (", blocked, ") f=", r2(request), " (", g_requestKind, ")"));
      }

      return;
    }

    float cur = timeNow(), target = timeTarget();

    // O tempo do jogo mudando (a câmera de morte voltando, outro mod): não mexer
    if (std::fabs(cur - target) > 0.001f || !(cur > 0.0f)) {
      g_ss.skipped++;

      if (g_stop.skipLines < 40) {
        g_stop.skipLines++;
        Logger::info(str::format("VR: HitStop skipped (the game's time is changing: ", cur, " -> ", target, ") f=", r2(request)));
      }

      return;
    }

    // 07/12 (combo0712b): o original NUNCA é um valor nosso (uma etapa de uma pausa anterior que ficou no jogo, devolvida pela câmera
    // de morte): o original daquela pausa no lugar dele
    float original = cur;

    if (isOurs(cur, &original))
      Logger::warn(str::format("VR: HitStop: the game's time ", cur, " is a value of OUR earlier stop: its original ", original, " kept instead"));

    g_stop.engaged  = true;
    g_stop.kept     = original;
    g_stop.lowest   = original;
    g_stop.restartAt = GetTickCount64();
    g_stop.since    = 0.0f;
    g_stop.hold     = holdFor(request, finisher);
    g_stop.scale    = finisher ? g_cfg.hitStopFinisherScale : g_cfg.hitStopScale;
    g_stop.strength = request;
    g_stop.finisher = finisher;
    g_stop.began    = GetTickCount64();
    g_stop.runs++;
    g_ss.runs++;

    // Os sons do jogo em tempo real durante a pausa (o som do próprio soco não sai grave)
    if (g_cfg.hitStopSoundRealTime && VrGameMemory::readable(AudioIgnoreTime, 1) && rd<uint8_t>(AudioIgnoreTime, 0) == 0) {
      uint8_t one = 1;
      std::memcpy(reinterpret_cast<void*>(AudioIgnoreTime), &one, 1);
      g_stop.audioSet = true;
    }

    if (!setTime(g_stop.kept * g_stop.scale)) {
      audioBack();
      g_stop.engaged = false;
      return;
    }

    if (g_stop.runs <= 40 || g_stop.runs % 50 == 0 || finisher)
      Logger::info(str::format("VR: HitStop f=", r2(request), " ms=", int(g_stop.hold * 1000.0f + 0.5f), finisher ? " FINISHER" : "", " (", g_requestKind,
        "; world x", g_stop.scale, ", then back in ", int(g_cfg.hitStopEaseMs), " ms; strength x", r2(g_stopStrength.load()), "; the game's time was ", cur,
        original != cur ? str::format(" (ours; the original ", original, ")") : std::string(), ", run ", g_stop.runs, ")"));
  }


  bool vrMeleeHapticByForce(float strength, bool power, bool right, float& amplitude, int64_t& durationNs,
      float& otherAmplitude, int64_t& otherDurationNs) {
    otherAmplitude = 0.0f;
    otherDurationNs = 0;

    // 07/12 (combo0712): o finalizador: 1,0 nas duas mãos por 0,32 s (game_xr.cpp:3399-3412 do original), com ou sem a vibração pela força
    if (g_finisherBuzz.exchange(false)) {
      amplitude       = 1.0f;
      durationNs      = 320'000'000;
      otherAmplitude  = 1.0f;
      otherDurationNs = 320'000'000;
      static std::atomic<uint32_t> finLines = { 0 };

      if (finLines++ < 30)
        Logger::info(str::format("VR: Melee haptic: FINISHER, both hands 1.0 for 0.32 s (hand ", right ? "R" : "L", " struck; d3d9.vrPunchCombo)"));

      return true;
    }

    if (!g_haptic.load())
      return false;

    float f = std::isfinite(strength) ? std::clamp(strength, 0.0f, 1.0f) : 0.0f;

    // FNVVR: o ataque carregado é o "heavy" (força 1); forte também em f >= 0,85
    if (power)
      f = 1.0f;

    bool heavy = power || f >= 0.85f;
    amplitude  = 0.6f + 0.4f * f;
    durationNs = int64_t((0.06f + 0.08f * f) * 1e9f);

    if (heavy) {
      otherAmplitude  = 0.5f;
      otherDurationNs = 100'000'000;
    }

    static std::atomic<uint32_t> lines = { 0 };
    static std::atomic<uint32_t> count = { 0 };
    static std::atomic<uint32_t> heavies = { 0 };
    static std::atomic<ULONGLONG> windowAt = { 0 };
    count++;

    if (heavy)
      heavies++;

    if (lines.load() < 30) {
      lines++;
      Logger::info(str::format("VR: Melee haptic: hand ", right ? "R" : "L", ", power ", r2(f), ", ", r2(amplitude), " for ", r2(float(durationNs) * 1e-9f), " s",
        heavy ? ", the other hand 0.5 for 0.1 s (a heavy blow)" : "", " (d3d9.vrMeleeHapticByForce)"));
    }

    ULONGLONG now = GetTickCount64();
    ULONGLONG at = windowAt.load();

    if (!at)
      windowAt = now;
    else if (now - at >= 10000) {
      windowAt = now;
      Logger::info(str::format("VR: Melee haptic: 10 s: ", count.exchange(0), " hits by force, ", heavies.exchange(0), " heavy (both hands)"));
    }

    return true;
  }


  // ================================================================================================================
  // 07/12 (combo0712): combo com finalizador e efeitos do acerto (ver o topo do arquivo, itens 4 a 6)
  // ================================================================================================================

  bool vrNetIsPeerCharacter(uintptr_t actor);   // vr_net.cpp

  namespace {

    // O combo: um alvo de cada vez (só a thread do renderer chama, de VrMeleeSwing::hitActors)
    struct Combo {
      uintptr_t actor = 0;
      uint32_t  count = 0;
      ULONGLONG at    = 0;      // ms reais do golpe anterior
      uint32_t  best  = 0;      // o maior combo desta sessão, para o log
      uint32_t  hitLines = 0;
      uint32_t  finLines = 0;
      uint32_t  hits = 0;
      uint32_t  finishers = 0;
    } g_cb;

    // ---- os sons do jogo (FalloutNV.esm, SOUN lidos do .esm: id e editor id) --------------------------------------
    struct FxSound {
      uint32_t       id;
      const char*    edid;
      const uint8_t* form;
      bool           tried;
    };

    FxSound g_sFistFlesh   = { 0x0789BD, "FXMeleePowerFistFlesh",   nullptr, false };
    FxSound g_sSledgeFlesh = { 0x05FD15, "FXMeleeSledgeFlesh",      nullptr, false };
    FxSound g_sBatFlesh    = { 0x05FD3C, "FXMeleeBaseballBatFlesh", nullptr, false };
    FxSound g_sLargeFlesh  = { 0x026509, "FXMeleeLargeImpactFlesh", nullptr, false };
    FxSound g_sFistMetal   = { 0x07DCAF, "FXMeleePowerFistMetal",   nullptr, false };
    FxSound g_sSledgeMetal = { 0x05FD18, "FXMeleeSledgeMetal",      nullptr, false };
    FxSound g_sLargeMetal  = { 0x029212, "FXMeleeLargeImpactMetal", nullptr, false };

    constexpr uint8_t TypeSound    = 13;   // ENUM_FORM_ID_SOUN_ID
    constexpr uint8_t TypeCreature = 43;   // ENUM_FORM_ID_CREA_ID
    // TESCreature +0x148 eBloodImpactMaterial (fnv-decomp interface_rebase_types_TESCreature.h, static_assert 328); NPCs são
    // sempre ORGANIC (TESNPC o inicia com 6)
    constexpr uintptr_t CreatureBloodMaterial = 0x148;
    enum Material { Stone = 0, Dirt, Grass, Glass, Metal, Wood, Organic, Cloth, Water, HollowMetal, OrganicBug, OrganicGlow };

    using FormByIdFn = void* (__cdecl*)(uint32_t);
    using ActorBaseFn = uintptr_t (__fastcall*)(uintptr_t actor, void* unused);

    const uint8_t* soundForm(FxSound& s) {
      if (s.tried)
        return s.form;

      s.tried = true;
      static const bool usable = VrGameMemory::matches(VrGame::FormById, VrGame::FormByIdPrologue, sizeof(VrGame::FormByIdPrologue));
      auto form = usable ? reinterpret_cast<const uint8_t*>(reinterpret_cast<FormByIdFn>(VrGame::FormById)(s.id)) : nullptr;
      const char* how = "by its form id";

      if (form && (!VrGameMemory::readable(uintptr_t(form), 8) || rd<uint8_t>(uintptr_t(form), VrGame::FormType) != TypeSound))
        form = nullptr;

      if (!form) {
        form = vrFindGameSound(s.edid);
        how = "by its editor id";
      }

      s.form = form;
      Logger::info(form ? str::format("VR: Punch fx: sound ", s.edid, " found ", how, " (file '", vrGameSoundFile(form), "')")
                        : str::format("VR: Punch fx: sound ", s.edid, " (FalloutNV.esm ", std::hex, s.id, std::dec, ") NOT FOUND: played without it"));
      return form;
    }

    int32_t bloodMaterial(uintptr_t actor) {
      uintptr_t base = reinterpret_cast<ActorBaseFn>(VrGame::ActorGetBase)(actor, nullptr);

      if (!base || !VrGameMemory::readable(base, CreatureBloodMaterial + 4) || rd<uint8_t>(base, VrGame::FormType) != TypeCreature)
        return Organic;

      int32_t m = rd<int32_t>(base, CreatureBloodMaterial);
      return m >= Stone && m <= OrganicGlow ? m : Organic;
    }

    const char* materialName(int32_t m) {
      static const char* const Names[] = { "stone", "dirt", "grass", "glass", "metal", "wood", "organic", "cloth", "water", "hollow metal",
        "organic bug", "organic glow" };
      return m >= 0 && m <= OrganicGlow ? Names[m] : "?";
    }

    // ---- o efeito do jogo no ponto: BSTempEffectParticle::Create, como vr_decals.cpp (o respingo dos tiros) ----------
    using TempEffectFn = void* (__cdecl*)(uintptr_t cell, float lifetime, const char* model, float rx, float ry, float rz,
      float px, float py, float pz, float scale, uint32_t flags, uintptr_t parent);
    constexpr uintptr_t TempEffectCreate = 0x006890B0;
    constexpr uint32_t  TempEffectOnNode = 7;
    constexpr uintptr_t RefParentCell    = 0x40;

    // Os NIFs de impacto do próprio jogo (Fallout - Meshes.bsa, conferidos na lista do BSA)
    constexpr char FxBloodSpray[]  = "Effects\\ImpactMeleeBloodSpray01.NIF";
    constexpr char FxBlood[]       = "Effects\\ImpactBallisticBlood01.NIF";
    constexpr char FxBugBlood[]    = "Effects\\ImpactBallisticBugBlood01.NIF";
    constexpr char FxGlowBlood[]   = "Effects\\ImpactBallisticGlowBlood01.NIF";
    constexpr char FxMetal[]       = "Effects\\ImpactMeleeMetal02.NIF";
    constexpr char FxSparks[]      = "Effects\\NV\\WeaponEffects\\ImpactSparks.NIF";
    constexpr char FxDust[]        = "Effects\\ImpactBallisticDirt01.NIF";

    void effectAt(uintptr_t cell, const char* model, float lifetime, const VrVector3& at, float scale, uintptr_t bone) {
      reinterpret_cast<TempEffectFn>(TempEffectCreate)(cell, lifetime, model, 0.0f, 0.0f, 0.0f, at.x, at.y, at.z, scale,
        bone ? TempEffectOnNode : 0u, bone);
    }

    struct FxStats {
      uint32_t  lines = 0;
      uint32_t  count = 0;
      uintptr_t lastActor = 0;
      ULONGLONG lastSoundAt = 0;
      int32_t   materialLines = 0;
    } g_fx;

  }


  void vrPunchComboSet(bool on, const char* source) {
    if (g_combo.exchange(on) != on)
      Logger::info(str::format("VR: PunchCombo ", on ? "ON" : "off", " (", source ? source : "?", ")"));
  }

  bool vrPunchComboOn() {
    return g_combo.load();
  }

  void vrPunchFinisherKnockdownSet(bool on, const char* source) {
    if (g_finKnock.exchange(on) != on)
      Logger::info(str::format("VR: PunchCombo finisher knock-down ", on ? "ON" : "off", " (", source ? source : "?", ")"));
  }

  bool vrPunchFinisherKnockdownOn() {
    return g_finKnock.load();
  }

  void vrPunchImpactSoundSet(bool on, const char* source) {
    if (g_fxSound.exchange(on) != on)
      Logger::info(str::format("VR: Punch fx: impact sound ", on ? "ON" : "off", " (", source ? source : "?", ")"));
  }

  bool vrPunchImpactSoundOn() {
    return g_fxSound.load();
  }

  void vrPunchImpactFxSet(bool on, const char* source) {
    if (g_fxImpact.exchange(on) != on)
      Logger::info(str::format("VR: Punch fx: impact effect ", on ? "ON" : "off", " (", source ? source : "?", ")"));
  }

  bool vrPunchImpactFxOn() {
    return g_fxImpact.load();
  }

  void vrHitStopStrengthSet(float strength, const char* source) {
    float s = std::isfinite(strength) ? std::clamp(strength, 0.5f, 2.0f) : 1.5f;

    if (std::fabs(g_stopStrength.exchange(s) - s) > 1e-4f)
      Logger::info(str::format("VR: HitStop strength x", r2(s), " (", source ? source : "?", "): the stop ", int((g_cfg.hitStopMs) * s + 0.5f), " to ",
        int((g_cfg.hitStopMs + g_cfg.hitStopGainMs) * s + 0.5f), " ms"));
  }

  float vrHitStopStrength() {
    return g_stopStrength.load();
  }

  void vrGameTimeWatchdogConfigure(bool on) {
    g_watchdog = on;
    Logger::info(str::format("VR: Game time watchdog ", on ? "ON" : "off", " (the game's time back to 1 after 2 s off it with no owner; d3d9.vrGameTimeWatchdog)"));
  }


  VrPunchComboHit vrPunchComboHit(uintptr_t actor, float strength, const char* kind) {
    VrPunchComboHit r;

    if (!g_combo.load() || !actor)
      return r;

    // Outro jogador (online): o corpo dele é do jogo dele
    if (vrNetIsPeerCharacter(actor))
      return r;

    ULONGLONG now = GetTickCount64();
    bool goesOn = g_cb.actor == actor && g_cb.count > 0 && now - g_cb.at <= ULONGLONG(g_cfg.comboWindow * 1000.0f);

    if (!goesOn) {
      if (g_cb.count >= 2 && g_cb.hitLines < 200) {
        g_cb.hitLines++;
        Logger::info(str::format("VR: PunchCombo over at n=", g_cb.count, " (", g_cb.actor != actor ? "another target" : "more than the window",
          " since the last blow: ", r2(float(now - g_cb.at) / 1000.0f), " s)"));
      }

      g_cb.count = 0;
    }

    g_cb.actor = actor;
    g_cb.at    = now;
    g_cb.count++;
    g_cb.best  = std::max(g_cb.best, g_cb.count);

    r.n        = g_cb.count;
    r.finisher = g_cb.count % uint32_t(g_cfg.comboFinisher) == 0;
    r.mult     = r.finisher ? g_cfg.finisherDamage
               : std::min(g_cfg.comboMost, 1.0f + g_cfg.comboGain * float(g_cb.count - 1));

    if (r.finisher)
      g_finisherBuzz = true;

    (void) strength;
    (void) kind;
    return r;
  }


  void vrPunchComboNote(uintptr_t actor, const VrPunchComboHit& combo, float damage, bool killed) {
    if (!combo.n)
      return;

    uint32_t id = actor && VrGameMemory::readable(actor + VrGame::FormId, 4) ? rd<uint32_t>(actor, VrGame::FormId) : 0;
    std::string dealt = damage >= 0.0f ? str::format(" damage=", r2(damage)) : std::string(" damage=? (the game's hit not seen)");

    if (combo.finisher) {
      g_cb.finishers++;

      if (g_cb.finLines++ < 60)
        Logger::info(str::format("VR: PunchCombo FINISHER n=", combo.n, " mult=", r2(combo.mult), " target=", std::hex, id, std::dec, dealt,
          killed ? " (killed him)" : "", "; knock-down ", g_finKnock.load() ? "ON" : "off", ", stop x", g_cfg.hitStopFinisherScale, " for ",
          int(g_cfg.hitStopFinisherMs), " ms, both hands 1.0 for 0.32 s (", g_cb.finishers, " finishers this session, best combo ", g_cb.best, ")"));
      return;
    }

    g_cb.hits++;

    if (g_cb.hitLines < 80 || g_cb.hits % 20 == 0) {
      g_cb.hitLines++;
      Logger::info(str::format("VR: PunchCombo hit n=", combo.n, " mult=", r2(combo.mult), " target=", std::hex, id, std::dec, dealt,
        killed ? " (killed him)" : "", " (", g_cb.hits, " combo hits this session)"));
    }
  }


  void vrPunchImpactEffects(uintptr_t actor, uintptr_t bone, const VrVector3& at, float strength, bool finisher, bool fist,
      uint32_t baseSound) {
    bool sound = g_fxSound.load(), impact = g_fxImpact.load();

    if (!actor || (!sound && !impact) || !std::isfinite(at.x) || !std::isfinite(at.y) || !std::isfinite(at.z))
      return;

    float f = std::isfinite(strength) ? std::clamp(strength, 0.0f, 1.0f) : 0.0f;
    int32_t material = bloodMaterial(actor);
    bool metal = material == Metal || material == HollowMetal;
    bool heavy = finisher || f >= 0.55f;

    if (material != Organic && g_fx.materialLines < 20) {
      g_fx.materialLines++;
      Logger::info(str::format("VR: Punch fx: target ", std::hex, rd<uint32_t>(actor, VrGame::FormId), std::dec, " bleeds as '", materialName(material),
        "' (its creature's blood impact material ", material, ")"));
    }

    std::string said;

    // ---- o som: um som do jogo por cima do som do golpe, e o impacto grande no golpe forte -------------------------
    if (sound) {
      ULONGLONG now = GetTickCount64();

      // Os dois punhos no mesmo alvo no mesmo instante: um som só
      if (actor == g_fx.lastActor && now - g_fx.lastSoundAt < 90) {
        said = "sound=(the same blow's)";
      } else {
        g_fx.lastActor = actor;
        g_fx.lastSoundAt = now;
        FxSound& layer = metal ? (fist ? g_sFistMetal : g_sSledgeMetal)
          : fist ? (baseSound == g_sFistFlesh.id ? g_sSledgeFlesh : g_sFistFlesh)
                 : (baseSound == g_sSledgeFlesh.id ? g_sBatFlesh : g_sSledgeFlesh);
        constexpr uint32_t Flags = VrGame::SoundFlag3D | VrGame::SoundFlagOneShot | VrGame::SoundFlagIgnoreTimescale;
        float volume = finisher ? 1.0f : 0.45f + 0.55f * f;
        float pitch  = finisher ? 0.88f : 1.08f - 0.2f * f;
        const uint8_t* form = soundForm(layer);
        int32_t a = form ? vrPlayGameSound(form, Flags, at, volume, pitch) : -1;
        said = str::format("sound=", layer.edid, a >= 0 ? "" : " (not played)", " vol=", r2(volume), " pitch=", r2(pitch));

        if (heavy) {
          FxSound& large = metal ? g_sLargeMetal : g_sLargeFlesh;
          float bigVolume = finisher ? 1.0f : std::clamp(0.35f + 0.65f * (f - 0.55f) / 0.45f, 0.35f, 1.0f);
          float bigPitch  = finisher ? 0.82f : 1.0f - 0.12f * f;
          const uint8_t* big = soundForm(large);
          int32_t b = big ? vrPlayGameSound(big, Flags, at, bigVolume, bigPitch) : -1;
          said += str::format(" + ", large.edid, b >= 0 ? "" : " (not played)", " vol=", r2(bigVolume));
        }
      }
    } else
      said = "sound=off";

    // ---- o efeito no ponto, pelo material de sangue do alvo ---------------------------------------------------------
    std::string drawn = "impact=off";

    if (impact) {
      uintptr_t cell = VrGameMemory::readable(actor + RefParentCell, 4) ? rd<uintptr_t>(actor, RefParentCell) : 0;

      if (!cell)
        drawn = "impact=(no cell)";
      else {
        const char* model = metal ? FxMetal : material == OrganicBug ? FxBugBlood : material == OrganicGlow ? FxGlowBlood
          : material == Organic || material == Cloth ? FxBloodSpray : FxDust;
        float scale = finisher ? 1.9f : 0.5f + 0.9f * f;
        effectAt(cell, model, 1.5f, at, scale, bone);
        drawn = str::format("impact=", model, " x", r2(scale));

        // O finalizador: um segundo, maior (faíscas no metal, o sangue do tiro na carne)
        if (finisher) {
          const char* second = metal ? FxSparks : (material == Organic || material == Cloth) ? FxBlood : model;
          effectAt(cell, second, 1.5f, at, 1.5f, bone);
          drawn += str::format(" + ", second, " x1.5");
        }
      }
    }

    g_fx.count++;

    if (g_fx.lines < 40 || g_fx.count % 25 == 0 || finisher) {
      g_fx.lines++;
      Logger::info(str::format("VR: Punch fx ", said, " ", drawn, " f=", r2(f), finisher ? " FINISHER" : "", " (", fist ? "fist" : "blunt",
        ", material ", materialName(material), "; d3d9.vrPunchImpactSound / vrPunchImpactFx; ", g_fx.count, " so far)"));
    }
  }

}
