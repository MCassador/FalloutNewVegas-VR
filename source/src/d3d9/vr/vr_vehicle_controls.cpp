// 04/12 (user: a CONTROLES tab in the vehicle menu, a page per vehicle with the Quest buttons and what they do): see
// vr_vehicle_controls.h. Every row read from the code on 04/12 (the file the deed is in, beside it); docs only where the
// code just lets the button through to the mod, marked "(mod)".
#include <algorithm>
#include <cmath>
#include <iterator>

#include "vr_term_style.h"
#include "vr_vehicle_controls.h"

namespace dxvk {

  namespace {

    using namespace VrPadBit;

    // General: vr_vehicle_menu.cpp (Y+A), vr_stereo_renderer.cpp (Y+B, the MARK chord updateMarkChord), vr_own_car.cpp (bullet time taken),
    // 05/12 vr_foreign_menu.cpp (vrForeignMenuChord: Y held, then the right stick's click = New Vegas Drivables' F10 menu)
    const VrControlRow General[] = {
      { Y | A,        u8"Y + A",                   u8"Y + A",                 u8"Menu de veículos (só a pé)",            u8"Vehicle menu (on foot only)" },
      { Y | B,        u8"Y + B",                   u8"Y + B",                 u8"Menu VR (configurações)",               u8"VR menu (settings)" },
      { Y | RSC,      u8"Y, depois clique dir.",   u8"Y, then right click",   u8"Menu F10 do Drivables (abre / fecha)",  u8"Drivables' F10 menu (open / close)" },
      { LG | RG | Y,  u8"LG + RG, depois Y",       u8"LG + RG, then Y",       u8"MARK (marca no registro)",              u8"MARK (a mark in the log)" },
      { A,            u8"A apontando",             u8"A pointing",            u8"Entrar no veículo",                     u8"Get in the vehicle" },
      { A | B,        u8"Sair",                    u8"Get out",               u8"Carro: A · Avião/BT/Vertibird: B segurado", u8"Car: A · Plane/BT/Vertibird: B held" },
      { LSC,          u8"Clique analóg. esq.",     u8"Left stick click",      u8"1ª / 3ª pessoa (quase todos)",          u8"1st / 3rd person (most of them)" },
      { RSC,          u8"Clique analóg. dir.",     u8"Right stick click",     u8"Sem tempo-bala dentro dos veículos",    u8"No bullet time in vehicles" },
      { RT,           u8"Gatilho (laser)",         u8"Trigger (laser)",       u8"Escolher neste menu",                   u8"Choose in this menu" },
      { A,            u8"A",                       u8"A",                     u8"Chamar o veículo escolhido",            u8"Call the chosen vehicle" },
      { LS | RS,      u8"Analógico",               u8"Stick",                 u8"Linhas (cima/baixo) e abas (lados)",    u8"Rows (up/down) and tabs (sides)" },
      { B,            u8"B",                       u8"B",                     u8"Fechar este menu",                      u8"Close this menu" },
    };

    // Our own cars: vr_own_car.cpp (vrOwnCarInputFrame, hornFrame, the wheel pins)
    const VrControlRow OwnCar[] = {
      { LG | RG,      u8"LG + RG no aro",          u8"LG + RG on the rim",    u8"Segurar o volante (duas mãos)",         u8"Hold the wheel (both hands)" },
      { RT,           u8"RT",                      u8"RT",                    u8"Acelerar",                              u8"Throttle" },
      { LT,           u8"LT",                      u8"LT",                    u8"Frear / ré",                            u8"Brake / reverse" },
      { LS,           u8"Analógico esq.",          u8"Left stick",            u8"Virar (o volante na mão vence)",        u8"Steer (the held wheel wins)" },
      { B,            u8"B",                       u8"B",                     u8"Freio de mão / deriva",                 u8"Handbrake / drift" },
      { B | RT,       u8"B + RT + volante",        u8"B + RT + wheel",        u8"Cavalo-de-pau (abaixo de 7 m/s)",       u8"Donut (under 7 m/s)" },
      { RSC,          u8"Clique analóg. dir.",     u8"Right stick click",     u8"Buzina (segure)",                       u8"Horn (hold)" },
      { LSC,          u8"Clique analóg. esq.",     u8"Left stick click",      u8"1ª / 3ª pessoa",                        u8"1st / 3rd person" },
      { A,            u8"A",                       u8"A",                     u8"Entrar (apontando) / sair",             u8"Get in (pointing) / out" },
      { RT | LS,      u8"Arma sacada: RT",         u8"Weapon out: RT",        u8"Atira; acelera no analógico esq.",      u8"Fires; throttle on the left stick" },
      { LG,           u8"Arma sacada: LG",         u8"Weapon out: LG",        u8"Volante com uma mão",                   u8"Wheel with one hand" },
      { A | RT,       u8"Passageiro",              u8"Passenger",             u8"A sai; gatilhos livres p/ atirar",      u8"A gets out; triggers free to shoot" },
    };

