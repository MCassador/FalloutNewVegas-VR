# Fallout: New Vegas VR

**By MCassador**

Jogue *Fallout: New Vegas* em realidade virtual: mãos e armas no controle, física dos NPCs, recarga com as mãos,
Pip-Boy no pulso, veículos pilotáveis e câmera lenta no lugar do V.A.T.S.

*English below.*

![O instalador](instalador.png)

## O que tem

- **Mãos e armas de verdade**: as armas ficam na sua mão, com pegada ajustável arma por arma, armas brancas e armas duplas.
- **Física dos NPCs**: segure, puxe, bata e crave a faca, sentindo onde a mão encosta.
- **Recarga com as mãos**: tire o pente, encaixe outro e puxe o ferrolho.
- **Corpo inteiro**: o seu corpo em 1ª pessoa, coldres no corpo, estimulante no pescoço, escalada.
- **Pip-Boy no pulso** e HUD no corpo.
- **Câmera lenta** em tempo real no lugar do V.A.T.S.
- **Veículos** (com mods de outros autores, veja abaixo): o BT do Titanfall, aviões, o Vertibird e carros.
- **Imagem**: FSR 1 + MSAA, Frame Gen opcional e menu VR (Y+B) em português e inglês.

## Instalar

Você precisa do **Fallout: New Vegas** no PC (Steam 1.4.0.525; GOG pelo instalador Online) e de um headset. O mod foi
feito e testado com **Quest + Virtual Desktop**; o instalador também liga pelo **SteamVR**.

1. Abra o jogo uma vez, vá até o menu e feche.
2. Baixe o **`FNVVR-Instalador-Normal-2.0.0.exe`** na [página de versões](../../releases/latest), abra e clique em
   **Instalar**. Se o Windows avisar: *Mais informações* > *Executar assim mesmo*.
3. Conecte o headset e clique em **Jogar**. Na primeira vez: *Ajustes > VR > Calibrar*.

Outros instaladores da mesma versão: **Online** (VR + co-op com um Mod Organizer 2 próprio) e **TTW** (para quem já tem
o Tale of Two Wastelands instalado pelo instalador oficial dele). O instalador cuida do xNVSE, do JIP LN e do 4GB Patch,
não mexe na sua ordem de mods e **nunca troca o seu `dxvk.conf`**. **Desinstalar** devolve os arquivos de antes.

## Mods de outros autores (baixe de quem fez)

O FNVVR sabe usar estes mods, mas eles **não vêm no instalador**:

