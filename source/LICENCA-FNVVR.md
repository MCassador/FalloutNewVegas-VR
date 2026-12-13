# Licença do FNVVR

Decisão do autor em 04/12/2026: o FNVVR passa a ser distribuído sob a **GNU General Public License v3** (texto completo em `COPYING`).

## O que vale para cada parte

| Parte | Licença | Observação |
|---|---|---|
| Código próprio do FNVVR (`src/d3d9/vr/` e as mudanças de VR no resto da árvore) | GPL-3.0 | Quem distribuir uma versão precisa oferecer o código-fonte correspondente. |
| DXVK (base do `d3d9.dll`) | zlib/libpng (arquivo `LICENSE`) | Licença permissiva, compatível com a GPL-3. Os avisos de copyright originais ficam. |
| Filthy Casual TTR (lógicas portadas) | MIT (`LICENSE-FilthyCasualTTR.txt`) | Compatível; manter o aviso. |
| cyberpunk-vr-port (lógicas portadas; 07/12 gatilho0712: histerese do gatilho + buffer de 90 ms, One-Euro das mãos, Two-Hand Focus em `src/d3d9/vr/vr_trigger_hands.cpp/.h`) | MIT, Copyright (c) 2026 dariulone | Compatível; o aviso MIT completo (copyright + permissão) está no topo dos arquivos com a lógica portada. Só a lógica foi traduzida (Rust para C++); nenhum asset do Cyberpunk. |
| cyberpunk-vr-port (lógicas portadas; 07/12 armasolta0712: a arma solta com física, pegar no ar e volta ao coldre, `loose_body.rs` + `gun_flight.rs` -> `src/d3d9/vr/vr_gun_loose.cpp/.h`) | MIT, Copyright (c) 2026 dariulone | Compatível; o aviso MIT completo (copyright + permissão) está no topo de `vr_gun_loose.cpp/.h`. Só a lógica e os números foram traduzidos (Rust para C++); nenhum asset do Cyberpunk (formas de arma, malhas). |
| Código do MODWVR usado como base | Permissão do autor ("use my code as a base") | Manter o crédito; o nome do projeto original não aparece no código. 08/12 (hostasync0812): o modo assíncrono do upscaler externo (`vr_upscaler_host.cpp`, `vr_host_present.cpp`, `framegen/fg_hostcompose.hlsl`, host `fsr_dx12.cpp`) reproduz o comportamento do helper e do apresentador dele (código nosso, sem cópia de binário). |
| Código GPL de terceiros que pode passar a ser reaproveitado (por exemplo New Vegas Drivables, add-on de escalada 0.2.4, NVForever) | GPL-3.0 | Ao copiar, manter os avisos de copyright e creditar o autor neste arquivo. |

## Assets de terceiros

A GPL do código **não** muda a licença de modelos, texturas e sons de terceiros. Cada asset segue a sua própria licença:

- CC BY / CC BY-SA / CC BY-NC: podem ser usados com crédito (BY-SA exige a mesma licença no asset derivado; NC só em distribuição não comercial).
- CC BY-ND: só sem modificação.
- "Só com permissão do autor" ou sem licença: não distribuir.
- Pacotes marcados como pessoais (Pip-Boys privados, assets do XRE Interior, FLY WITH ME, modelos PUBG/Halo, sons do Warthog de Halo, os helicópteros Little Bird e Apache) continuam **fora** de qualquer distribuição.

## Créditos obrigatórios

- Carro da Barbie: modelo CC-BY (crédito do autor do modelo, ver `fnvvr-carro-barbie`).
- Visão térmica do Vertibird (04/12, `src/d3d9/vr/vr_fsr.cpp`, função `thermalView` dos shaders do passe final): a curva do sensor, as paletas
  branco-quente / preto-quente, o granulado, as linhas e a queda de brilho nas bordas foram portados de `shaders\NewVegasDrivables\Thermal.fx`
  e `ThermalPalette.hlsl` do **New Vegas Drivables** (Nexus Mods 100007, versão 1.0.1, autor "Into The Rough" segundo o ESM), licença
  **GNU GPL v3** (`docs\licenses\New Vegas Drivables.txt` do mod). Os sons térmicos e do Vertibird do mod (`sound\fx\drivables\vertibird\...`)
  NÃO foram usados: nenhum arquivo de licença do mod cobre esses sons.
- Corpos quentes na visão térmica (04/12, `vr_fsr.cpp` `thermalView` + `src/d3d9/vr/vr_thermal_heat.cpp`): o brilho largo 5 x 5 da
  máscara (`heatGlow`) e a `ThermalLevel` completa (halo e corpo nas duas paletas) foram portados do mesmo `Thermal.fx` /
  `ThermalPalette.hlsl` do New Vegas Drivables (GPL-3); a ideia de esfriar os mortos vem do `ThermalView` da DLL do mod (só nomes do PDB:
  o código dele não vem no download). A máscara é feita do nosso jeito (atores projetados em cada olho com teste de profundidade), não pela
  cópia do alvo de destaque do V.A.T.S. que o mod faz.