    // The Halo Warthog: vr_warthog_diag.cpp (pad, wheel, boost, handbrake, turret by hand)
    const VrControlRow Warthog[] = {
      { LG | RG,      u8"LG / RG no volante",      u8"LG / RG on the wheel",  u8"Segurar o volante",                     u8"Hold the wheel" },
      { RT,           u8"RT",                      u8"RT",                    u8"Acelerar",                              u8"Throttle" },
      { LT,           u8"LT",                      u8"LT",                    u8"Frear / ré",                            u8"Brake / reverse" },
      { LS,           u8"Analógico esq.",          u8"Left stick",            u8"Virar (o volante na mão vence)",        u8"Steer (the held wheel wins)" },
      { LG | RG,      u8"LG ou RG fora do volante", u8"LG or RG off the wheel", u8"Turbo",                               u8"Boost" },
      { B,            u8"B",                       u8"B",                     u8"Freio de mão",                          u8"Handbrake" },
      { B | RT,       u8"B + RT + virar",          u8"B + RT + steer",        u8"Cavalo-de-pau (<8 m/s) / deriva",       u8"Donut (<8 m/s) / drift" },
      { LSC,          u8"Clique analóg. esq.",     u8"Left stick click",      u8"1ª / 3ª pessoa",                        u8"1st / 3rd person" },
      { A,            u8"A",                       u8"A",                     u8"Entrar / sair",                         u8"Get in / out" },
      { RT,           u8"Torre: RT",               u8"Turret: RT",            u8"Atirar",                                u8"Fire" },
      { LG | RG,      u8"Torre: grips nas alças",  u8"Turret: grips on handles", u8"Girar e inclinar a torre",           u8"Turn and tilt the turret" },
      { RS,           u8"Torre: analógico dir.",   u8"Turret: right stick",   u8"Girar sem as mãos nas alças",           u8"Turn without the handles" },
    };

    // Our planes (P-51 Flight's, drawn as ours): vr_stereo_renderer.cpp updateAircraftControls (04/12: LT brake on the ground, X + LT gear)
    const VrControlRow Plane[] = {
      { RG,           u8"RG (segurar)",            u8"RG (hold)",             u8"Manche na mão direita",                 u8"The stick in the right hand" },
      { RS,           u8"Analógico dir.",          u8"Right stick",           u8"Nariz e inclinação (sem o manche)",     u8"Pitch and roll (no stick held)" },
      { LS,           u8"Analógico esq. cima/baixo", u8"Left stick up/down",  u8"Potência / reduzir (chão: ré)",         u8"Power / less (ground: reverse)" },
      { LS,           u8"Analógico esq. lados",    u8"Left stick sides",      u8"Leme",                                  u8"Rudder" },
      { RT,           u8"RT",                      u8"RT",                    u8"Metralhadora",                          u8"Machine gun" },
      { LT,           u8"LT",                      u8"LT",                    u8"Ar: turbo · Chão: freio das rodas",     u8"Air: boost · Ground: wheel brakes" },
      { X | LT,       u8"X segurado + LT",         u8"X held + LT",           u8"Trem de pouso (A também)",              u8"Landing gear (A too)" },
      { X,            u8"X (toque)",               u8"X (tap)",               u8"Flaps (fora) · Pip-Boy (cockpit)",      u8"Flaps (outside) · Pip-Boy (cockpit)" },
      { LG,           u8"LG",                      u8"LG",                    u8"Flares",                                u8"Flares" },
      { LSC,          u8"Clique analóg. esq.",     u8"Left stick click",      u8"Vista de fora / cockpit",               u8"Outside / cockpit view" },
      { RSC,          u8"Clique analóg. dir.",     u8"Right stick click",     u8"Míssil / foguete (se tiver)",           u8"Missile / rocket (if any)" },
      { B,            u8"B segurado 0,6 s",        u8"B held 0.6 s",          u8"Sair (no chão, quase parado)",          u8"Get out (on the ground, slow)" },
    };