| Para ter | Instale |
|---|---|
| O BT pilotável | [TitanFallout](https://www.nexusmods.com/newvegas/mods/55673) |
| O BT com o visual do BT-7274 | [BT7274Summon](https://www.nexusmods.com/newvegas/mods/100481) |
| Aviões (Stearman, Maule, Junkers, SF.260 no lugar do P-51) | [P51 Mustang Flight NV](https://www.nexusmods.com/newvegas/mods/99837) |
| O Vertibird pilotável e os helicópteros | [XRE Vertibird](https://www.nexusmods.com/newvegas/mods/45809) |
| Carros e veículos dirigíveis | [New Vegas Drivables](https://www.nexusmods.com/newvegas/mods/100007) |
| O Warthog | [Halo Warthog](https://www.nexusmods.com/newvegas/mods/100402) |
| Recomendado | [JohnnyGuitar NVSE](https://www.nexusmods.com/newvegas/mods/66927) |

Os modelos de avião, os cascos do Vertibird e o Carro da Barbie do FNVVR vêm nos pacotes da versão (zips por mod).

## Atualizar

Abra o instalador: se houver versão nova, ele avisa, e **Atualizar agora** resolve tudo. A sua calibração, as suas
pegadas e o seu `dxvk.conf` ficam como estão.

## O que não vem aqui

O jogo não está incluído: use a sua cópia. Arquivos de outros jogos (a cabine e os sons do Titanfall 2, modelos de outros
jogos) e mods de outros autores também não vêm.

## Código-fonte

O código do FNVVR está na pasta [`source`](source), sob a **GNU GPL v3** ([COPYING](COPYING)). O `d3d9.dll` é um fork do
[DXVK](https://github.com/doitsujin/dxvk) e do FNVVR Reborn (df4l), os dois sob a licença zlib, alterados para o VR.
Licenças de cada parte: [`source/LICENCA-FNVVR.md`](source/LICENCA-FNVVR.md) e a pasta [`licencas`](licencas).

Compilar (Linux ou Docker, mingw-w64 de 32 bits, Meson e Ninja):

```
git clone --recurse-submodules https://github.com/MCassador/FalloutNewVegas-VR
cd FalloutNewVegas-VR/source
meson setup --cross-file build-win32.txt -Dbuildtype=release build.32
ninja -C build.32 src/d3d9/d3d9.dll
```

## Créditos

Este mod se apoia no trabalho de muita gente: veja [CREDITOS.txt](CREDITOS.txt) e as licenças em [licencas](licencas).

Fallout: New Vegas é da Bethesda e da Obsidian. Este é um projeto de fãs, sem ligação com elas.

---

# English

Play *Fallout: New Vegas* in virtual reality: hands and weapons on the controllers, NPC physics, reloading by hand,
the Pip-Boy on your wrist, vehicles you can pilot and real-time slow motion in place of V.A.T.S.

## Features

- **Real hands and weapons**: per-weapon grips, melee weapons and dual wielding.
- **NPC physics**: grab, pull, hit and stab, feeling where your hand touches.
- **Reload by hand**: pull the magazine, insert another, work the bolt.
- **Full body**: your own first-person body, body holsters, a stimpak at the neck, climbing.
- **Pip-Boy on the wrist** and a body-mounted HUD.
- **Slow motion** in real time instead of V.A.T.S.
- **Vehicles** (with other authors' mods, see below): Titanfall's BT, planes, the Vertibird and cars.
- **Image**: FSR 1 + MSAA, optional Frame Gen, and a VR menu (Y+B) in Portuguese and English.

## Install

You need **Fallout: New Vegas** on PC (Steam 1.4.0.525; GOG through the Online installer) and a headset. Made and tested
with **Quest + Virtual Desktop**; the installer can also start it through **SteamVR**.

1. Start the game once, reach the main menu and quit.
2. Download **`FNVVR-Instalador-Normal-2.0.0.exe`** from the [releases page](../../releases/latest), run it and click
   **Instalar** (Install). If Windows warns you: *More info* > *Run anyway*.
3. Connect the headset and click **Jogar** (Play). The first time: *Ajustes > VR > Calibrar* (Settings > VR > Calibrate).

Other installers of the same release: **Online** (VR + co-op with its own Mod Organizer 2) and **TTW** (for an existing
Tale of Two Wastelands made with its official installer). The installer handles xNVSE, JIP LN and the 4GB Patch, leaves
your load order alone and **never replaces your `dxvk.conf`**. **Desinstalar** (Uninstall) restores the previous files.

## Other authors' mods (download them from their authors)

FNVVR supports these mods, but they are **not included**:

| For | Install |
|---|---|
| The pilotable BT | [TitanFallout](https://www.nexusmods.com/newvegas/mods/55673) |
| The BT drawn as BT-7274 | [BT7274Summon](https://www.nexusmods.com/newvegas/mods/100481) |
| Planes (Stearman, Maule, Junkers, SF.260 in place of the P-51) | [P51 Mustang Flight NV](https://www.nexusmods.com/newvegas/mods/99837) |
| The pilotable Vertibird and helicopters | [XRE Vertibird](https://www.nexusmods.com/newvegas/mods/45809) |
| Drivable cars and vehicles | [New Vegas Drivables](https://www.nexusmods.com/newvegas/mods/100007) |
| The Warthog | [Halo Warthog](https://www.nexusmods.com/newvegas/mods/100402) |
| Recommended | [JohnnyGuitar NVSE](https://www.nexusmods.com/newvegas/mods/66927) |

FNVVR's own plane models, Vertibird hulls and the Barbie car come in the release's per-mod zips.

## Update

Run the installer: it tells you when there is a new version, and **Atualizar agora** (Update now) does the rest. Your
calibration, grips and `dxvk.conf` are kept.

## Not included

The game is not included: use your own copy. Files from other games (Titanfall 2's cockpit and sounds, other games'
models) and other authors' mods are not included either.

## Source code

FNVVR's code is in the [`source`](source) folder, under the **GNU GPL v3** ([COPYING](COPYING)). The `d3d9.dll` is a
fork of [DXVK](https://github.com/doitsujin/dxvk) and of FNVVR Reborn (df4l), both under the zlib licence, modified for
VR. Licences of each part: [`source/LICENCA-FNVVR.md`](source/LICENCA-FNVVR.md) and the [`licencas`](licencas) folder.
Build commands: see the Portuguese section above (Meson + Ninja with a 32-bit mingw-w64 cross compiler).

## Credits

This mod stands on the work of many people: see [CREDITOS.txt](CREDITOS.txt) and the licences in [licencas](licencas).

Fallout: New Vegas belongs to Bethesda and Obsidian. This is a fan project, not affiliated with them.