- Marcação verde (visão noturna) do Vertibird e das lunetas (05/12, `vr_fsr.cpp` `thermalView` modo 3 e `src/d3d9/vr/vr_thermal_heat.cpp`
  `ScopePsSource`): o modo "térmica" da luneta usa de novo a curva do sensor e a `ThermalLevel` branco-quente portadas de `Thermal.fx` /
  `ThermalPalette.hlsl` do New Vegas Drivables (GPL-3). O visual verde reproduz o que o modo térmico do mod mostra quando o `Thermal.fx` dele
  não compila ("post pass palette fallback"): o modificador de imagem `DrvThermalIS` do ESM dele (sem cor, tinta fria) por cima do destaque do
  V.A.T.S. do próprio jogo, que pinta os alvos na cor do HUD; o que entra na marcação (atores vivos, mortos esfriando, veículos andando, fogueiras
  pelos nomes fire/flame/burn/torch/brazier/furnace/forge/lava/ember/campfire/pyre) segue o `ThermalView::Update` / `ScanCellHeat` da DLL dele
  (só nomes do PDB e desmontagem; o código dele não vem no download). Nenhum arquivo do mod é distribuído; os veículos dele são achados lendo o
  INI dele (`sForm` / `sLiveryIDs`) na instalação do jogador.
- Metralhadora da porta do Vertibird (04/12, `src/d3d9/vr/vr_door_gun.cpp`): usa só formas e arquivos do próprio Fallout: New Vegas
  (WeapMinigun, `Weapons\2HandHandle\Minigun.NIF`, som WPNMinigunSpinLPM), referenciados pelo nome e lidos dos BSAs do jogo do jogador;
  nada é distribuído e nada do New Vegas Drivables é copiado (a arma da porta do mod é uma cópia da Minigun vanilla).
- Gestos da visão noturna (05/12, `src/d3d9/vr/vr_thermal.cpp` `nearTemple` / `vrNightVisionInput`): o ponto ao lado da têmpora (16,5 cm para o lado, 4 cm abaixo, 6,5 cm à frente do centro da cabeça, raio 13 cm), a regra de só contar um aperto depois de uma soltura com a mão rastreada e a de segurar o botão até soltar foram portados de `mods/night-vision/src/Gesture.h` (add-on "night-vision") de **ethanfel**, https://github.com/ethanfel/TTWVR-mods, licença **GNU GPL v3 apenas** (GPL-3.0-only). A imagem é a nossa (passe final do FSR 1 + máscara de `vr_thermal_heat.cpp`), não os óculos de visão noturna do jogo que o add-on equipa.
- Peso do soco (07/12, `src/d3d9/vr/vr_punch_feel.cpp/.h`, chamadas em `vr_melee_swing.cpp`, `vr_stereo_renderer.cpp`, `vr_climb.cpp`): lógica adaptada de
  **SpidyVR, Copyright (c) Ilya Mezerowsky, GPL-3.0** (força do soco e filtro "para dentro" de `punch.hpp/punch.cpp`, pausa de impacto de
  `web_strike.hpp/.cpp` `HitStop`, vibração do golpe de `game_xr.cpp`), reescrita em C++ para o FNVVR com os números do original. Mudanças
  nossas marcadas no topo do arquivo (filtro só no tronco e na cabeça, tempo pelo multiplicador global do jogo, golpe forte por força >= 0,85).
  Nenhum asset, som, modelo ou imagem dele.
- Atualizar esta lista a cada asset ou código de terceiros incorporado.

## Upscaler externo (fnvvr_upscaler_host.exe) - DLSS / FSR 4 fora do d3d9.dll (05/12)
- `fnvvr\upscaler\fnvvr_upscaler_host.exe` é um **programa separado, de 64 bits, licença MIT**, escrito do zero pelos autores do FNVVR
  (fonte `C:\src\fnvvr-upscaler-host`). Não contém código GPL. O `d3d9.dll` (GPL-3) conversa com ele só por IPC: memória compartilhada,
  eventos e texturas/cercas compartilhadas pelo driver (protocolo `src/d3d9/vr/vr_upscaler_ipc.h`, MIT, compatível com a GPL-3).
  Programas separados que trocam dados por IPC são agregação, não obra combinada (FAQ da GPL).
- **NVIDIA DLSS** (`nvngx_dlss.dll`, do DLSS SDK oficial da NVIDIA) e **AMD FSR / FidelityFX API** (`amd_fidelityfx_*_dx12.dll`, do release
  oficial do AMD FSR SDK, MIT) são carregados **só pelo host**, nunca pelo `d3d9.dll`. Cabeçalhos/bibliotecas da NVIDIA não vão para o
  repositório público. Nada vem do zip do MODWVR.
  Licença da NVIDIA ("License Agreement for NVIDIA Software Development Kits", v. 14/03/2024, + "NVIDIA RTX Supplement"):
    - **1(c)**: distribuir o SDK só "incorporado em código objeto num aplicativo" (o `nvngx_dlss.dll` junto do host, nunca sozinho; **4(b)**: nunca como produto separado);
    - **2**: requisitos de distribuição (termos ao usuário pelo menos tão protetores quanto os da NVIDIA; avisar a NVIDIA de uso fora da licença);
    - **4(a)**: sem engenharia reversa do SDK (não abrimos nenhuma DLL da NVIDIA);
    - **4(e)**: o SDK não pode ficar sujeito a licença open source (fonte obrigatória, derivadas, redistribuição grátis) -> nunca no d3d9.dll GPL-3;
    - Suplemento **1** (interoperabilidade: só para sistemas com GPU NVIDIA - o host só liga o DLSS numa placa NVIDIA);
    - Suplemento **7.1(b)**: aplicativo com DLSS/NGX deve atribuir o SDK e pôr as marcas da NVIDIA na tela inicial, no "sobre" e nos créditos;
    - Suplemento **7.2(c)**: uso das marcas NVIDIA em divulgação só nos termos da NVIDIA e com amostra aprovada antes.
- AMD: o aviso MIT do FSR SDK vai em `licenses\fsr-LICENSE.md` do pacote. NVIDIA: o `LICENSE.txt` do DLSS SDK em `licenses\dlss-LICENSE.txt`
  e "NVIDIA DLSS" + marcas nos créditos do mod.