    // The Vertibird (XRE): vr_stereo_renderer.cpp updateVertibirdControls, vr_thermal.cpp, vr_door_gun.cpp
    const VrControlRow Vertibird[] = {
      { RS,           u8"Analógico dir.",          u8"Right stick",           u8"Nariz e giro (voo livre: rolar)",       u8"Pitch and yaw (free flight: roll)" },
      { LS,           u8"Analógico esq. cima/baixo", u8"Left stick up/down",  u8"Subir / descer",                        u8"Climb / descend" },
      { LS,           u8"Analógico esq. lados",    u8"Left stick sides",      u8"Para os lados",                         u8"Sideways" },
      { LT,           u8"LT",                      u8"LT",                    u8"Mais potência",                         u8"More power" },
      { LG,           u8"LG",                      u8"LG",                    u8"Menos potência",                        u8"Less power" },
      { RT,           u8"RT",                      u8"RT",                    u8"Atirar",                                u8"Fire" },
      { A,            u8"A",                       u8"A",                     u8"Trocar a arma",                         u8"Switch weapon" },
      { RG,           u8"RG",                      u8"RG",                    u8"Propulsores",                           u8"Boosters" },
      { X,            u8"X (toque)",               u8"X (tap)",               u8"Menu da nave",                          u8"The craft's menu" },
      { X | Y,        u8"X segurado + Y",          u8"X held + Y",            u8"Visão térmica",                         u8"Thermal view" },
      { B,            u8"B (toque)",               u8"B (tap)",               u8"Pousar / nivelar",                      u8"Land / level" },
      { B,            u8"B segurado (no chão)",    u8"B held (on the ground)", u8"Sair",                                 u8"Get out" },
      { RSC,          u8"Clique analóg. dir.",     u8"Right stick click",     u8"Zoom",                                  u8"Zoom" },
      { LSC,          u8"Clique analóg. esq.",     u8"Left stick click",      u8"Helicóptero: segurar = 3ª pessoa",      u8"Helicopter: hold = 3rd person" },
      { LG | RG | RT, u8"Porta: grips + RT",       u8"Door: grips + RT",      u8"Metralhadora da porta",                 u8"Door minigun" },
      { LS,           u8"Jato: analóg. esq. frente/trás", u8"Jet: left stick fwd/back", u8"Manete; tudo para trás = pairar",   u8"Throttle; all the way back = hover" },
      { LS,           u8"Jato pairando: analóg. esq.", u8"Jet hovering: left stick", u8"Só altura (frente sobe)",             u8"Height only (fwd = up)" },
      { RS,           u8"Jato pairando: analóg. dir.", u8"Jet hovering: right stick", u8"Só aponta o nariz (mísseis)",       u8"Aims the nose only (missiles)" },
      { RSC,          u8"Jato: clique analóg. dir.", u8"Jet: right stick click", u8"Pairar / sair (acima de 15 m)",        u8"Hover / leave (over 15 m)" },
    };

    // BT: vr_stereo_renderer.cpp updateTitanControls, vr_titan_wheel.cpp (B near it on foot)
    const VrControlRow Titan[] = {
      { B,            u8"A pé: B perto do BT",     u8"On foot: B near BT",    u8"Roda de ordens",                        u8"Orders wheel" },
      { LS,           u8"Analógico esq.",          u8"Left stick",            u8"Andar",                                 u8"Walk" },
      { LSC,          u8"Clique esq. (andando)",   u8"Left click (walking)",  u8"Correr liga / desliga",                 u8"Run on / off" },
      { RT,           u8"RT",                      u8"RT",                    u8"Atirar (XO-16 segue a mão)",            u8"Fire (the XO-16 follows the hand)" },
      { LT,           u8"LT",                      u8"LT",                    u8"Míssil · com NPC na mão: esmagar",      u8"Missile · NPC in hand: crush" },
      { LG | RG,      u8"LG ou RG (toque)",        u8"LG or RG (tap)",        u8"Investida",                             u8"Dash" },
      { LG,           u8"LG segurado perto de NPC", u8"LG held near an NPC",  u8"Agarrar com a mão do BT",               u8"Grab with BT's hand" },
      { RG,           u8"RG com NPC na mão",       u8"RG with an NPC held",   u8"Arrancar a cabeça",                     u8"Tear the head off" },
      { B,            u8"B (toque)",               u8"B (tap)",               u8"Pular",                                 u8"Jump" },
      { B,            u8"B segurado 0,6 s",        u8"B held 0.6 s",          u8"Sair do BT",                            u8"Get out of BT" },
      { A,            u8"A",                       u8"A",                     u8"1ª / 3ª pessoa · execução",             u8"1st / 3rd person · execution" },
      { X,            u8"X",                       u8"X",                     u8"Recarregar",                            u8"Reload" },
    };

