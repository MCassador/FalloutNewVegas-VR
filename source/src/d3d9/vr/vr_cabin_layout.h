#pragma once

// Written by fnv-re/xre-ferramentas/cabine/dash_face.py: where the dials are in the panel's picture

namespace dxvk {

  namespace VrCabinLayout {

    constexpr float ImageWidth = 2048.0f;
    constexpr float ImageHeight = 1024.0f;

    constexpr float DialAttitude[5] = { 1575.38f, 285.57f, 113.23f, 0.00f, 0.00f };
    constexpr float DialSpeed[5] = { 1472.00f, 467.74f, 59.08f, -135.00f, 135.00f };
    constexpr float DialVspeed[5] = { 1673.85f, 472.67f, 59.08f, -135.00f, 135.00f };
    constexpr float DialAltitude[5] = { 1767.38f, 246.18f, 73.85f, -150.00f, 150.00f };
    constexpr float DialCompass[5] = { 1821.54f, 413.58f, 71.88f, 0.00f, 330.00f };
    constexpr float DialThrottle[5] = { 1924.92f, 270.80f, 55.14f, -135.00f, 135.00f };
    constexpr float DialOil[5] = { 1388.31f, 241.26f, 43.32f, -135.00f, 135.00f };
    constexpr float BarHull[4] = { 561.23f, 418.51f, 49.23f, 98.47f };
    constexpr float BarFuel[4] = { 654.77f, 418.51f, 49.23f, 98.47f };
    constexpr float ScreenMap[4] = { 792.62f, 44.31f, 462.77f, 215.77f };
    constexpr float ScreenRadar[4] = { 196.92f, 177.25f, 315.08f, 315.11f };
    constexpr float ScreenStatus[4] = { 546.46f, 177.25f, 177.23f, 187.10f };

    struct Button { const char* name; const char* label; float x, y, w, h; };

    constexpr Button Buttons[] = {
      { "land", "POUSAR", 800.00f, 274.74f, 132.92f, 64.99f },
      { "light", "LUZ", 957.54f, 274.74f, 132.92f, 64.99f },
      { "weapon", "ARMA", 1115.08f, 274.74f, 132.92f, 64.99f },
      { "boost", "TURBO", 800.00f, 348.59f, 132.92f, 64.99f },
      { "level", "NIVELAR", 957.54f, 348.59f, 132.92f, 64.99f },
      { "menu", "MENU", 1115.08f, 348.59f, 132.92f, 64.99f },
      { "leave", "SAIR", 800.00f, 422.45f, 132.92f, 64.99f },
      { "map", "MAPA", 957.54f, 422.45f, 132.92f, 64.99f },
      { "hud", "HUD", 1115.08f, 422.45f, 132.92f, 64.99f },
      { "interior", "INTERIOR", 800.00f, 496.30f, 448.00f, 64.99f },
    };

  }

}