    // The parachute: vr_stereo_parachute.cpp
    const VrControlRow Parachute[] = {
      { LG | RG,      u8"Grip no ombro + puxar",   u8"Grip at shoulder + pull", u8"Abrir (caindo mais de 15 m)",         u8"Open (falling over 15 m)" },
      { LG | RG,      u8"Mesmo gesto no Vertibird", u8"Same gesture in Vertibird", u8"Ejetar: sai pela porta e abre",   u8"Eject: out the door, opens" },
      { LS,           u8"Analógico esq.",          u8"Left stick",            u8"Planar: frente/trás e deslizar",        u8"Glide: forward/back, slide" },
      { RS,           u8"Analógico dir.",          u8"Right stick",           u8"Virar o rumo",                          u8"Turn" },
      { B,            u8"B",                       u8"B",                     u8"Soltar o paraquedas",                   u8"Drop the parachute" },
      { LSC,          u8"Clique analóg. esq.",     u8"Left stick click",      u8"1ª / 3ª pessoa no ar",                  u8"1st / 3rd person in the air" },
    };

    // New Vegas Drivables on the ground: vr_drivables.cpp (buttons and X chords), drivables-controles.md
    const VrControlRow RidesGround[] = {
      { A,            u8"A",                       u8"A",                     u8"Entrar / sair",                         u8"Get in / out" },
      { RT,           u8"RT",                      u8"RT",                    u8"Acelerar",                              u8"Throttle" },
      { LT,           u8"LT",                      u8"LT",                    u8"Frear / ré",                            u8"Brake / reverse" },
      { LS,           u8"Analógico esq.",          u8"Left stick",            u8"Virar (barco e hovercraft também)",     u8"Steer (boats, hovercraft too)" },
      { B,            u8"B",                       u8"B",                     u8"Carro: freio de mão · Moto/cavalo: pular", u8"Car: handbrake · Bike/horse: jump" },
      { LG,           u8"LG segurado",             u8"LG held",               u8"Moto, skate, cavalo: freio de mão",     u8"Bike, board, horse: handbrake" },
      { RSC,          u8"Clique dir. (segurar)",   u8"Right click (hold)",    u8"Turbo · cavalo: sobe o passo",          u8"Boost · horse: faster gait" },
      { X,            u8"X (toque)",               u8"X (tap)",               u8"Buzina · campainha · coice",            u8"Horn · bell · kick" },
      { X,            u8"X segurado 0,8 s",        u8"X held 0.8 s",          u8"Assobio",                               u8"Whistle" },
      { X | A | B,    u8"X + A  /  X + B",         u8"X + A  /  X + B",       u8"Faróis  /  desvirar",                   u8"Lights  /  flip upright" },
      { X | LG | RG,  u8"X + LG  /  X + RG",       u8"X + LG  /  X + RG",     u8"Ignição  /  arma do veículo",           u8"Ignition  /  vehicle weapon" },
      { X | Y,        u8"X + Y (toque / segurar)", u8"X + Y (tap / hold)",    u8"Térmica / rádio",                       u8"Thermal / radio" },
      { X | RSC,      u8"X + clique dir.",         u8"X + right click",       u8"Olhar para trás",                       u8"Look back" },
      { Y | RSC,      u8"Y, depois clique dir.",   u8"Y, then right click",   u8"Menu F10 do mod (abre / fecha)",        u8"The mod's F10 menu (open / close)" },
      { LSC,          u8"Clique analóg. esq.",     u8"Left stick click",      u8"1ª / 3ª pessoa",                        u8"1st / 3rd person" },
      { RS | RG,      u8"Tanque: analóg. dir. / RG", u8"Tank: right stick / RG", u8"Girar a torre / canhão",            u8"Turn turret / cannon" },
      { X | RT,       u8"Tanque: X + RT",          u8"Tank: X + RT",          u8"Mísseis",                               u8"Missiles" },
    };

    // New Vegas Drivables in the air: vr_drivables.cpp (d3d9.vrDrivablesAirPad, the mod's own pad layouts)
    const VrControlRow RidesAir[] = {
      { RT,           u8"Avião: RT / LT",          u8"Plane: RT / LT",        u8"Acelerar / reduzir e frear",            u8"Throttle up / down, brake" },
      { LS,           u8"Analógico esq.",          u8"Left stick",            u8"Nariz e inclinação (puxe: sobe)",       u8"Pitch and bank (pull: nose up)" },
      { RS,           u8"Analógico dir. lados",    u8"Right stick sides",     u8"Leme",                                  u8"Rudder" },
      { RG,           u8"RG",                      u8"RG",                    u8"Metralhadora",                          u8"Guns" },
      { B,            u8"B (toque)",               u8"B (tap)",               u8"Bomba / míssil (carga)",                u8"Bomb / missile (payload)" },
      { X | LT,       u8"X + LT",                  u8"X + LT",                u8"Trem de pouso",                         u8"Landing gear" },
      { X | LSC,      u8"X + clique esq.",         u8"X + left click",        u8"Piloto automático (avião)",             u8"Autopilot (plane)" },
      { X | LG,       u8"X + LG",                  u8"X + LG",                u8"Ignição",                               u8"Ignition" },
      { LSC,          u8"Clique analóg. esq.",     u8"Left stick click",      u8"1ª / 3ª pessoa",                        u8"1st / 3rd person" },
      { Y | RSC,      u8"Y, depois clique dir.",   u8"Y, then right click",   u8"Menu F10 do mod (abre / fecha)",        u8"The mod's F10 menu (open / close)" },
      { RT | LT,      u8"VTOL / nave: RT / LT",    u8"VTOL / craft: RT / LT", u8"Subir / descer",                        u8"Climb / descend" },
      { RG,           u8"VTOL / nave: RG",         u8"VTOL / craft: RG",      u8"Arma",                                  u8"Gun" },
      { X | RT,       u8"VTOL: X / X + RT",        u8"VTOL: X / X + RT",      u8"Térmica / flares",                      u8"Thermal / flares" },
      { X | A,        u8"VTOL: X + A",             u8"VTOL: X + A",           u8"Holofote",                              u8"Searchlight" },
      { X | LSC,      u8"Nave: X + clique esq.",   u8"Craft: X + left click", u8"Raio trator",                           u8"Tractor beam" },
      { RT | LT,      u8"Balão: RT / LT",          u8"Balloon: RT / LT",      u8"Queimador (sobe) / solta ar",           u8"Burner (up) / vent" },
    };

    template <size_t N>
    constexpr uint32_t countOf(const VrControlRow (&)[N]) {
      return uint32_t(N);
    }

    const VrControlPage Pages[] = {
      { u8"Geral", u8"General", u8"Controles gerais", u8"General controls",
        u8"Y+A abre o menu de veículos só a pé. Dentro de um veículo o tempo-bala (clique direito) fica desligado.",
        u8"Y+A opens the vehicle menu on foot only. In a vehicle the bullet time (right click) is off.", General, countOf(General) },
      { u8"Carros", u8"Cars", u8"Buggy e Carro da Barbie (FNVVR)", u8"Buggy and Barbie car (FNVVR)",
        u8"Entrar: aponte o carro (mão direita, até 6 m) e aperte A; vai para o banco livre mais perto. Sem combustível não acelera.",
        u8"Get in: point at the car (right hand, up to 6 m) and press A; the nearest free seat. No fuel, no throttle.", OwnCar, countOf(OwnCar) },
      { u8"Warthog", u8"Warthog", u8"Halo Warthog", u8"Halo Warthog",
        u8"O volante pega com o grip perto do aro. No banco da torre, as alças giram a metralhadora.",
        u8"The wheel is taken with a grip near its rim. In the turret seat the handles turn the gun.", Warthog, countOf(Warthog) },
      { u8"Aviões", u8"Planes", u8"Aviões (P-51 Flight)", u8"Planes (P-51 Flight)",
        u8"Stearman, Maule, Biplano de guerra, SF.260 e Junkers F13. Na vista do cockpit o X abre o Pip-Boy.",
        u8"Stearman, Maule, war biplane, SF.260 and Junkers F13. In the cockpit view X opens the Pip-Boy.", Plane, countOf(Plane) },
      { u8"Vertibird", u8"Vertibird", u8"Vertibird e helicópteros (XRE)", u8"Vertibird and helicopters (XRE)",
        u8"Na cabine a pé: A usa o item apontado (sentar, rádio, porta), clique esq. senta, B volta ao assento.",
        u8"Walking in the cabin: A uses what you point at (seat, radio, door), left click sits, B back to the seat.", Vertibird, countOf(Vertibird) },
      { u8"BT", u8"BT", u8"BT (Titan)", u8"BT (Titan)",
        u8"Entrar: ative o BT apontando (A), como no TitanFallout. O A só faz zoom com d3d9.vrTitanZoom ligado.",
        u8"Get in: activate BT pointing at it (A), as TitanFallout does. A zooms only with d3d9.vrTitanZoom on.", Titan, countOf(Titan) },
      { u8"Paraquedas", u8"Parachute", u8"Paraquedas", u8"Parachute",
        u8"O gesto: um grip a até 32 cm do ombro e a mão puxada 18 cm para baixo em até 1,5 s.",
        u8"The gesture: a grip within 32 cm of the shoulder and the hand pulled 18 cm down within 1.5 s.", Parachute, countOf(Parachute) },
      { u8"Drivables", u8"Drivables", u8"New Vegas Drivables: terra e água", u8"New Vegas Drivables: land and water",
        u8"Carros, motos, cavalo, tanques e barcos do mod. X é o botão de combinação: segure X e aperte o outro.",
        u8"The mod's cars, bikes, horse, tanks and boats. X is the chord button: hold X and press the other.", RidesGround, countOf(RidesGround) },
      { u8"Drivables ar", u8"Drivables air", u8"New Vegas Drivables: aeronaves", u8"New Vegas Drivables: aircraft",
        u8"Os botões vão para o controle do próprio mod (d3d9.vrDrivablesAirPad). O B nunca é pulo numa aeronave.",
        u8"The buttons go onto the mod's own pad (d3d9.vrDrivablesAirPad). B is never a jump in an aircraft.", RidesAir, countOf(RidesAir) },
    };

    // ---- The controllers' drawing ----

    struct Spot {
      uint32_t bit;
      float    x, y, radius;   // from the controller's centre, in units of k; x mirrored for the left one
      const char* name;
    };

    void ring(VrPaintList& list, float cx, float cy, float inner, float outer, const VrColour& colour) {
      list.fillSector(cx, cy, inner, outer, 0.0f, 6.2832f, colour);
    }

    void drawOne(VrPaintList& list, const VrPaintFont* font, float cx, float cy, float k, bool left, uint32_t lit, uint32_t strong,
                 bool english) {
      float s = left ? -1.0f : 1.0f;
      const VrColour body = { 0.02f, 0.10f, 0.05f, 0.90f };

      // The tracking ring above, the body under it
      ring(list, cx, cy - 92.0f * k, 70.0f * k, 80.0f * k, VrTerm::Faint);
      list.fillRoundedRect(cx - 86.0f * k, cy - 66.0f * k, cx + 86.0f * k, cy + 160.0f * k, 44.0f * k, VrTerm::Dim);
      list.fillRoundedRect(cx - 83.0f * k, cy - 63.0f * k, cx + 83.0f * k, cy + 157.0f * k, 41.0f * k, body);

      uint32_t tBit = left ? VrPadBit::LT : VrPadBit::RT, gBit = left ? VrPadBit::LG : VrPadBit::RG;
      uint32_t upBit = left ? VrPadBit::Y : VrPadBit::B, downBit = left ? VrPadBit::X : VrPadBit::A;
      uint32_t sBit = left ? VrPadBit::LS : VrPadBit::RS, cBit = left ? VrPadBit::LSC : VrPadBit::RSC;

      auto colourOf = [&] (uint32_t bit, bool& filled) {
        filled = (strong & bit) != 0;
        return filled ? VrTerm::Bright : (lit & bit) ? VrTerm::Text : VrTerm::Faint;
      };

      // The face buttons: the upper one outward, the lower one nearer the stick (as the Touch)
      auto faceButton = [&] (uint32_t bit, float x, float y, const char* name) {
        bool filled = false;
        VrColour c = colourOf(bit, filled);
        float r = 24.0f * k;

        if (filled)
          list.fillGlow(x, y, r, r + 16.0f * k, VrTerm::Bright.faded(0.5f), VrTerm::Bright.faded(0.0f));

        ring(list, x, y, filled ? 0.0f : r - 3.0f, r, c);

        if (font)
          VrTerm::text(list, *font, name, x, y, 17.0f * k, 2.0f * r, 1, filled ? VrColour { 0.0f, 0.08f, 0.02f, 1.0f } : c);
      };

      faceButton(upBit, cx + s * 42.0f * k, cy - 14.0f * k, left ? "Y" : "B");
      faceButton(downBit, cx + s * 22.0f * k, cy + 44.0f * k, left ? "X" : "A");

      // The stick: its ring (moved) and its middle (clicked)
      {
        float x = cx - s * 34.0f * k, y = cy - 8.0f * k;
        bool filled = false, clickFilled = false;
        VrColour c = colourOf(sBit, filled);
        VrColour cc = colourOf(cBit, clickFilled);

        if (filled || clickFilled)
          list.fillGlow(x, y, 30.0f * k, 46.0f * k, VrTerm::Bright.faded(0.5f), VrTerm::Bright.faded(0.0f));

        ring(list, x, y, 26.0f * k, 30.0f * k, c);

        if (filled)
          ring(list, x, y, 18.0f * k, 26.0f * k, c.faded(0.5f));

        ring(list, x, y, 0.0f, 11.0f * k, clickFilled ? VrTerm::Bright : cc);
      }

      // The trigger and grip tags on the outer side, with a short lead
      auto tag = [&] (uint32_t bit, float y, const char* name, const char* what) {
        bool filled = false;
        VrColour c = colourOf(bit, filled);
        float edge = cx + s * 86.0f * k;
        float inner = cx + s * 104.0f * k, outer = cx + s * 170.0f * k;
        float l = std::min(inner, outer), r = std::max(inner, outer);
        list.fillRect(std::min(edge, inner), y - 1.0f, std::max(edge, inner), y + 1.0f, c);
        VrTerm::box(list, l, y - 22.0f * k, r, y + 22.0f * k, 2.0f, c, filled ? VrTerm::Bright : VrColour { 0.0f, 0.0f, 0.0f, 0.4f });

        if (font) {
          VrTerm::text(list, *font, name, 0.5f * (l + r), y, 17.0f * k, r - l - 6.0f, 1, filled ? VrColour { 0.0f, 0.08f, 0.02f, 1.0f } : c);
          VrTerm::text(list, *font, VrTerm::upper(VrTerm::codePage(what)), left ? r : l, y + 36.0f * k, 11.0f * k, 120.0f * k, left ? 2 : 0, VrTerm::Dim);
        }
      };

      tag(tBit, cy - 40.0f * k, left ? "LT" : "RT", english ? "trigger" : u8"gatilho");
      tag(gBit, cy + 78.0f * k, left ? "LG" : "RG", "grip");

      if (font)
        VrTerm::text(list, *font, VrTerm::upper(VrTerm::codePage(left ? (english ? "left" : u8"esquerdo") : (english ? "right" : u8"direito"))),
          cx, cy + 192.0f * k, 15.0f * k, 200.0f * k, 1, VrTerm::Dim);
    }

  }


  const VrControlPage* vrVehicleControlPages(uint32_t& count) {
    count = uint32_t(std::size(Pages));
    return Pages;
  }


  void vrDrawTouchControllers(VrPaintList& list, const VrPaintFont* font, float l, float t, float r, float b, uint32_t lit, uint32_t strong,
                              bool english) {
    // Each controller with its tags is about 340 x 400 units; two side by side
    float k = std::min((r - l) / 700.0f, (b - t) / 400.0f);
    float cy = t + 0.5f * (b - t) - 20.0f * k;
    float mid = 0.5f * (l + r);
    drawOne(list, font, mid - 175.0f * k, cy, k, true, lit, strong, english);
    drawOne(list, font, mid + 175.0f * k, cy, k, false, lit, strong, english);
  }

}
